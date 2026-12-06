// SPDX-License-Identifier: LGPL-3.0-only
/**
 * @file MeshAreaPick.cpp
 * @brief 网格框选的拾取与隔离实现（见 MeshAreaPick.h 的机制说明）
 */
#include "MeshAreaPick.h"

#include <spdlog/spdlog.h>
#include <vtkActor.h>
#include <vtkActor2D.h>
#include <vtkAreaPicker.h>
#include <vtkCell.h>
#include <vtkCellData.h>
#include <vtkCellType.h>
#include <vtkDataArray.h>
#include <vtkDataSet.h>
#include <vtkDoubleArray.h>
#include <vtkExtractSelectedFrustum.h>
#include <vtkHardwarePicker.h>
#include <vtkHardwareSelector.h>
#include <vtkIdTypeArray.h>
#include <vtkInformation.h>
#include <vtkMath.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkPlane.h>
#include <vtkPlanes.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProp.h>
#include <vtkPropCollection.h>
#include <vtkProperty.h>
#include <vtkSmartPointer.h>
#include <vtkRenderer.h>
#include <vtkSelection.h>
#include <vtkSelectionNode.h>
#include <vtkUnstructuredGrid.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace area_pick {
namespace {

//! @brief 临时把 actors 的 opacity 置 1.0，出作用域自动还原。
//!        规避 Transparent* 半透明 actor 关闭深度写入导致的背面误拾。
class PickingOpacityGuard {
public:
    explicit PickingOpacityGuard(const std::vector<vtkActor*>& actors)
    {
        for (auto* a : actors)
            saveAndSet(a);
    }
    ~PickingOpacityGuard()
    {
        for (auto& [actor, opacity] : saved_) {
            actor->GetProperty()->SetOpacity(opacity);
        }
    }

    PickingOpacityGuard(const PickingOpacityGuard&) = delete;
    PickingOpacityGuard& operator=(const PickingOpacityGuard&) = delete;

private:
    void saveAndSet(vtkActor* actor)
    {
        if (!actor)
            return;
        saved_.emplace_back(actor, actor->GetProperty()->GetOpacity());
        actor->GetProperty()->SetOpacity(1.0);
    }

    std::vector<std::pair<vtkActor*, double>> saved_;
};

} // namespace

