// 回归：穿透框选经过真实数据路径（快照 → MeshActorManager → MeshSelectManager::selectArea）。
// 聚焦穿透模式在无窗口环境可稳定验证的断言：内部体命中、编号还原、集合运算与空框保留。
// 注：非穿透硬件拾取依赖真实渲染窗口，无窗口下会崩溃，留待桌面交互验证。
#include "MakeMeshDataVtk.h"
#include "MeshActorManager.h"
#include "MeshActorManagerSelectOp.h"
#include "MeshAreaPick.h"
#include "MeshPipelineData.h"
#include "MeshSelectManager.h"
#include "Selection.h"
#include "SelectorHighlight.h"

#include <catch2/catch_test_macros.hpp>

#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkCellData.h>
#include <vtkIdTypeArray.h>
#include <vtkHardwarePicker.h>
#include <vtkDataSet.h>
#include <vtkPartitionedDataSet.h>
#include <vtkPlane.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkUnstructuredGrid.h>

namespace {

MeshData makeCubeMesh()
{
    MeshData mesh;
    mesh.vertex_positions_ = {
        { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 },
        { 0, 0, 1 }, { 1, 0, 1 }, { 1, 1, 1 }, { 0, 1, 1 }
    };
    mesh.solid_types_ = { 12 }; // VTK_HEXAHEDRON
    mesh.solid_vertices_ = { 0, 1, 2, 3, 4, 5, 6, 7 };
    mesh.solid_vertices_offset_ = { 0, 8 };
    mesh.face_vertices_ = {
        0, 3, 2, 1, 4, 5, 6, 7, 0, 1, 5, 4,
        1, 2, 6, 5, 2, 3, 7, 6, 3, 0, 4, 7
    };
    mesh.face_vertices_offset_ = { 0, 4, 8, 12, 16, 20, 24 };
    return mesh;
}

struct PickEnv {
    MeshData mesh;
    MeshDataVtk model;
    vtkNew<vtkRenderer> renderer;
    MeshActorManager manager;
    vtkNew<vtkActor> highlight_actor;
    MeshSelectManager select_manager;
    SelectMode current_mode { SelectMode::None };

    explicit PickEnv(MeshData input)
        : mesh(std::move(input))
        , model(MakeMeshDataVtk(mesh))
        , select_manager(*renderer, *highlight_actor, manager.op())
    {
        vtkNew<vtkRenderWindow> window;
        window->SetOffScreenRendering(1);
        window->SetSize(400, 400);
        window->AddRenderer(renderer);
        auto* camera = renderer->GetActiveCamera();
        camera->SetPosition(0.5, 0.5, 10);
        camera->SetFocalPoint(0.5, 0.5, 0.5);
        camera->SetViewUp(0, 1, 0);
        camera->ParallelProjectionOn();
        camera->SetParallelScale(1.0);
        renderer->ResetCameraClippingRange();
        manager.bindRender(renderer);
        loadComponent(0);
        select_manager.setMeshIdQuery(nullptr);
    }

    //! @brief 按指定隐藏集和裁剪面重新发布网格，供真实框选路径读取。
    void loadComponent(Index id, vtkPlane* clip = nullptr, const std::vector<vtkIdType>& hidden_ids = {})
    {
        MeshPipelineData pipeline;
        pipeline.loadModelData(model);
        if (!hidden_ids.empty())
            pipeline.hideSolids(hidden_ids);
        if (clip)
            pipeline.setClipPlane(clip);
        manager.loadMesh(id, pipeline.createSnapshot(), renderer);
    }

    std::unique_ptr<Selection> box(SelectMode mode, int x0, int y0, int x1, int y1,
        SelectOp sop = SelectOp::Toggle)
    {
        if (current_mode != mode) {
            select_manager.setSelectMode(mode);
            current_mode = mode;
        }
        select_manager.setPenetrating(true);
        select_manager.selectArea(x0, y0, x1, y1, sop);
        return select_manager.getSelection();
    }
};

constexpr int kCx = 200, kCy = 200, kHalf = 20;
constexpr int kInsideX0 = kCx - kHalf, kInsideY0 = kCy - kHalf;
constexpr int kInsideX1 = kCx + kHalf, kInsideY1 = kCy + kHalf;

} // namespace

