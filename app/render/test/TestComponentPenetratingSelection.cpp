// 回归：组件框选穿透模式经过真实视锥求交路径。
// 穿透走 buildSelectionFrustum + executePenetratingAreaPicks（几何求交，无窗口可测）；
// 非穿透走硬件拾取（依赖真实渲染窗口，无窗口会崩溃，留桌面验证）。
// 测试经 SelectManager 装配，覆盖组件模式分发与 setPenetrating 状态传递。
#include "GeometryActorManager.h"
#include "GeometryActorManagerSelectOp.h"
#include "MakeMeshDataVtk.h"
#include "MeshActorManager.h"
#include "MeshActorManagerSelectOp.h"
#include "MeshPipelineData.h"
#include "SelectManager.h"
#include "Selection.h"

#include <catch2/catch_test_macros.hpp>

#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>

#include <algorithm>
#include <memory>

namespace {

MeshData makeCubeMesh(double z0)
{
    MeshData mesh;
    mesh.vertex_positions_ = {
        { 0, 0, z0 }, { 1, 0, z0 }, { 1, 1, z0 }, { 0, 1, z0 },
        { 0, 0, z0 + 1 }, { 1, 0, z0 + 1 }, { 1, 1, z0 + 1 }, { 0, 1, z0 + 1 }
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

struct ComponentPickEnv {
    // 窗口声明在 renderer 之前：析构时更晚销毁，生命周期覆盖整个测试；
    // 穿透视锥构造依赖 renderer 关联的窗口尺寸与相机参数。
    vtkNew<vtkRenderWindow> window;
    vtkNew<vtkRenderer> renderer;
    MeshActorManager mesh_manager;
    GeometryActorManager geom_manager;
    SelectManager select_manager;

    ComponentPickEnv()
        : select_manager(*renderer, mesh_manager.op(), geom_manager.op())
    {
        window->SetOffScreenRendering(1);
        window->SetSize(400, 400);
        window->AddRenderer(renderer);
        auto* camera = renderer->GetActiveCamera();
        // 相机 z=10 沿 -Z 俯视：z 越大越靠前。
        camera->SetPosition(0.5, 0.5, 10);
        camera->SetFocalPoint(0.5, 0.5, 0.5);
        camera->SetViewUp(0, 1, 0);
        camera->ParallelProjectionOn();
        camera->SetParallelScale(1.0);
        renderer->ResetCameraClippingRange();

        mesh_manager.bindRender(renderer);
        geom_manager.bindRender(renderer);

        // 相机俯视：组件 1 在 z∈[2,3] 为前层，组件 0 在 z∈[0,1] 为后层，xy 投影相同。
        loadMeshComponent(0, 0.0); // 后层
        loadMeshComponent(1, 2.0); // 前层

        select_manager.setSelectMode("Component");
        select_manager.setPenetrating(true);
    }

    void loadMeshComponent(Index id, double z0)
    {
        MeshData input = makeCubeMesh(z0);
        MeshDataVtk model = MakeMeshDataVtk(input);
        MeshPipelineData pipeline;
        pipeline.loadModelData(model);
        mesh_manager.loadMesh(id, pipeline.createSnapshot(), renderer);
    }

    std::unique_ptr<Selection> box(int x0, int y0, int x1, int y1)
    {
        select_manager.selectArea(x0, y0, x1, y1, SelectOp::Toggle);
        return select_manager.getSelection();
    }
};

} // namespace

TEST_CASE("Component penetrating area pick hits front and back components")
{
    ComponentPickEnv env;

    // 框住立方体投影中央（世界 xy∈[0.4,0.6]），两个 z 层的组件都在视锥内。
    auto sel = env.box(180, 180, 220, 220);

    REQUIRE(sel);
    REQUIRE(sel->type == ElementEnum::Component);
    REQUIRE(sel->ids.size() == 2);
    REQUIRE(std::find(sel->ids.begin(), sel->ids.end(), 0) != sel->ids.end());
    REQUIRE(std::find(sel->ids.begin(), sel->ids.end(), 1) != sel->ids.end());
}

TEST_CASE("Component penetrating area pick respects component visibility")
{
    ComponentPickEnv env;

    // 隐藏前层组件 1：穿透框选不应再返回它。
    env.mesh_manager.setVisibility(1, false);
    auto sel = env.box(180, 180, 220, 220);

    REQUIRE(sel);
    REQUIRE(sel->ids.size() == 1);
    REQUIRE(sel->ids[0] == 0);
}

TEST_CASE("Component penetrating area pick ignores components outside the box")
{
    ComponentPickEnv env;

    // 框选完全位于模型投影之外：视锥求交应无命中。
    // 该用例可区分"正确的视锥求交"与"错误地返回全部可见组件"。
    auto sel = env.box(10, 10, 30, 30);

    REQUIRE(sel);
    REQUIRE(sel->ids.empty());
}
