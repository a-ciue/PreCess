/**
 * @file TestRenderWindowMeshUpdates.cpp
 * @brief 不显示窗口地验证网格更新与属性渲染取消之间的边界，需要可用的 OpenGL 上下文。
 */
#include "MakeMeshData.h"
#include "MakeMeshDataVtk.h"
#include "MeshActorManager.h"
#include "MeshActorSelectOp.h"
#include "QRenderWindow.h"
#include "QRenderWindowStyle.h"
#include "QSelection.h"
#include "renderStrategy/AttributeOperator.h"

#include <QGuiApplication>
#include <QImage>
#include <QImageWriter>
#include <QQuickRenderControl>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vtkActor.h>
#include <vtkActorCollection.h>
#include <vtkCamera.h>
#include <vtkCellData.h>
#include <vtkCompositePolyDataMapper.h>
#include <vtkDisplaySizedImplicitPlaneRepresentation.h>
#include <vtkDisplaySizedImplicitPlaneWidget.h>
#include <vtkIdTypeArray.h>
#include <vtkPartitionedDataSet.h>
#include <vtkPolyDataMapper.h>
#include <vtkTexture.h>
#include <vtkUnstructuredGrid.h>

namespace {
/** @brief 启用真实 VTK 渲染队列，同时让测试窗口保持离屏。 */
void ensureTestApplication()
{
#ifdef Q_OS_WIN
    qputenv("QT_QPA_PLATFORM", "windows");
#else
    qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    QQuickVTKItem::setGraphicsApi();
    static int argc = 1;
    static char app_name[] = "TestRenderWindowMeshUpdates";
    static char* argv[] = { app_name, nullptr };
    static QGuiApplication app(argc, argv);
}

/** @brief 可注入迟到选择的视口，正常选择仍经真实拾取和渲染回传生成。 */
struct InspectableRenderWindow : QRenderWindow {
    using QRenderWindow::ElementSelection;
    using QRenderWindow::queueSelection;
};

/** @brief 由渲染控制器同步真实 VTK 回调，整个过程不显示 Qt Quick 窗口。 */
struct MeshUpdateViewport {
    QQuickRenderControl control;
    QQuickWindow window { &control };
    InspectableRenderWindow item;

    /** @brief 初始化离屏场景，避免使用 show() 驱动渲染队列。 */
    MeshUpdateViewport()
    {
        window.resize(320, 240);
        item.setParentItem(window.contentItem());
        item.setSize(QSizeF(320, 240));
        // 离屏测试仍需 OpenGL；无图形上下文的 CI 服务按环境条件跳过。
        if (!control.initialize())
            SKIP("No usable OpenGL scene graph; this viewport integration test requires OpenGL.");
    }

    /** @brief 在控件析构前释放场景图及其 VTK 资源。 */
    ~MeshUpdateViewport() { control.invalidate(); }

    /** @brief 消费已排队的网格安装及着色，并确认窗口始终不可见。 */
    void flush()
    {
        bool completed = false;
        item.dispatch_async([&completed](vtkRenderWindow*, QQuickVTKItem::vtkUserData) { completed = true; });
        control.polishItems();
        control.beginFrame();
        control.sync();
        control.endFrame();
        REQUIRE(completed);
        REQUIRE_FALSE(window.isVisible());
    }
};
}