std::unordered_map<vtkProp*, std::unordered_set<vtkIdType>> executeAreaPicks(
    vtkRenderer* renderer,
    const std::vector<vtkActor*>& target_actors,
    int xmin, int ymin, int xmax, int ymax,
    int field_association)
{
    std::unordered_map<vtkProp*, std::unordered_set<vtkIdType>> result;
    if (!renderer || target_actors.empty())
        return result;

    spdlog::debug("[AreaPick] multi targets={} rect=({},{},{},{}) fieldAssoc={}",
        target_actors.size(), xmin, ymin, xmax, ymax, field_association);

    // 透明模式下临时把所有 target 的 opacity 置 1.0（RAII 还原）
    PickingOpacityGuard opacity_guard(target_actors);

    // 记录并临时强制 target 可见：组件可见但其模式相关 actor 可能被 render style 关闭
    std::vector<std::pair<vtkActor*, int>> saved_target_vis;
    saved_target_vis.reserve(target_actors.size());
    for (auto* a : target_actors) {
        saved_target_vis.emplace_back(a, a->GetVisibility());
        a->VisibilityOn();
    }

    // 1) 临时隔离：除 target 外的 actor 全部 VisibilityOff；
    //    vtkActor2D（如橡皮筋）也临时 VisibilityOff——picker.FBO 不应拾 2D props
    std::vector<std::pair<vtkProp*, int>> saved_visibility;
    std::vector<std::pair<vtkProp*, int>> saved_actor2d_vis;
    vtkPropCollection* props = renderer->GetViewProps();
    for (int i = 0; i < props->GetNumberOfItems(); ++i) {
        vtkProp* prop = vtkProp::SafeDownCast(props->GetItemAsObject(i));
        if (!prop)
            continue;
        if (std::find(target_actors.begin(), target_actors.end(), prop) != target_actors.end())
            continue; // target：保持可见（互为 z-buffer）
        if (vtkActor2D::SafeDownCast(prop)) {
            saved_actor2d_vis.emplace_back(prop, prop->GetVisibility());
            prop->VisibilityOff();
            continue;
        }
        auto* actor = vtkActor::SafeDownCast(prop);
        if (!actor)
            continue;
        saved_visibility.emplace_back(actor, actor->GetVisibility());
        actor->VisibilityOff();
    }

    // 2) 预热：新组件 GPU 资源首次 Select() 时未就绪，需同步渲染一次。
    //    用 Pick() 而非 Render()——后者是调度式的，从交互线程调用异步空转。
    vtkNew<vtkHardwarePicker> prewarm;
    prewarm->Pick((xmin + xmax) / 2, (ymin + ymax) / 2, 0, renderer);

    // 3) HardwareSelector 一次拾取
    vtkNew<vtkHardwareSelector> shared_selector;
    shared_selector->SetRenderer(renderer);
    shared_selector->SetArea(xmin, ymin, xmax, ymax);
    shared_selector->SetFieldAssociation(field_association);
    vtkSelection* sel = shared_selector->Select();

    // 4) 恢复 visibility
    for (auto& [actor, vis] : saved_target_vis) {
        actor->SetVisibility(vis);
    }
    for (auto& [prop, vis] : saved_visibility) {
        prop->SetVisibility(vis);
    }
    for (auto& [prop, vis] : saved_actor2d_vis) {
        prop->SetVisibility(vis);
    }

    if (!sel) {
        spdlog::warn("[AreaPick] shared_selector->Select() returned null");
        return result;
    }

    // 5) 按 PROP 分组；只保留 target_actors 产生的节点（隐藏组件未渲染 → 无节点）
    std::unordered_set<vtkProp*> target_set(target_actors.begin(), target_actors.end());
    for (unsigned int i = 0; i < sel->GetNumberOfNodes(); ++i) {
        vtkSelectionNode* node = sel->GetNode(i);
        if (!node)
            continue;
        vtkProp* node_prop = vtkProp::SafeDownCast(
            node->GetProperties()->Get(vtkSelectionNode::PROP()));
        if (!node_prop || !target_set.count(node_prop))
            continue;
        auto* list = vtkIdTypeArray::SafeDownCast(node->GetSelectionList());
        if (!list)
            continue;
        auto& ids = result[node_prop];
        for (vtkIdType j = 0; j < list->GetNumberOfTuples(); ++j) {
            vtkIdType id = list->GetValue(j);
            if (id >= 0)
                ids.insert(id);
        }
    }
    spdlog::debug("[AreaPick] hit actor count={}", result.size());

    return result;
}