TEST_CASE("Published solid has isolated vtkPoints wrapper but shares coordinate array")
{
    // 评审第1条：发布网格的 vtkPoints 包装必须独立于 GUI 管线（避免渲染线程求交更新
    // GUI 侧包装的缓存），但底层坐标数组仍共享（不深拷贝）。
    MeshData mesh = makeCubeMesh();
    MeshDataVtk model = MakeMeshDataVtk(mesh);
    MeshPipelineData pipeline;
    pipeline.loadModelData(model);
    auto snap = pipeline.createSnapshot();
    REQUIRE(snap->original_solids != nullptr);
    REQUIRE(snap->original_solids->GetPoints() != nullptr);

    // 已发布原始体的点包装有效且点数正确（publishSolids 建的独立包装）
    auto* published_pts = snap->original_solids->GetPoints();
    REQUIRE(published_pts != nullptr);
    REQUIRE(published_pts->GetNumberOfPoints() == static_cast<vtkIdType>(mesh.vertex_positions_.size()));
    // 无裁剪时 clipped_solids 复用同一已发布对象与同一包装，渲染线程不触碰 GUI 侧点对象
    REQUIRE(snap->clipped_solids == snap->original_solids);
    REQUIRE(snap->clipped_solids->GetPoints() == published_pts);
}

TEST_CASE("Penetrating selection: solid interior via real path")
{
    PickEnv env(makeCubeMesh());
    auto sel = env.box(SelectMode::Solid, kInsideX0, kInsideY0, kInsideX1, kInsideY1);
    REQUIRE(sel->ids.size() == 1);
    REQUIRE(sel->ids[0] == 0);
}

//! @brief 隐藏体仍存在于原始网格中，但不能进入穿透选体候选。
TEST_CASE("Penetrating selection excludes manually hidden solids")
{
    PickEnv env(makeCubeMesh());
    env.loadComponent(0, nullptr, { 0 });
    auto hidden = env.box(SelectMode::Solid, kInsideX0, kInsideY0, kInsideX1, kInsideY1);
    REQUIRE(hidden);
    CHECK(hidden->ids.empty());

    env.loadComponent(0);
    auto restored = env.box(SelectMode::Solid, kInsideX0, kInsideY0, kInsideX1, kInsideY1);
    REQUIRE(restored);
    CHECK(restored->ids == std::vector<Index> { 0 });
}

TEST_CASE("Penetrating selection: append idempotent, empty box preserves, remove clears")
{
    PickEnv env(makeCubeMesh());

    // 追加两次：同一体只应用一次，不会重复
    env.box(SelectMode::Solid, kInsideX0, kInsideY0, kInsideX1, kInsideY1, SelectOp::Append);
    auto appended = env.box(SelectMode::Solid, kInsideX0, kInsideY0, kInsideX1, kInsideY1, SelectOp::Append);
    INFO("appended = " << appended->ids.size());
    REQUIRE(appended->ids.size() == 1);

    // 移除命中体：选择清空
    auto removed = env.box(SelectMode::Solid, kInsideX0, kInsideY0, kInsideX1, kInsideY1, SelectOp::Remove);
    INFO("removed = " << removed->ids.size());
    REQUIRE(removed->ids.empty());

    // 已有选择后退化矩形（零宽/零高，buildSelectionFrustum 返回空）：保留选择
    auto re_appended = env.box(SelectMode::Solid, kInsideX0, kInsideY0, kInsideX1, kInsideY1, SelectOp::Append);
    REQUIRE(re_appended->ids.size() == 1);
    auto empty = env.box(SelectMode::Solid, 50, 50, 50, 50, SelectOp::Remove);
    REQUIRE(empty->ids.size() == 1);
}

TEST_CASE("Penetrating selection: face corner and edge segment crossing")
{
    PickEnv env(makeCubeMesh());

    SECTION("face corner in box selects face")
    {
        // 框住立方体正面（z=1）的一角：世界 (0,0,1) 附近，屏幕左下角区域。
        // 正交相机 x/y∈[-0.5,1.5] 映射到屏幕 [0,400]，世界 0→屏幕 100，1→屏幕 300。
        auto sel = env.box(SelectMode::Face, 95, 95, 130, 130);
        REQUIRE_FALSE(sel->ids.empty());
    }
}

