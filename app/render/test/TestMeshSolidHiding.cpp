/**
 * @file TestMeshSolidHiding.cpp
 * @brief 体隐藏与隔离：SolidHideFilter 过滤链及 MeshPipelineData 体显隐管线的回归测试。
 */

#include "MakeMeshData.h"
#include "MakeMeshDataVtk.h"

#include "MeshPipelineData.h"
#include "SolidHideFilter.h"

#include <catch2/catch_test_macros.hpp>
#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkDataSet.h>
#include <vtkDoubleArray.h>
#include <vtkIdList.h>
#include <vtkIdTypeArray.h>
#include <vtkNew.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <vtkUnstructuredGrid.h>
#include <vtkUnsignedCharArray.h>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace {

//! @brief 读取体身份数组，同时断言类型仍是 vtkIdTypeArray（拾取侧按原类型读取）。
std::vector<vtkIdType> solidIdValues(vtkDataSet* data)
{
    auto* ids = vtkIdTypeArray::SafeDownCast(data->GetCellData()->GetArray("vtkOriginalCellIds"));
    REQUIRE(ids != nullptr);
    REQUIRE(std::string(ids->GetClassName()) == "vtkIdTypeArray");
    std::vector<vtkIdType> values(static_cast<std::size_t>(ids->GetNumberOfTuples()));
    for (vtkIdType i = 0; i < ids->GetNumberOfTuples(); ++i)
        values[static_cast<std::size_t>(i)] = ids->GetValue(i);
    return values;
}

//! @brief 表面片按体聚合后去重排序，用于比较幸存的体集合而不是面片数量。
std::vector<vtkIdType> visibleSolidIds(const vtkSmartPointer<vtkPolyData>& surface)
{
    auto values = solidIdValues(surface);
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    return values;
}

//! @brief 读取面管线上透传的 PrecessFaceIds（原模型面 id），并排序便于比对。
std::vector<vtkIdType> faceIdValues(vtkPolyData* poly)
{
    auto* face_ids = vtkIdTypeArray::SafeDownCast(poly->GetCellData()->GetArray("PrecessFaceIds"));
    REQUIRE(face_ids != nullptr);
    std::vector<vtkIdType> values;
    values.reserve(face_ids->GetNumberOfTuples());
    for (vtkIdType i = 0; i < face_ids->GetNumberOfTuples(); ++i)
        values.push_back(face_ids->GetValue(i));
    std::sort(values.begin(), values.end());
    return values;
}

} // namespace