namespace {
//! @brief 用三个双精度点构造一个视锥平面（复刻 vtkExtractSelectedFrustum::ComputePlane）。
//!        points 必须是双精度 vtkPoints，避免 vktAreaPicker 默认 float 点在大坐标下舍入。
void computeFrustumPlane(int idx, const double* v0, const double* v1, const double* v2,
    vtkPoints* points, vtkDoubleArray* normals)
{
    points->SetPoint(idx, v0[0], v0[1], v0[2]);
    double e0[3] = { v1[0] - v0[0], v1[1] - v0[1], v1[2] - v0[2] };
    double e1[3] = { v2[0] - v0[0], v2[1] - v0[1], v2[2] - v0[2] };
    double n[3];
    vtkMath::Cross(e0, e1, n);
    vtkMath::Normalize(n);
    normals->SetTuple(idx, n);
}

//! @brief Sutherland-Hodgman 用视锥 6 平面裁剪一个多边形，保留 f<=0（内）半空间。
//!        裁剪后仍有顶点表示多边形与视锥相交。
bool clipPolygonAgainstFrustum(const std::vector<std::array<double, 3>>& poly, vtkPlanes* frustum)
{
    std::vector<std::array<double, 3>> subject = poly;
    for (int p = 0; p < frustum->GetNumberOfPlanes(); ++p) {
        vtkPlane* plane = frustum->GetPlane(p);
        std::vector<std::array<double, 3>> clipped;
        if (subject.empty())
            return false;
        for (size_t i = 0; i < subject.size(); ++i) {
            const auto& cur = subject[i];
            const auto& next = subject[(i + 1) % subject.size()];
            const double fc = plane->EvaluateFunction(const_cast<double*>(cur.data()));
            const double fn = plane->EvaluateFunction(const_cast<double*>(next.data()));
            const bool in_cur = fc <= 0.0;
            const bool in_next = fn <= 0.0;
            if (in_cur)
                clipped.push_back(cur);
            if (in_cur != in_next) {
                // 边跨越平面：算交点（f(t)=0）
                const double t = fc / (fc - fn);
                clipped.push_back({ { cur[0] + t * (next[0] - cur[0]),
                    cur[1] + t * (next[1] - cur[1]), cur[2] + t * (next[2] - cur[2]) } });
            }
        }
        subject = std::move(clipped);
    }
    return !subject.empty();
}

//! @brief 对 VTK_POLYHEDRON cell 按真实面拓扑逐面裁剪。
//!        其他单元类型仍走 vtkExtractSelectedFrustum 黑盒。
bool polyhedronIntersectsFrustum(vtkCell* cell, vtkPlanes* frustum)
{
    const int nfaces = cell->GetNumberOfFaces();
    for (int f = 0; f < nfaces; ++f) {
        vtkCell* face = cell->GetFace(f);
        if (!face)
            continue;
        vtkPoints* pts = face->GetPoints();
        if (!pts || face->GetNumberOfPoints() < 3)
            continue;
        std::vector<std::array<double, 3>> poly;
        poly.reserve(face->GetNumberOfPoints());
        for (vtkIdType i = 0; i < face->GetNumberOfPoints(); ++i) {
            double p[3];
            pts->GetPoint(i, p);
            poly.push_back({ { p[0], p[1], p[2] } });
        }
        if (clipPolygonAgainstFrustum(poly, frustum))
            return true;
    }
    return false;
}
} // namespace

vtkSmartPointer<vtkPlanes> buildSelectionFrustum(vtkRenderer* renderer,
    int xmin, int ymin, int xmax, int ymax)
{
    if (!renderer)
        return nullptr;

    const double x0 = static_cast<double>(std::min(xmin, xmax));
    const double y0 = static_cast<double>(std::min(ymin, ymax));
    const double x1 = static_cast<double>(std::max(xmin, xmax));
    const double y1 = static_cast<double>(std::max(ymin, ymax));

    if (x0 == x1 || y0 == y1)
        return nullptr;

    double verts[8][4] = {};
    const double corners[4][2] = { { x0, y0 }, { x0, y1 }, { x1, y0 }, { x1, y1 } };
    int k = 0;
    for (const auto& c : corners) {
        for (double z : { 0.0, 1.0 }) {
            renderer->SetDisplayPoint(c[0], c[1], z);
            renderer->DisplayToWorld();
            const double* w = renderer->GetWorldPoint();
            verts[k][0] = w[0]; verts[k][1] = w[1]; verts[k][2] = w[2];
            ++k;
        }
    }

    vtkNew<vtkPoints> points;
    vtkNew<vtkDoubleArray> coord_array;
    coord_array->SetNumberOfComponents(3);
    coord_array->SetNumberOfTuples(6);
    points->SetData(coord_array);
    vtkNew<vtkDoubleArray> normals;
    normals->SetNumberOfComponents(3);
    normals->SetNumberOfTuples(6);

    computeFrustumPlane(0, verts[0], verts[2], verts[3], points, normals); // left
    computeFrustumPlane(1, verts[7], verts[6], verts[4], points, normals); // right
    computeFrustumPlane(2, verts[5], verts[4], verts[0], points, normals); // bottom
    computeFrustumPlane(3, verts[2], verts[6], verts[7], points, normals); // top
    computeFrustumPlane(4, verts[6], verts[2], verts[0], points, normals); // near
    computeFrustumPlane(5, verts[1], verts[3], verts[7], points, normals); // far

    vtkNew<vtkPlanes> frustum;
    frustum->SetPoints(points);
    frustum->SetNormals(normals);
    return vtkSmartPointer<vtkPlanes>(frustum);
}

