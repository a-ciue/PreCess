// 探针：验证 vtkExtractSelectedFrustum 对 VTK_POLYHEDRON 的部分相交是否与六面体一致。
// 同一立方体分别用标准六面体与多面体表示，用穿过边界的窄框擦过面、棱角，对比命中集合。
// 注意：视锥完全落在单个 cell 内部的"完全包住"场景是 VTK 已知遗留（本 PR 不处理），
// 故这里只用视锥穿过 cell 边界的部分相交场景。
#include "MeshAreaPick.h"

#include <catch2/catch_test_macros.hpp>

#include <vtkCellArray.h>
#include <vtkDoubleArray.h>
#include <vtkNew.h>
#include <vtkPlanes.h>
#include <vtkPoints.h>
#include <vtkSmartPointer.h>
#include <vtkUnsignedCharArray.h>
#include <vtkUnstructuredGrid.h>

namespace {

vtkSmartPointer<vtkPoints> cubePoints()
{
    vtkNew<vtkPoints> pts;
    // 单位立方体 [0,1]^3，8 点顺序与 vtkHexahedron 一致
    pts->InsertNextPoint(0, 0, 0); // 0
    pts->InsertNextPoint(1, 0, 0); // 1
    pts->InsertNextPoint(1, 1, 0); // 2
    pts->InsertNextPoint(0, 1, 0); // 3
    pts->InsertNextPoint(0, 0, 1); // 4
    pts->InsertNextPoint(1, 0, 1); // 5
    pts->InsertNextPoint(1, 1, 1); // 6
    pts->InsertNextPoint(0, 1, 1); // 7
    return pts;
}

vtkSmartPointer<vtkUnstructuredGrid> makeHexCube()
{
    auto grid = vtkSmartPointer<vtkUnstructuredGrid>::New();
    grid->SetPoints(cubePoints());
    vtkIdType ids[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    grid->InsertNextCell(VTK_HEXAHEDRON, 8, ids);
    return grid;
}

vtkSmartPointer<vtkUnstructuredGrid> makePolyCube()
{
    auto grid = vtkSmartPointer<vtkUnstructuredGrid>::New();
    grid->SetPoints(cubePoints());

    vtkNew<vtkUnsignedCharArray> cellTypes;
    cellTypes->InsertNextValue(VTK_POLYHEDRON);

    vtkNew<vtkCellArray> cells; // 多面体的点 id
    vtkIdType pts[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    cells->InsertNextCell(8, pts);

    vtkNew<vtkCellArray> faces; // 6 个四边形面
    vtkIdType f0[4] = { 0, 3, 2, 1 }; // 底 z=0
    vtkIdType f1[4] = { 4, 5, 6, 7 }; // 顶 z=1
    vtkIdType f2[4] = { 0, 1, 5, 4 }; // y=0
    vtkIdType f3[4] = { 1, 2, 6, 5 }; // x=1
    vtkIdType f4[4] = { 2, 3, 7, 6 }; // y=1
    vtkIdType f5[4] = { 3, 0, 4, 7 }; // x=0
    faces->InsertNextCell(4, f0);
    faces->InsertNextCell(4, f1);
    faces->InsertNextCell(4, f2);
    faces->InsertNextCell(4, f3);
    faces->InsertNextCell(4, f4);
    faces->InsertNextCell(4, f5);

    vtkNew<vtkCellArray> faceLocations; // 该 cell 引用的面 id 列表
    vtkIdType faceIds[6] = { 0, 1, 2, 3, 4, 5 };
    faceLocations->InsertNextCell(6, faceIds);

    grid->SetPolyhedralCells(cellTypes, cells, faceLocations, faces);
    return grid;
}

// 轴对齐盒子视锥，法向朝外（VTK 约定：负内正外，EvaluateFunction 验证过）
vtkSmartPointer<vtkPlanes> boxFrustum(
    double x0, double x1, double y0, double y1, double z0, double z1)
{
    vtkNew<vtkPoints> pts;
    pts->InsertNextPoint(x0, 0, 0);
    pts->InsertNextPoint(x1, 0, 0);
    pts->InsertNextPoint(0, y0, 0);
    pts->InsertNextPoint(0, y1, 0);
    pts->InsertNextPoint(0, 0, z0);
    pts->InsertNextPoint(0, 0, z1);
    vtkNew<vtkDoubleArray> normals;
    normals->SetNumberOfComponents(3);
    normals->InsertNextTuple3(-1, 0, 0);
    normals->InsertNextTuple3(1, 0, 0);
    normals->InsertNextTuple3(0, -1, 0);
    normals->InsertNextTuple3(0, 1, 0);
    normals->InsertNextTuple3(0, 0, -1);
    normals->InsertNextTuple3(0, 0, 1);
    vtkNew<vtkPlanes> frustum;
    frustum->SetPoints(pts);
    frustum->SetNormals(normals);
    return frustum;
}

bool hit(vtkUnstructuredGrid* grid, vtkPlanes* frustum)
{
    return !area_pick::penetratingPickCells(frustum, grid, nullptr).empty();
}

} // namespace

TEST_CASE("Frustum polyhedron partial intersection matches hexahedron")
{
    auto hex = makeHexCube();
    auto poly = makePolyCube();

    SECTION("box crossing face - both hit")
    {
        // 窄框穿过 x=1 面，y/z 取体内部一段：与体明确部分相交
        auto f = boxFrustum(0.95, 1.05, 0.2, 0.8, 0.2, 0.8);
        REQUIRE(hit(hex, f));
        REQUIRE(hit(poly, f));
    }
    SECTION("box crossing edge - both hit")
    {
        // 窄框穿过 x=1,y=1 棱，z 取体内部一段
        auto f = boxFrustum(0.95, 1.05, 0.95, 1.05, 0.2, 0.8);
        REQUIRE(hit(hex, f));
        REQUIRE(hit(poly, f));
    }
    SECTION("box crossing corner - both hit")
    {
        // 窄框穿过 x=1,y=1,z=1 角
        auto f = boxFrustum(0.95, 1.05, 0.95, 1.05, 0.95, 1.05);
        REQUIRE(hit(hex, f));
        REQUIRE(hit(poly, f));
    }
    SECTION("box straddling center - both hit")
    {
        // 窄框穿过体中心区域，六个方向都在体内部但边界穿过体
        auto f = boxFrustum(-0.1, 0.5, 0.3, 0.7, 0.3, 0.7);
        REQUIRE(hit(hex, f));
        REQUIRE(hit(poly, f));
    }
    SECTION("box fully outside - both miss")
    {
        auto f = boxFrustum(2.0, 3.0, 2.0, 3.0, 2.0, 3.0);
        REQUIRE_FALSE(hit(hex, f));
        REQUIRE_FALSE(hit(poly, f));
    }
}