//! @brief 体过滤保留原始身份、属性类型及多面体面流，并支持同一过滤器隐藏后恢复。
TEST_CASE("SolidHideFilter preserves typed attributes and polyhedron topology across restore")
{
    MeshData mesh = MakeMeshData();
    MeshPipelineData data;
    data.loadModelData(MakeMeshDataVtk(mesh));
    auto input = vtkSmartPointer<vtkUnstructuredGrid>::New();
    input->DeepCopy(data.createSnapshot()->original_solids);

    // 添加与六面体重合的多面体，覆盖普通单元与面流单元混合时的复制路径。
    const vtkIdType vertices[] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    const vtkIdType faces[] = { 4, 0, 3, 2, 1, 4, 4, 5, 6, 7,
        4, 0, 1, 5, 4, 4, 1, 2, 6, 5, 4, 2, 3, 7, 6, 4, 3, 0, 4, 7 };
    input->InsertNextCell(VTK_POLYHEDRON, 8, vertices, 6, faces);
    vtkNew<vtkIdTypeArray> original_ids;
    original_ids->SetName("vtkOriginalCellIds");
    vtkNew<vtkDoubleArray> values;
    values->SetName("CellValues");
    values->SetNumberOfComponents(2);
    for (vtkIdType id = 0; id < 3; ++id) {
        original_ids->InsertNextValue(9007199254740993LL + id);
        values->InsertNextTuple2(static_cast<double>(id), 0.5 + static_cast<double>(id));
    }
    input->GetCellData()->AddArray(original_ids);
    input->GetCellData()->AddArray(values);

    std::vector<vtkIdType> hidden_ids;
    std::vector<vtkIdType> expected_ids;
    SECTION("empty hidden set") { expected_ids = { 0, 1, 2 }; }
    SECTION("invalid hidden IDs")
    {
        hidden_ids = { -1, 3 };
        expected_ids = { 0, 1, 2 };
    }
    SECTION("duplicates and one hidden cell")
    {
        hidden_ids = { 0, 0, -1, 3 };
        expected_ids = { 1, 2 };
    }
    SECTION("only the polyhedron remains")
    {
        hidden_ids = { 0, 1 };
        expected_ids = { 2 };
    }
    SECTION("all cells hidden") { hidden_ids = { 0, 1, 2 }; }

    vtkNew<vtkIdTypeArray> hidden;
    for (auto id : hidden_ids)
        hidden->InsertNextValue(id);
    vtkNew<SolidHideFilter> filter;
    filter->SetInputData(input);
    filter->SetHiddenCellIds(hidden);
    filter->Update();
    const auto check_output = [&](const std::vector<vtkIdType>& expected) {
        auto* output = filter->GetOutput();
        REQUIRE(output->GetNumberOfCells() == static_cast<vtkIdType>(expected.size()));
        CHECK(output->GetPoints() == input->GetPoints());
        auto* ids = vtkIdTypeArray::SafeDownCast(output->GetCellData()->GetArray("vtkOriginalCellIds"));
        auto* attributes = vtkDoubleArray::SafeDownCast(output->GetCellData()->GetArray("CellValues"));
        REQUIRE(ids != nullptr);
        REQUIRE(attributes != nullptr);
        CHECK(ids->GetNumberOfTuples() == static_cast<vtkIdType>(expected.size()));
        CHECK(attributes->GetNumberOfTuples() == static_cast<vtkIdType>(expected.size()));
        REQUIRE(attributes->GetNumberOfComponents() == 2);
        for (vtkIdType id = 0; id < static_cast<vtkIdType>(expected.size()); ++id) {
            const auto original_id = expected[static_cast<std::size_t>(id)];
            CHECK(ids->GetValue(id) == original_ids->GetValue(original_id));
            CHECK(attributes->GetComponent(id, 1) == values->GetComponent(original_id, 1));
            CHECK(output->GetCellType(id) == input->GetCellType(original_id));
            vtkNew<vtkIdList> actual_stream;
            vtkNew<vtkIdList> original_stream;
            output->GetFaceStream(id, actual_stream);
            input->GetFaceStream(original_id, original_stream);
            REQUIRE(actual_stream->GetNumberOfIds() == original_stream->GetNumberOfIds());
            for (vtkIdType point = 0; point < actual_stream->GetNumberOfIds(); ++point)
                CHECK(actual_stream->GetId(point) == original_stream->GetId(point));
        }
    };
    check_output(expected_ids);

    hidden->Reset();
    hidden->Modified();
    filter->Modified();
    filter->Update();
    check_output({ 0, 1, 2 });
}