std::unordered_set<vtkIdType> penetratingPickCells(vtkPlanes* world_frustum,
    vtkDataSet* data, vtkMatrix4x4* local_to_world)
{
    std::unordered_set<vtkIdType> ids;
    if (!world_frustum || !data || data->GetNumberOfCells() == 0)
        return ids;

    vtkPoints* world_points = world_frustum->GetPoints();
    vtkDataArray* world_normals = world_frustum->GetNormals();
    if (!world_points || !world_normals)
        return ids;

    // 1) 把视锥的 6 个平面从世界空间变换到数据集所在空间：
    vtkNew<vtkMatrix4x4> m;
    if (local_to_world)
        m->DeepCopy(local_to_world);
    vtkNew<vtkMatrix4x4> inv_m;
    inv_m->DeepCopy(m);
    inv_m->Invert();
    vtkNew<vtkMatrix4x4> t_m;
    t_m->DeepCopy(m);
    t_m->Transpose();

    vtkNew<vtkPoints> local_points;
    vtkNew<vtkDoubleArray> local_coords;
    local_coords->SetNumberOfComponents(3);
    local_coords->SetNumberOfTuples(6);
    local_points->SetData(local_coords);
    vtkNew<vtkDoubleArray> local_normals;
    local_normals->SetNumberOfComponents(3);
    local_normals->SetNumberOfTuples(6);

    for (int i = 0; i < 6; ++i) {
        double pw[4] = { 0.0, 0.0, 0.0, 1.0 };
        world_points->GetPoint(i, pw);
        double pl[4] = { 0.0, 0.0, 0.0, 1.0 };
        inv_m->MultiplyPoint(pw, pl);
        const double wpw = (pl[3] != 0.0) ? pl[3] : 1.0;
        local_points->SetPoint(i, pl[0] / wpw, pl[1] / wpw, pl[2] / wpw);

        double nw[4] = { 0.0, 0.0, 0.0, 0.0 };
        world_normals->GetTuple(i, nw);
        double nl[4] = { 0.0, 0.0, 0.0, 0.0 };
        t_m->MultiplyPoint(nw, nl);
        const double len = std::sqrt(nl[0] * nl[0] + nl[1] * nl[1] + nl[2] * nl[2]);
        if (len > 0.0)
            local_normals->SetTuple3(i, nl[0] / len, nl[1] / len, nl[2] / len);
        else
            local_normals->SetTuple3(i, nw[0], nw[1], nw[2]);
    }

    vtkNew<vtkPlanes> local_frustum;
    local_frustum->SetPoints(local_points);
    local_frustum->SetNormals(local_normals);

    // 2) 视锥求交。用默认模式（PreserveTopology 关闭）：输出只含被选中的 cell。
    vtkNew<vtkExtractSelectedFrustum> extract;
    extract->SetInputData(data);
    extract->SetFrustum(local_frustum);
    extract->SetFieldType(vtkSelectionNode::CELL);
    extract->Update();

    auto* out_ds = vtkDataSet::SafeDownCast(extract->GetOutput());
    if (out_ds && out_ds->GetNumberOfCells() > 0) {
        auto* orig_cell_ids = vtkIdTypeArray::SafeDownCast(
            out_ds->GetCellData()->GetArray("vtkOriginalCellIds"));
        if (!orig_cell_ids) {
            spdlog::warn("[AreaPick] penetrating: frustum output missing vtkOriginalCellIds, dataset skipped");
            return ids;
        }
        for (vtkIdType i = 0; i < orig_cell_ids->GetNumberOfTuples(); ++i) {
            const vtkIdType local = orig_cell_ids->GetValue(i);
            if (local >= 0 && local < data->GetNumberOfCells())
                ids.insert(local);
        }
    }

    auto* ug = vtkUnstructuredGrid::SafeDownCast(data);
    if (ug) {
        for (vtkIdType cid = 0; cid < ug->GetNumberOfCells(); ++cid) {
            if (ug->GetCellType(cid) != VTK_POLYHEDRON)
                continue;
            vtkCell* cell = ug->GetCell(cid);
            if (cell && polyhedronIntersectsFrustum(cell, local_frustum))
                ids.insert(cid);
            else
                ids.erase(cid);
        }
    }
    return ids;
}