TEST_CASE("Mesh reload preserves non-scalar rendering and explicit scalar cancellation still works", "[scalar-range][no-window]")
{
    ensureTestApplication();
    QTemporaryDir directory;
    REQUIRE(directory.isValid());
    const auto texture_path = directory.filePath("texture.png");
    {
        QImage image(2, 2, QImage::Format_RGB32);
        image.fill(Qt::white);
        QImageWriter texture_writer(texture_path, "PNG");
        const bool texture_saved = texture_writer.write(image);
        INFO(texture_path.toStdString());
        INFO(texture_writer.errorString().toStdString());
        REQUIRE(texture_saved);
    }

    auto mesh = MakeMeshDataWithAtri();
    MeshUpdateViewport viewport;
    viewport.item.loadMeshData(7, MakeMeshDataVtk(mesh));
    QRenderWindow::Data* scene = nullptr;
    viewport.item.dispatch_async([&scene](vtkRenderWindow*, QQuickVTKItem::vtkUserData user_data) {
        scene = QRenderWindow::Data::SafeDownCast(user_data);
    });
    viewport.flush();
    REQUIRE(scene);
    const auto actor = scene->mesh_actor_manager_->getComponentActor(7);
    REQUIRE(actor);
    AttributeOperator attributes(actor.get());

    // 普通网格重载不应额外执行通用取消：UV 贴图应保持绑定。
    REQUIRE(viewport.item.setAttriMode(7, "v_uv_2", static_cast<int>(Mode::UV), { { "texture_path", texture_path } }));
    viewport.flush();
    vtkSmartPointer<vtkTexture> texture = attributes.getFaceActor()->GetTexture();
    REQUIRE(texture);
    viewport.item.loadMeshData(7, MakeMeshDataVtk(mesh));
    viewport.flush();
    CHECK(attributes.getFaceActor()->GetTexture() == texture.GetPointer());

    // 向量策略同样不能因缺少标量配置而被取消。
    REQUIRE(viewport.item.setAttriMode(7, "f_normal_3", static_cast<int>(Mode::VECTOR), { }));
    viewport.flush();
    REQUIRE(attributes.getGlyph3DActor()->GetVisibility());
    viewport.item.loadMeshData(7, MakeMeshDataVtk(mesh));
    viewport.flush();
    CHECK(attributes.getGlyph3DActor()->GetVisibility());
    viewport.item.cancelComponentAttri(7);
    viewport.flush();
    CHECK_FALSE(attributes.getGlyph3DActor()->GetVisibility());

    // 无筛选时取消标量也必须关闭着色，不能只删除快照中的配置。
    REQUIRE(viewport.item.setAttriMode(7, "f_scalar_1", static_cast<int>(Mode::SCALAR), { }));
    viewport.flush();
    REQUIRE(attributes.getFaceMapper()->GetScalarVisibility());
    viewport.item.cancelComponentAttri(7);
    viewport.flush();
    CHECK_FALSE(attributes.getFaceMapper()->GetScalarVisibility());
}