//! @brief 体显隐仅改变体输出，内部线框在隐藏集合不变时复用，旧快照保持可读。
TEST_CASE("MeshPipelineData solid visibility preserves snapshots and reuses unchanged internal edges")
{
    MeshData mesh = MakeMeshData();
    MeshPipelineData data;
    data.loadModelData(MakeMeshDataVtk(mesh));
    const auto original = data.createSnapshot();
    // 体身份与面身份都必须保持 vtkIdTypeArray，避免拾取侧按原类型读取失败；
    // 原始体 ID 必须与单元顺序一一对应，体隐藏与拾取才能共用同一 ID 空间。
    const auto original_solid_ids = solidIdValues(original->original_solids);
    REQUIRE(original_solid_ids.size() == static_cast<std::size_t>(original->original_solids->GetNumberOfCells()));
    REQUIRE(!original_solid_ids.empty());
    for (std::size_t i = 0; i < original_solid_ids.size(); ++i)
        CHECK(original_solid_ids[i] == static_cast<vtkIdType>(i));
    REQUIRE(visibleSolidIds(original->solid_surface) == std::vector<vtkIdType>({ 0, 1 }));

    data.hideSolids({ 0, 0, -1, 2 });
    const auto hidden = data.createSnapshot();
    CHECK(visibleSolidIds(hidden->solid_surface) == std::vector<vtkIdType>({ 1 }));
    CHECK(faceIdValues(hidden->visible_faces) == faceIdValues(original->visible_faces));
    CHECK(hidden->solid_internal_edges == original->solid_internal_edges);
    auto* hidden_edges = hidden->solid_internal_edges.GetPointer();
    data.hideSolids({ 0, -1, 2 });
    CHECK(data.createSnapshot()->solid_internal_edges == hidden_edges);

    MeshClipPlane plane;
    plane.enabled = true;
    plane.origin = { -1.0e6, 0.0, 0.0 };
    data.setClipPlane(plane);
    const auto clipped = data.createSnapshot();
    CHECK(clipped->solid_surface->GetNumberOfCells() == 0);
    CHECK(clipped->solid_internal_edges == hidden_edges);
    data.hideFaces({ 0 });
    CHECK(data.createSnapshot()->solid_internal_edges == hidden_edges);
    data.setClipPlane(nullptr);
    data.isolateSolids({ 1 });
    CHECK(data.createSnapshot()->solid_internal_edges == hidden_edges);

    data.showAllSolids();
    CHECK(visibleSolidIds(data.createSnapshot()->solid_surface) == std::vector<vtkIdType>({ 0, 1 }));
    CHECK(faceIdValues(data.createSnapshot()->visible_faces).size() + 1 == faceIdValues(original->visible_faces).size());
    data.isolateSolids({ 0 });
    data.hideSolids({ 0 });
    CHECK(data.createSnapshot()->solid_surface->GetNumberOfCells() == 0);
    CHECK(data.createSnapshot()->solid_internal_edges == original->solid_internal_edges);

    data.showAllSolids();
    CHECK(visibleSolidIds(data.createSnapshot()->solid_surface) == std::vector<vtkIdType>({ 0, 1 }));
    // 重载清理局部体状态，已发布的隐藏快照保持可读。
    data.hideSolids({ 1 });
    data.loadModelData(MakeMeshDataVtk(mesh));
    CHECK(visibleSolidIds(data.createSnapshot()->solid_surface) == std::vector<vtkIdType>({ 0, 1 }));
    CHECK(visibleSolidIds(hidden->solid_surface) == std::vector<vtkIdType>({ 1 }));
    CHECK(visibleSolidIds(original->solid_surface) == std::vector<vtkIdType>({ 0, 1 }));
}

//! @brief 裁剪只剔除体，不得压缩幸存体的原始 ID（拾取与隐藏共用该 ID 空间）。
TEST_CASE("MeshPipelineData keeps original solid ids after clipping")
{
    MeshData mesh = MakeMeshData();
    MeshPipelineData data;
    data.loadModelData(MakeMeshDataVtk(mesh));
    REQUIRE(visibleSolidIds(data.createSnapshot()->solid_surface) == std::vector<vtkIdType>({ 0, 1 }));

    // 平面只保留 x >= 2 的楔体（原始体 1），剔除六面体（原始体 0）。
    // vtkPlane 以函数值 < 0 为内部，故法向取 -x。
    MeshClipPlane plane;
    plane.enabled = true;
    plane.origin = { 2.0, 0.0, 0.0 };
    plane.normal = { -1.0, 0.0, 0.0 };
    data.setClipPlane(plane);
    const auto clipped = data.createSnapshot();
    REQUIRE(visibleSolidIds(clipped->solid_surface) == std::vector<vtkIdType>({ 1 }));

    // 幸存体仍按原始 ID 1 隐藏；若 ID 被压缩为 0，这里会隐藏错误的体。
    data.hideSolids({ 1 });
    CHECK(data.createSnapshot()->solid_surface->GetNumberOfCells() == 0);
}