std::unordered_set<vtkIdType> penetratingPickPoints(vtkPlanes* world_frustum,
    vtkPoints* points, const std::vector<unsigned char>& selectable,
    vtkMatrix4x4* local_to_world)
{
    std::unordered_set<vtkIdType> ids;
    if (!world_frustum || !points)
        return ids;
    const vtkIdType n = points->GetNumberOfPoints();
    if (selectable.size() != static_cast<size_t>(n))
        return ids;
    for (vtkIdType id = 0; id < n; ++id) {
        if (selectable[static_cast<size_t>(id)] == 0)
            continue;
        double p[3];
        points->GetPoint(id, p);
        if (isPointInFrustum(world_frustum, local_to_world, p[0], p[1], p[2]))
            ids.insert(id);
    }
    return ids;
}

std::unordered_map<vtkProp*, std::unordered_set<vtkIdType>> executePenetratingAreaPicks(
    const std::vector<vtkActor*>& target_actors,
    vtkPlanes* world_frustum)
{
    std::unordered_map<vtkProp*, std::unordered_set<vtkIdType>> result;
    if (target_actors.empty() || !world_frustum)
        return result;

    for (vtkActor* actor : target_actors) {
        if (!actor)
            continue;
        auto* mapper = vtkPolyDataMapper::SafeDownCast(actor->GetMapper());
        if (!mapper)
            continue;
        auto* poly = vtkPolyData::SafeDownCast(mapper->GetInput());
        if (!poly || poly->GetNumberOfCells() == 0)
            continue;

        auto ids = penetratingPickCells(world_frustum, poly, actor->GetMatrix());
        const vtkIdType picked_count = static_cast<vtkIdType>(ids.size());
        if (picked_count == 0)
            continue;
        const vtkIdType cell_count = poly->GetNumberOfCells();
        spdlog::debug("[AreaPick] penetrating actor: cells={} picked={}",
            cell_count, picked_count);
        result[actor] = std::move(ids);
    }

    spdlog::debug("[AreaPick] penetrating targets={} hit actor count={}",
        target_actors.size(), result.size());

    return result;
}

bool isPointInFrustum(vtkPlanes* world_frustum, vtkMatrix4x4* local_to_world,
    double lx, double ly, double lz)
{
    if (!world_frustum || world_frustum->GetNumberOfPlanes() < 6)
        return false;
    double world[4] = { lx, ly, lz, 1.0 };
    if (local_to_world)
        local_to_world->MultiplyPoint(world, world);
    return world_frustum->EvaluateFunction(world) <= 0.0;
}