//! @brief 对象树关闭网格后，真实框选回传只带仍可见组件的选中项。
TEST_CASE("Closing a mesh preserves selection on other meshes", "[visibility][no-window]")
{
    ensureTestApplication();
    const bool faces = GENERATE(true, false);
    const bool preselect_b = GENERATE(false, true);
    CAPTURE(faces, preselect_b);
    constexpr Index a = 7;
    constexpr Index b = 8;
    auto mesh_a = MakeMeshData();
    auto mesh_b = MakeMeshData();
    for (auto& point : mesh_b.vertex_positions_)
        point[0] += 6.0;
    MeshUpdateViewport viewport;
    auto& item = viewport.item;
    item.loadMeshData(a, MakeMeshDataVtk(mesh_a));
    item.loadMeshData(b, MakeMeshDataVtk(mesh_b));
    item.setPenetrating(true);
    item.setSelectMode(faces ? "Face" : "Solid");

    QRenderWindow::Data* scene = nullptr;
    item.dispatch_async([&](vtkRenderWindow* window, QQuickVTKItem::vtkUserData data) {
        scene = QRenderWindow::Data::SafeDownCast(data);
        window->SetSize(320, 240);
        auto* camera = scene->renderer_->GetActiveCamera();
        camera->SetPosition(5.0, 0.5, 20.0);
        camera->SetFocalPoint(5.0, 0.5, 0.0);
        camera->ParallelProjectionOn();
        camera->SetParallelScale(5.0);
        scene->renderer_->ResetCameraClippingRange();
    });
    viewport.flush();
    REQUIRE(scene);

    // 通过交互样式在两个不重叠的网格上框选。鼠标事件会触发真实选择回传。
    const auto box = [&](double x) {
        item.dispatch_async([&, x](vtkRenderWindow* window, QQuickVTKItem::vtkUserData) {
            auto* interactor = window->GetInteractor();
            scene->renderer_->SetWorldPoint(x, 0.5, 0.5, 1.0);
            scene->renderer_->WorldToDisplay();
            const auto* pixel = scene->renderer_->GetDisplayPoint();
            const int px = static_cast<int>(pixel[0]), py = static_cast<int>(pixel[1]);
            interactor->SetControlKey(1);
            interactor->SetEventPosition(px - 4, py - 4);
            scene->style_->OnLeftButtonDown();
            interactor->SetEventPosition(px + 4, py + 4);
            scene->style_->OnMouseMove();
            scene->style_->OnLeftButtonUp();
            interactor->SetControlKey(0);
        });
        viewport.flush();
        QCoreApplication::processEvents();
    };
    const auto expect_selection = [&](std::size_t count, Index component) {
        std::unique_ptr<QSelection> selection(item.selectedIDs());
        REQUIRE(selection);
        CHECK(selection->size() == count);
        if (count)
            CHECK(selection->getComponentId() == component);
    };
    const auto highlight_count = [&] {
        int count = 0;
        item.dispatch_async([&](vtkRenderWindow*, QQuickVTKItem::vtkUserData) {
            auto* actors = scene->renderer_->GetActors();
            actors->InitTraversal();
            while (auto* actor = actors->GetNextActor()) {
                auto* mapper = vtkCompositePolyDataMapper::SafeDownCast(actor->GetMapper());
                auto* partitions = mapper ? vtkPartitionedDataSet::SafeDownCast(mapper->GetInputDataObject(0, 0)) : nullptr;
                if (!partitions)
                    continue;
                for (unsigned int i = 0; i < partitions->GetNumberOfPartitions(); ++i) {
                    if (auto* poly = vtkPolyData::SafeDownCast(partitions->GetPartition(i)); poly && poly->GetNumberOfCells() > 0)
                        ++count;
                }
            }
        });
        viewport.flush();
        return count;
    };

    box(0.5);
    expect_selection(1, a);
    const auto actor_a = scene->mesh_actor_manager_->getComponentActor(a);
    const auto actor_b = scene->mesh_actor_manager_->getComponentActor(b);
    REQUIRE(actor_a);
    REQUIRE(actor_b);
    const InspectableRenderWindow::ElementSelection old_a { { 0 }, actor_a->dataGeneration() };
    if (preselect_b)
        box(6.5);
    CHECK(highlight_count() == (preselect_b ? 2 : 1));

    item.setMeshVisibility(a, false);
    viewport.flush();
    QCoreApplication::processEvents();
    expect_selection(preselect_b ? 1 : 0, b);
    CHECK(highlight_count() == (preselect_b ? 1 : 0));

    // 同代次的 A 仍因已关闭被拒绝，后续 B 的真实回传可以继续使用。
    auto stale = std::make_shared<Selection>();
    stale->type = faces ? ElementEnum::Face : ElementEnum::Solid;
    stale->component_id = a;
    stale->ids = { 0 };
    if (faces)
        item.queueSelection(stale, { { a, old_a } }, {}, item.selectionRevision());
    else
        item.queueSelection(stale, {}, { { a, old_a } }, item.selectionRevision());
    QCoreApplication::processEvents();
    expect_selection(preselect_b ? 1 : 0, b);

    if (!preselect_b)
        box(6.5);
    expect_selection(1, b);
    CHECK(highlight_count() == 1);

    // 显示 A 本身也不能恢复旧高亮，不能靠后续显隐命令的全局清选通过。
    item.setMeshVisibility(a, true);
    viewport.flush();
    REQUIRE(actor_a->isVisibilityEnabled());
    expect_selection(1, b);
    CHECK(highlight_count() == 1);
    item.setMeshVisibility(a, false);
    viewport.flush();

    AttributeOperator attributes(actor_b.get());
    if (preselect_b) {
        const auto cell_count = [&] {
            auto* mapper = faces ? attributes.getFaceMapper() : attributes.getSolidMapper();
            mapper->Update();
            return mapper->GetInput()->GetNumberOfCells();
        };
        const auto before = cell_count();
        if (faces)
            item.hideSelectedFaces();
        else
            item.hideSelectedSolids();
        viewport.flush();
        CHECK(cell_count() < before);
    } else {
        if (faces)
            item.isolateSelectedFaces();
        else
            item.isolateSelectedSolids();
        viewport.flush();
        REQUIRE(actor_b->isVisibilityEnabled());
        CHECK_FALSE(actor_a->isVisibilityEnabled());
        auto* mapper = faces ? attributes.getSolidMapper() : attributes.getFaceMapper();
        mapper->Update();
        CHECK(mapper->GetInput()->GetNumberOfCells() == 0);
    }

    CHECK(highlight_count() == 0);
}