//! @brief 体范围筛选会压缩单元下标，人工隐藏仍须按原始体 ID 生效，并与裁剪组合。
TEST_CASE("MeshPipelineData maps hidden solid ids onto filtered range output")
{
    MeshData mesh = MakeMeshData();
    mesh.solid_attributes_["solid_value"] = { 0.0, 1.0 };
    MeshPipelineData data;
    data.loadModelData(MakeMeshDataVtk(mesh));

    // 仅保留原始体 1：范围筛选输出只剩一个单元，其新下标为 0。
    data.setScalarConfig(ScalarDisplayConfig { "solid_value", { }, std::array { 1.0, 1.0 } });
    REQUIRE(visibleSolidIds(data.createSnapshot()->solid_surface) == std::vector<vtkIdType>({ 1 }));

    // 隐藏范围外的原始体 0 不应影响结果；若按压缩下标隐藏，会误删体 1。
    data.hideSolids({ 0 });
    CHECK(visibleSolidIds(data.createSnapshot()->solid_surface) == std::vector<vtkIdType>({ 1 }));

    // 隐藏原始体 1 必须命中范围输出中的唯一单元。
    data.hideSolids({ 1 });
    CHECK(data.createSnapshot()->solid_surface->GetNumberOfCells() == 0);

    // 恢复后叠加裁剪：平面只保留 x >= 2 的楔体，幸存体仍保持原始 ID 1。
    data.showAllSolids();
    MeshClipPlane plane;
    plane.enabled = true;
    plane.origin = { 2.0, 0.0, 0.0 };
    plane.normal = { -1.0, 0.0, 0.0 };
    data.setClipPlane(plane);
    CHECK(visibleSolidIds(data.createSnapshot()->solid_surface) == std::vector<vtkIdType>({ 1 }));
    data.hideSolids({ 1 });
    CHECK(data.createSnapshot()->solid_surface->GetNumberOfCells() == 0);
    CHECK(data.createSnapshot()->clipped_solids->GetNumberOfCells() == 0);

    // 范围关闭后按当前隐藏集合生成未裁剪的缓存，避免复用范围生效前的结果。
    data.setScalarConfig(std::nullopt);
    data.setClipPlane(nullptr);
    CHECK(visibleSolidIds(data.createSnapshot()->solid_surface) == std::vector<vtkIdType>({ 0 }));
}

//! @brief 零单元输入按透传统一处理：保留点集，不再走独立的提前返回分支。
TEST_CASE("SolidHideFilter passes through empty grids with points intact")
{
    vtkNew<vtkUnstructuredGrid> input;
    vtkNew<vtkPoints> points;
    points->InsertNextPoint(0.0, 0.0, 0.0);
    input->SetPoints(points);

    // 与 createSolidGrid 一致：连通性与多面体面/面位置成对提供（此处均为空）。
    vtkNew<vtkUnsignedCharArray> cell_types;
    vtkNew<vtkCellArray> cells;
    vtkNew<vtkCellArray> face_locations;
    vtkNew<vtkCellArray> faces;
    input->SetPolyhedralCells(cell_types, cells, face_locations, faces);

    vtkNew<SolidHideFilter> filter;
    filter->SetInputData(input);
    filter->Update();
    CHECK(filter->GetOutput()->GetNumberOfCells() == 0);
    CHECK(filter->GetOutput()->GetPoints() == input->GetPoints());
}