bool isSegmentInFrustum(vtkPlanes* world_frustum, vtkMatrix4x4* local_to_world,
    double lx0, double ly0, double lz0, double lx1, double ly1, double lz1)
{
    if (!world_frustum || world_frustum->GetNumberOfPlanes() < 6)
        return false;
    double w0[4] = { lx0, ly0, lz0, 1.0 };
    double w1[4] = { lx1, ly1, lz1, 1.0 };
    if (local_to_world) {
        local_to_world->MultiplyPoint(w0, w0);
        local_to_world->MultiplyPoint(w1, w1);
    }
    double p0[3] = { w0[0], w0[1], w0[2] };
    double p1[3] = { w1[0], w1[1], w1[2] };

    double t_lo = 0.0, t_hi = 1.0;
    for (vtkIdType i = 0; i < world_frustum->GetNumberOfPlanes(); ++i) {
        vtkPlane* plane = world_frustum->GetPlane(i);
        const double f0 = plane->EvaluateFunction(p0);
        const double f1 = plane->EvaluateFunction(p1);
        if (f0 <= 0.0 && f1 <= 0.0)
            continue;
        if (f0 > 0.0 && f1 > 0.0)
            return false;
        const double t = f0 / (f0 - f1);
        if (f0 > 0.0)
            t_lo = std::max(t_lo, t);
        else
            t_hi = std::min(t_hi, t);
        if (t_lo > t_hi)
            return false;
    }
    return true;
}

bool isWorldPointInScreenBox(vtkRenderer* renderer,
    vtkActor* transform_actor,
    double lx, double ly, double lz,
    int xmin, int ymin, int xmax, int ymax)
{
    if (!renderer)
        return false;
    double world[4] = { lx, ly, lz, 1.0 };
    vtkMatrix4x4* m = transform_actor ? transform_actor->GetMatrix() : nullptr;
    if (m)
        m->MultiplyPoint(world, world);
    renderer->SetWorldPoint(world);
    renderer->WorldToDisplay();
    const double* dp = renderer->GetDisplayPoint();
    return dp[0] >= xmin && dp[0] <= xmax
        && dp[1] >= ymin && dp[1] <= ymax;
}

bool isScreenSegmentIntersectsBox(vtkRenderer* renderer,
    vtkActor* transform_actor,
    double lx0, double ly0, double lz0,
    double lx1, double ly1, double lz1,
    int xmin, int ymin, int xmax, int ymax)
{
    if (!renderer)
        return false;

    // 端点投影路径与 isWorldPointInScreenBox 完全一致
    auto project = [&](double lx, double ly, double lz) {
        double world[4] = { lx, ly, lz, 1.0 };
        vtkMatrix4x4* m = transform_actor ? transform_actor->GetMatrix() : nullptr;
        if (m)
            m->MultiplyPoint(world, world);
        renderer->SetWorldPoint(world);
        renderer->WorldToDisplay();
        const double* dp = renderer->GetDisplayPoint();
        return std::pair<double, double> { dp[0], dp[1] };
    };

    const auto p0 = project(lx0, ly0, lz0);
    const auto p1 = project(lx1, ly1, lz1);

    auto in_box = [&](double x, double y) {
        return x >= xmin && x <= xmax && y >= ymin && y <= ymax;
    };
    if (in_box(p0.first, p0.second) || in_box(p1.first, p1.second))
        return true;

    // Liang–Barsky：2D 线段 vs 轴对齐矩形（无端点落入时判是否穿过）
    const double dx = p1.first - p0.first;
    const double dy = p1.second - p0.second;
    const double p[4] = { -dx, dx, -dy, dy };
    const double q[4] = { p0.first - xmin, xmax - p0.first,
        p0.second - ymin, ymax - p0.second };
    double t0 = 0.0, t1 = 1.0;
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0.0) {
            if (q[i] < 0.0)
                return false; // 平行于该轴且在矩形外
        } else {
            const double r = q[i] / p[i];
            if (p[i] < 0.0) {
                if (r > t1)
                    return false;
                if (r > t0)
                    t0 = r;
            } else {
                if (r < t0)
                    return false;
                if (r < t1)
                    t1 = r;
            }
        }
    }
    return true;
}

} // namespace area_pick