//! @brief 通过实际视口入口验证关闭的网格在隔离时跳过裁剪，重新显示后补算。
TEST_CASE("Isolating a mesh leaves hidden meshes pending until shown", "[visibility][no-window]")
{
    ensureTestApplication();
    constexpr Index a = 7;
    constexpr Index b = 8;
    auto mesh_a = MakeMeshData();
    auto mesh_b = MakeMeshData();
    for (auto& point : mesh_b.vertex_positions_)
        point[0] += 6.0;
    MeshUpdateViewport viewport;
    auto& item = viewport.item;
    item.loadMeshData(a, MakeMeshDataVtk(mesh_a));
    item.loadMeshData(b, MakeMeshDataVtk(mesh_b));
    item.setMeshVisibility(a, false);

    QRenderWindow::Data* scene = nullptr;
    item.dispatch_async([&](vtkRenderWindow*, QQuickVTKItem::vtkUserData data) {
        scene = QRenderWindow::Data::SafeDownCast(data);
    });
    viewport.flush();
    REQUIRE(scene);
    const auto actor_a = scene->mesh_actor_manager_->getComponentActor(a);
    const auto actor_b = scene->mesh_actor_manager_->getComponentActor(b);
    REQUIRE(actor_a);
    REQUIRE(actor_b);
    CHECK_FALSE(actor_a->isVisibilityEnabled());
    const MeshActorSelectOp select_a(actor_a);
    const MeshActorSelectOp select_b(actor_b);
    const vtkSmartPointer<vtkUnstructuredGrid> before_clip = select_a.getClippedSolidData();
    REQUIRE(before_clip);
    REQUIRE(before_clip->GetNumberOfCells() == 2);

    // 保留 x >= 2 的体。渲染控件回传平面后，GUI 只为可见的 B 发布裁剪结果。
    item.setMeshClip(true);
    item.dispatch_async([&](vtkRenderWindow*, QQuickVTKItem::vtkUserData) {
        auto* plane = scene->plane_widget_->GetDisplaySizedImplicitPlaneRepresentation();
        plane->SetOrigin(2.0, 0.0, 0.0);
        plane->SetNormal(-1.0, 0.0, 0.0);
        scene->plane_widget_->InvokeEvent(vtkCommand::InteractionEvent);
    });
    viewport.flush();
    QCoreApplication::processEvents();
    viewport.flush();
    QCoreApplication::processEvents();

    auto selected = std::make_shared<Selection>();
    selected->type = ElementEnum::Solid;
    selected->component_id = b;
    selected->ids = { 0 };
    item.queueSelection(selected, {}, { { b, { { 0 }, actor_b->dataGeneration() } } }, item.selectionRevision());
    QCoreApplication::processEvents();
    item.setMeshVisibility(a, false);
    item.isolateSelectedSolids();
    viewport.flush();
    CHECK_FALSE(actor_a->isVisibilityEnabled());
    CHECK(select_a.getClippedSolidData() == before_clip.GetPointer());
    CHECK(actor_b->isVisibilityEnabled());
    CHECK(select_b.getClippedSolidData()->GetNumberOfCells() == 1);

    item.setMeshVisibility(a, true);
    viewport.flush();
    CHECK(actor_a->isVisibilityEnabled());
    auto* clipped = select_a.getClippedSolidData();
    REQUIRE(clipped);
    CHECK(clipped != before_clip.GetPointer());
    REQUIRE(clipped->GetNumberOfCells() == 1);
    auto* ids = vtkIdTypeArray::SafeDownCast(clipped->GetCellData()->GetArray("vtkOriginalCellIds"));
    REQUIRE(ids);
    CHECK(ids->GetValue(0) == 1);
}
