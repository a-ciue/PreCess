// 回归：组件框选穿透模式经过真实视锥求交路径。
// 穿透走 buildSelectionFrustum + executePenetratingAreaPicks（几何求交，无窗口可测）；
// 非穿透走硬件拾取（依赖真实渲染窗口，无窗口会崩溃，留桌面验证）。
#include "ComponentSelectorHighlight.h"
#include "GeometryActorManager.h"
#include "GeometryActorManagerSelectOp.h"
#include "MakeMeshDataVtk.h"
#include "MeshActorManager.h"
#include "MeshActorManagerSelectOp.h"
#include "MeshPipelineData.h"
#include "Selection.h"

#include <catch2/catch_test_macros.hpp>

#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>

#include <algorithm>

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
    vtkNew<vtkRenderer> renderer;
    MeshActorManager mesh_manager;
    GeometryActorManager geom_manager;
    ComponentSelectorHighlight selector;

    ComponentPickEnv()
        : selector(*renderer, mesh_manager.op(), geom_manager.op())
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

        mesh_manager.bindRender(renderer);
        geom_manager.bindRender(renderer);

        loadMeshComponent(0, 0.0); // 前层 z∈[0,1]
        loadMeshComponent(1, 2.0); // 后层 z∈[2,3]，xy 投影与前层相同
    }

    void loadMeshComponent(Index id, double z0)
    {
        MeshData input = makeCubeMesh(z0);
        MeshDataVtk model = MakeMeshDataVtk(input);
        MeshPipelineData pipeline;
        pipeline.loadModelData(model);
        mesh_manager.loadMesh(id, pipeline.createSnapshot(), renderer);
    }
};

} // namespace

TEST_CASE("Component penetrating area pick hits front and back components")
{
    ComponentPickEnv env;
    env.selector.setPenetrating(true);

    // 框住立方体投影中央（世界 xy∈[0.4,0.6]），两个 z 层的组件都在视锥内。
    env.selector.selectArea(180, 180, 220, 220, SelectOp::Toggle);
    auto sel = env.selector.get();

    REQUIRE(sel.type == ElementEnum::Component);
    REQUIRE(sel.ids.size() == 2);
    REQUIRE(std::find(sel.ids.begin(), sel.ids.end(), 0) != sel.ids.end());
    REQUIRE(std::find(sel.ids.begin(), sel.ids.end(), 1) != sel.ids.end());
}

TEST_CASE("Component penetrating area pick respects component visibility")
{
    ComponentPickEnv env;
    env.selector.setPenetrating(true);

    // 隐藏后层组件：穿透框选不应再返回它。
    env.mesh_manager.setVisibility(1, false);
    env.selector.selectArea(180, 180, 220, 220, SelectOp::Toggle);
    auto sel = env.selector.get();

    REQUIRE(sel.ids.size() == 1);
    REQUIRE(sel.ids[0] == 0);
}