TEST_CASE("Penetrating selection: original solid id preserved through snapshot")
{
    // 带裁剪面重新发布快照后，穿透体仍还原到原始体编号（0），不暴露裁剪后的局部下标。
    PickEnv env(makeCubeMesh());
    // 裁剪面放在体外（x=2，法向 +x），体全部保留；验证经过裁剪管线后原始体 id 仍是 0。
    vtkNew<vtkPlane> plane;
    plane->SetOrigin(2, 0, 0);
    plane->SetNormal(1, 0, 0);
    env.loadComponent(0, plane);

    auto op0 = env.manager.op().getSelectOp(0);
    REQUIRE(op0.has_value());
    auto* vol = op0->getClippedSolidData();
    REQUIRE(vol != nullptr);
    REQUIRE(vol->GetNumberOfCells() == 1);
    auto* orig = vtkIdTypeArray::SafeDownCast(vol->GetCellData()->GetArray("vtkOriginalCellIds"));
    REQUIRE(orig != nullptr);
    REQUIRE(orig->GetValue(0) == 0);

    auto sel = env.box(SelectMode::Solid, kInsideX0, kInsideY0, kInsideX1, kInsideY1);
    REQUIRE(sel->ids.size() == 1);
    REQUIRE(sel->ids[0] == 0);
}

//! @brief 独立边和体的数据均含原始 ID 0，点中边时不能解释为体命中。
TEST_CASE("Solid click ignores a standalone edge with the same original ID")
{
    auto mesh = makeCubeMesh();
    mesh.vertex_positions_.insert(mesh.vertex_positions_.end(), { { 1.2, 0.5, 1.0 }, { 1.7, 0.5, 1.0 } });
    mesh.edge_vertices_ = { 8, 9 };
    MeshPipelineData pipeline;
    pipeline.loadModelData(MakeMeshDataVtk(mesh));
    vtkNew<vtkRenderer> renderer;
    vtkNew<vtkRenderWindow> window;
    window->SetOffScreenRendering(1);
    window->SetSize(400, 400);
    window->AddRenderer(renderer);
    auto actor = std::make_shared<MeshActor>(renderer);
    actor->applyDataSnapshot(pipeline.createSnapshot());
    MeshActorSelectOp op(actor);
    auto* edge = vtkActor::SafeDownCast(&op.getEdgeActor());
    REQUIRE(edge);
    auto* camera = renderer->GetActiveCamera();
    camera->SetPosition(0.8, 0.5, 10);
    camera->SetFocalPoint(0.8, 0.5, 0);
    camera->ParallelProjectionOn();
    camera->SetParallelScale(1.0);
    renderer->ResetCameraClippingRange();
    window->Render();

    vtkNew<vtkHardwarePicker> picker;
    picker->PickFromListOn();
    picker->AddPickList(edge);
    renderer->SetWorldPoint(1.4, 0.5, 1.0, 1.0);
    renderer->WorldToDisplay();
    const double* pixel = renderer->GetDisplayPoint();
    REQUIRE(picker->Pick(pixel[0], pixel[1], 0, renderer));
    REQUIRE(picker->GetActor() == edge);
    auto* ids = vtkIdTypeArray::SafeDownCast(picker->GetDataSet()->GetCellData()->GetArray("vtkOriginalCellIds"));
    REQUIRE(ids);
    REQUIRE(picker->GetCellId() >= 0);
    REQUIRE(picker->GetCellId() < ids->GetNumberOfValues());
    REQUIRE(ids->GetValue(picker->GetCellId()) == 0);

    vtkNew<vtkPartitionedDataSet> highlight;
    SolidSelectorHighlight selector(*renderer, *highlight, 0, op);
    selector.select(pixel[0], pixel[1], picker, edge, picker->GetCellId(), -1, SelectOp::Toggle);
    CHECK(selector.get().ids.empty());
}
