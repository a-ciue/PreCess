/**
 * @file TestRenderWindowLifecycle.cpp
 * @brief 视口场景图销毁与重建的资源生命周期回归测试
 */
#include "ComponentData.h"
#include "GeometryActor.h"
#include "GeometryActorManager.h"
#include "GeometryActorSelectOp.h"
#include "GeometryData.h"
#include "GeometryDataVtk.h"
#include "MakeMeshData.h"
#include "MakeMeshDataVtk.h"
#include "MeshActorManager.h"
#include "ModelLayer.h"
#include "QRenderWindow.h"
#include "QRenderWindowStyle.h"
#include "SessionQuery.h"
#include "ViewportOrientationRepresentation.h"
#include "renderStrategy/AttributeOperator.h"
#include <vtkActor2D.h>
#include <vtkCallbackCommand.h>
#include <vtkCamera.h>
#include <vtkCellData.h>
#include <vtkCubeSource.h>
#include <vtkDisplaySizedImplicitPlaneRepresentation.h>
#include <vtkDisplaySizedImplicitPlaneWidget.h>
#include <vtkGenericOpenGLRenderWindow.h>
#include <vtkIdTypeArray.h>
#include <vtkImageData.h>
#include <vtkObjectFactory.h>
#include <vtkOpenGLTexture.h>
#include <vtkPartitionedDataSet.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPropCollection.h>
#include <vtkTexturedActor2D.h>
#include <vtkTransform.h>

#include <BRepPrimAPI_MakeSphere.hxx>
#include <QGuiApplication>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QScopeGuard>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vtkActor.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkScalarBarActor.h>
#include <vtkTextProperty.h>
#include <vtkWeakPointer.h>

#include <cmath>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {
class CountingTexture : public vtkOpenGLTexture {
public:
    static CountingTexture* New();
    vtkTypeMacro(CountingTexture, vtkOpenGLTexture);
    int uploads {};
    void Render(vtkRenderer* renderer) override
    {
        const auto before = LoadTime.GetMTime();
        Superclass::Render(renderer);
        uploads += before != LoadTime.GetMTime();
    }
};
vtkStandardNewMacro(CountingTexture);

QGuiApplication& testApplication()
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
#ifdef Q_OS_WIN
        qputenv("QT_QPA_PLATFORM", "windows");
#else
        qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    }
    QQuickVTKItem::setGraphicsApi();
    static int argc = 1;
    static char app_name[] = "TestRenderWindowLifecycle";
    static char* argv[] = { app_name, nullptr };
    static QGuiApplication app(argc, argv);
    return app;
}

vtkScalarBarActor* findScalarBar(vtkRenderer* renderer)
{
    auto* props = renderer->GetViewProps();
    props->InitTraversal();
    while (auto* prop = props->GetNextProp()) {
        if (auto* bar = vtkScalarBarActor::SafeDownCast(prop))
            return bar;
    }
    return nullptr;
}
}

// 更新与删除都携带真实组件身份，使界面能够跳过无关组件的统计。
TEST_CASE("Scalar data notifications identify updated and removed components", "[scalar-range][no-window]")
{
    testApplication();
    QRenderWindow item;
    std::vector<Index> changed_components;
    QObject::connect(&item, &QRenderWindow::scalarRangeChanged, &item,
        [&changed_components](Index component_id) { changed_components.push_back(component_id); });
    auto mesh = MakeMeshDataWithAtri();
    item.loadMeshData(7, MakeMeshDataVtk(mesh));
    item.loadMeshData(8, MakeMeshDataVtk(mesh));
    item.deleteComponent(8);
    CHECK(changed_components == std::vector<Index> { 7, 8, 8 });
}

TEST_CASE("Scalar range arguments reject invalid input without changing active state", "[scalar-range]")
{
    testApplication();
    // 仅调用 GUI 参数入口，不创建 QQuickWindow，也不初始化或执行 VTK 渲染。
    QRenderWindow item;
    auto mesh = MakeMeshDataWithAtri();
    item.loadMeshData(7, MakeMeshDataVtk(mesh));
    const int scalar = static_cast<int>(Mode::SCALAR);
    REQUIRE(item.setAttriMode(7, "f_scalar_1", scalar, { { "scalar_range", QVariantList { 0.25, 0.75 } }, { "display_range", QVariantList { 0.25, 0.75 } } }));
    const auto original = item.scalarRangeInfo(7, "f_scalar_1");
    REQUIRE(original.size() == 2);
    const QVariantList invalid_limits {
        QVariantList { 0.0 }, QVariantList { 0.0, 1.0, 2.0 },
        QVariantList { std::numeric_limits<double>::quiet_NaN(), 1.0 },
        QVariantList { 0.0, std::numeric_limits<double>::infinity() }, QVariantList { 2.0, 1.0 },
        QVariantList { "0", 1.0 }, QVariantList { false, 1.0 }, QVariantList { QVariant(), 1.0 },
        QString("0,1"), 1.0, QVariantMap { { "lower", 0.0 }, { "upper", 1.0 } }
    };
    // 字典入口先拒绝错误形状和非数值端点；数据侧继续校验有限性与顺序。
    for (const auto& limits : invalid_limits) {
        CHECK_FALSE(item.setAttriMode(7, "f_scalar_1", scalar, { { "scalar_range", limits } }));
        CHECK_FALSE(item.setAttriMode(7, "f_scalar_1", scalar, { { "display_range", limits } }));
    }
    CHECK_FALSE(item.setAttriMode(7, "missing", scalar, { }));
    CHECK_FALSE(item.setAttriMode(7, "f_normal_3", scalar, { { "display_range", QVariantList { 0.0, 1.0 } } }));
    CHECK(item.scalarRangeInfo(7, "f_scalar_1") == original);
    // 缺省映射、多分量、相等端点及超出原始值域继续支持。
    REQUIRE(item.setAttriMode(7, "f_normal_3", scalar, { }));
    REQUIRE(item.setAttriMode(7, "f_scalar_1", scalar, { { "scalar_range", QVariantList { -2.5, 3.5 } } }));
    REQUIRE(item.setAttriMode(7, "f_scalar_1", scalar, { { "scalar_range", QVariantList { 0.0, 0.0 } } }));
    // 真实 QML 字典和数值数组进入同一接口，省略及空列表均可采用默认配置。
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("viewport", &item);
    QQmlExpression defaults(engine.rootContext(), nullptr, "viewport.setAttriMode(7, 'f_normal_3', 1, {scalar_range: [], display_range: []})");
    const auto accepted = defaults.evaluate();
    INFO(defaults.error().toString().toStdString());
    REQUIRE_FALSE(defaults.hasError());
    REQUIRE(accepted.toBool());
    item.cancelComponentAttri(7);
    CHECK(item.scalarRangeInfo(7, "f_scalar_1") == original);
}

TEST_CASE("Scalar configs restore across source reload without stealing the shared bar", "[scalar-range][no-window]")
{
    testApplication();
    auto mesh = MakeMeshDataWithAtri();
    auto& values = mesh.face_attributes_["f_scalar_1"];
    REQUIRE(values.size() > 3);
    for (size_t id = 0; id < values.size(); ++id)
        values[id] = static_cast<double>(id);
    QRenderWindow item;
    item.loadMeshData(7, MakeMeshDataVtk(mesh));
    item.loadMeshData(8, MakeMeshDataVtk(mesh));
    REQUIRE(item.setAttriMode(7, "f_scalar_1", static_cast<int>(Mode::SCALAR), { { "scalar_range", QVariantList { -2.0, 2.0 } }, { "display_range", QVariantList { 1.0, 3.0 } } }));
    REQUIRE(item.setAttriMode(8, "f_normal_3", static_cast<int>(Mode::SCALAR), { { "scalar_range", QVariantList { 100.0, 200.0 } } }));
    // 通过唯一参数入口传递完整范围，后续检查实际映射范围和筛选单元。
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("viewport", &item);
    QQmlExpression request(engine.rootContext(), nullptr, "viewport.setAttriMode(7, 'f_scalar_1', 1, {scalar_range: [-4, 4], display_range: [1, 3]})");
    const auto accepted = request.evaluate();
    INFO(request.error().toString().toStdString());
    REQUIRE_FALSE(request.hasError());
    REQUIRE(accepted.toBool());
    // 无效请求不能替换任一组件配置，也不能改变场景重建后的共享色柱归属。
    CHECK_FALSE(item.setAttriMode(7, "f_normal_3", static_cast<int>(Mode::SCALAR), { { "scalar_range", QVariantList { 3.0, 1.0 } } }));
    CHECK_FALSE(item.setAttriMode(8, "f_scalar_1", static_cast<int>(Mode::SCALAR), { { "display_range", QVariantList { "bad", 1.0 } } }));
    // 无效请求必须先被拒绝，不能清除当前筛选或破坏共享色柱的恢复依据。
    SECTION("Invalid render modes retain the active scalar display")
    {
        for (const int invalid_mode : { -1, 4, 999 })
            CHECK_FALSE(item.setAttriMode(7, "f_scalar_1", invalid_mode, { }));
    }
    SECTION("Unknown components retain another component's scalar bar")
    {
        CHECK_FALSE(item.setAttriMode(9999, "f_normal_3", static_cast<int>(Mode::RGB), { }));
    }
    std::uint64_t previous_generation = 0;
    for (int cycle = 0; cycle < 3; ++cycle) {
        // 通用窗口不创建原生窗口或 OpenGL 上下文，关闭交互器自动渲染以避免控件触发绘制。
        vtkNew<vtkGenericOpenGLRenderWindow> window;
        window->SetReadyForRendering(false);
        window->SetSize(800, 600);
        vtkNew<vtkRenderWindowInteractor> interactor;
        interactor->EnableRenderOff();
        interactor->SetRenderWindow(window);
        auto user_data = item.initializeVTK(window);
        auto* data = QRenderWindow::Data::SafeDownCast(user_data);
        REQUIRE(data);
        auto owner = data->mesh_actor_manager_->getComponentActor(7);
        auto other = data->mesh_actor_manager_->getComponentActor(8);
        REQUIRE(owner);
        REQUIRE(other);
        AttributeOperator owner_attributes(owner.get());
        AttributeOperator other_attributes(other.get());
        auto* mapper = owner_attributes.getFaceMapper();
        mapper->Update();
        auto* ids = vtkIdTypeArray::SafeDownCast(mapper->GetInput()->GetCellData()->GetArray("PrecessFaceIds"));
        REQUIRE(ids);
        std::vector<vtkIdType> actual_ids;
        for (vtkIdType id = 0; id < ids->GetNumberOfValues(); ++id)
            actual_ids.push_back(ids->GetValue(id));
        std::vector<vtkIdType> expected_ids { 1, 2, 3 };
        if (cycle == 1)
            expected_ids = { 0, 1, 2 };
        else if (cycle == 2) {
            expected_ids.clear();
            for (size_t id = 0; id < values.size(); ++id)
                expected_ids.push_back(static_cast<vtkIdType>(id));
        }
        CHECK(actual_ids == expected_ids);
        CHECK(static_cast<bool>(owner_attributes.getFaceMapper()->GetScalarVisibility()) == (cycle < 2));
        if (cycle < 2) {
            CHECK(owner_attributes.getFaceMapper()->GetScalarRange()[0] == -4.0);
            CHECK(owner_attributes.getFaceMapper()->GetScalarRange()[1] == 4.0);
        }
        CHECK(other_attributes.getFaceMapper()->GetScalarRange()[0] == 100.0);
        CHECK(other_attributes.getFaceMapper()->GetScalarRange()[1] == 200.0);
        auto* scalar_bar = findScalarBar(data->renderer_);
        REQUIRE(scalar_bar);
        CHECK(static_cast<bool>(scalar_bar->GetVisibility()) == (cycle < 2));
        if (cycle < 2)
            CHECK(scalar_bar->GetLookupTable() == owner_attributes.getFaceMapper()->GetLookupTable());
        CHECK((other->dataGeneration() != previous_generation) == (cycle < 2));
        previous_generation = other->dataGeneration();
        CHECK(window->GetGenericWindowId() == nullptr);
        item.destroyingVTK(window, user_data);
        window->RemoveRenderer(data->overlay_renderer_);
        window->RemoveRenderer(data->renderer_);
        // 自动恢复非色柱归属组件，原归属组件的配置必须仍可在下一次场景重建中恢复。
        if (cycle == 0) {
            // 改变筛选结果后重载归属组件和另一组件，验证配置恢复及色柱归属。
            for (auto& value : values)
                value += 1.0;
            item.loadMeshData(7, MakeMeshDataVtk(mesh));
            item.loadMeshData(8, MakeMeshDataVtk(mesh));
        } else if (cycle == 1)
            item.cancelComponentAttri(7);
    }
}

TEST_CASE("QRenderWindow keeps overlay logical sizes across DPR and VTK DPI changes")
{
    testApplication();
    class DprRenderWindow : public QRenderWindow {
    public:
        using QRenderWindow::itemChange;
    };
    DprRenderWindow item;
    for (const double ratio : { 1.0, 1.25, 1.5, 2.0, 1.0 }) {
        item.itemChange(QQuickItem::ItemDevicePixelRatioHasChanged, QQuickItem::ItemChangeData(ratio));
        for (const int dpi : { 72, 144 }) {
            INFO("DPR=" << ratio << ", VTK DPI=" << dpi);
            vtkNew<vtkGenericOpenGLRenderWindow> window;
            window->SetReadyForRendering(false);
            window->SetDPI(dpi);
            window->SetSize(1200, 900);
            vtkNew<vtkRenderWindowInteractor> interactor;
            interactor->EnableRenderOff();
            interactor->SetRenderWindow(window);
            auto user_data = item.initializeVTK(window);
            auto* data = QRenderWindow::Data::SafeDownCast(user_data);
            auto* orientation = ViewportOrientationRepresentation::SafeDownCast(data->orientationWidget->GetRepresentation());
            REQUIRE(orientation != nullptr);
            const int expected_size = static_cast<int>(std::lround(120 * ratio));
            CHECK(orientation->GetSize()[0] == expected_size);
            CHECK(orientation->GetPadding()[0] == static_cast<int>(std::lround(12 * ratio)));
            CHECK(data->scale_bar_axis_->GetUseFontSizeFromProperty());
            const int font_size = data->scale_bar_axis_->GetLabelTextProperty()->GetFontSize();
            CHECK(font_size == static_cast<int>(std::lround(12 * ratio * 72 / dpi)));
            // widget 的视口和命中范围必须随 DPR 一起变，不能只放大贴图。
            data->orientationWidget->SquareResize();
            orientation->BuildRepresentation();
            CHECK(orientation->GetRenderer()->GetSize()[0] == expected_size);
            const int* origin = orientation->GetRenderer()->GetOrigin();
            CHECK(orientation->containsPoint(origin[0] + expected_size / 2, origin[1] + expected_size / 2));
            CHECK_FALSE(orientation->containsPoint(origin[0], origin[1]));
            window->SetSize(1600, 1000);
            data->orientationWidget->SquareResize();
            CHECK(orientation->GetRenderer()->GetSize()[0] == expected_size);
            CHECK(data->scale_bar_axis_->GetLabelTextProperty()->GetFontSize() == font_size);
            item.destroyingVTK(window, user_data);
            window->RemoveRenderer(data->overlay_renderer_);
            window->RemoveRenderer(data->renderer_);
            user_data = nullptr;
        }
    }
}

TEST_CASE("QRenderWindow releases interaction actors before recreating VTK resources")
{
    testApplication();
    QRenderWindow item;

    // 重放 QQuickVTKItem 的初始化/销毁边界，不启动实际渲染。
    for (int cycle = 0; cycle < 3; ++cycle) {
        vtkNew<vtkGenericOpenGLRenderWindow> window;
        window->SetReadyForRendering(false);
        vtkNew<vtkRenderWindowInteractor> interactor;
        interactor->EnableRenderOff();
        interactor->SetRenderWindow(window);
        auto user_data = item.initializeVTK(window);
        auto* data = QRenderWindow::Data::SafeDownCast(user_data);
        REQUIRE(data != nullptr);
        auto* actors = data->renderer_->GetActors();
        // InteractionService 添加点、实线、虚线三个标注 actor；renderer 还可包含选择高亮等 actor。
        REQUIRE(actors->GetNumberOfItems() >= 3);
        vtkWeakPointer<vtkActor> interaction_actor = actors->GetLastActor();
        REQUIRE(interaction_actor.GetPointer() != nullptr);

        REQUIRE(data->style_->HasObserver(vtkCommand::SelectionChangedEvent));
        item.destroyingVTK(window, user_data);
        CHECK_FALSE(data->style_->HasObserver(vtkCommand::SelectionChangedEvent));
        // 即使外部仍持有 style，销毁后的事件也不得访问已释放的服务。
        data->style_->InvokeEvent(vtkCommand::SelectionChangedEvent);
        // RemoveAllViewProps 只能释放 renderer 持有的引用，服务本身也必须及时析构。
        CHECK(interaction_actor.GetPointer() == nullptr);
        window->RemoveRenderer(data->overlay_renderer_);
        window->RemoveRenderer(data->renderer_);
        user_data = nullptr;
    }
}

TEST_CASE("QRenderWindow queues selection updates and discards results for old parameters")
{
    testApplication();
    QRenderWindow item;
    int updates = 0;
    QObject::connect(&item, &QRenderWindow::selectedChanged, &item, [&updates] { ++updates; });
    // 场景尚未创建时清空只排队，GUI 不提前发布完成通知。
    item.setSelectionRevision(1);
    item.setSelectionRevision(1);
    QCoreApplication::processEvents();
    CHECK(updates == 0);
    CHECK(item.selectedIDs() == nullptr);

    for (int cycle = 0; cycle < 2; ++cycle) {
        vtkNew<vtkGenericOpenGLRenderWindow> window;
        window->SetReadyForRendering(false);
        vtkNew<vtkRenderWindowInteractor> interactor;
        interactor->EnableRenderOff();
        interactor->SetRenderWindow(window);
        auto user_data = item.initializeVTK(window);
        auto* data = QRenderWindow::Data::SafeDownCast(user_data);
        REQUIRE(data != nullptr);
        QCoreApplication::processEvents();
        const int before = updates;

        // 选择完成通知只能在 GUI 事件队列消费后送达；切换参数则丢弃旧版本快照。
        data->style_->SetClick();
        data->style_->OnLeftButtonUp();
        CHECK(updates == before);
        if (cycle == 0) {
            item.setSelectionRevision(item.selectionRevision() + 1);
            CHECK(updates == before); // GUI 不模拟清理完成，旧上下文的回传也不能更新新参数。
        }
        QCoreApplication::processEvents();
        CHECK(updates == before + (cycle == 0 ? 0 : 1));
        CHECK(item.selectedIDs() == nullptr); // None 模式的空选择也正常发布

        item.destroyingVTK(window, user_data);
        window->RemoveRenderer(data->overlay_renderer_);
        window->RemoveRenderer(data->renderer_);
        user_data = nullptr;
    }
}

TEST_CASE("Viewport orientation picks visible round handles in viewport coordinates")
{
    testApplication();
    vtkNew<vtkGenericOpenGLRenderWindow> window;
    window->SetReadyForRendering(false);
    window->SetSize(500, 300);
    vtkNew<vtkRenderer> renderer;
    renderer->SetViewport(0.6, 0.2, 0.84, 0.6);
    window->AddRenderer(renderer);
    vtkNew<ViewportOrientationRepresentation> orientation;
    orientation->SetRenderer(renderer);
    orientation->BuildRepresentation();
    const int* origin = renderer->GetOrigin();
    const int center_x = origin[0] + 60;
    const int center_y = origin[1] + 60;

    // 正负 Z 重叠时选择朝向观察者的一端，防止点到被遮住的轴。
    orientation->ComputeInteractionState(center_x, center_y, 1);
    CHECK(orientation->GetPickedAxis() == 2);
    CHECK(orientation->GetPickedDir() == 0);
    orientation->ComputeInteractionState(center_x + 38, center_y, 1);
    CHECK(orientation->GetPickedAxis() == 0);
    CHECK(orientation->GetPickedDir() == 0);
    orientation->ComputeInteractionState(center_x - 38, center_y, 1);
    CHECK(orientation->GetPickedAxis() == 0);
    CHECK(orientation->GetPickedDir() == 1);

    // 使用 VTK 原有的视角选择契约；连续点同轴可以切到反向。
    double event_position[2] { static_cast<double>(center_x - 38), static_cast<double>(center_y) };
    orientation->EndWidgetInteraction(event_position);
    CHECK(orientation->GetBack()[0] == 1.0);
    orientation->EndWidgetInteraction(event_position);
    CHECK(orientation->GetBack()[0] == -1.0);

    orientation->GetTransform()->RotateZ(90);
    orientation->BuildRepresentation();
    orientation->ComputeInteractionState(center_x, center_y + 38, 1);
    CHECK(orientation->GetPickedAxis() == 0);
    CHECK(orientation->GetPickedDir() == 0);
    orientation->ComputeInteractionState(origin[0], origin[1], 1);
    CHECK(orientation->GetInteractionStateAsEnum() == vtkCameraOrientationRepresentation::InteractionStateType::Outside);
    CHECK(orientation->GetPickedAxis() == -1);

    // 拖动仍由原控件处理，且离开圆点后继续完成本次旋转。
    orientation->StartWidgetInteraction(event_position);
    event_position[0] += 12;
    orientation->WidgetInteraction(event_position);
    CHECK(orientation->GetInteractionStateAsEnum() == vtkCameraOrientationRepresentation::InteractionStateType::Rotating);
    CHECK(orientation->GetAzimuth() == -9.0);
    orientation->ComputeInteractionState(0, 0, 0);
    CHECK(orientation->GetInteractionStateAsEnum() == vtkCameraOrientationRepresentation::InteractionStateType::Rotating);

    // 调整窗口后仍按实际像素拾取，不沿用旧视口原点或尺寸。
    orientation->EndWidgetInteraction(event_position);
    orientation->ComputeInteractionState(center_x, center_y + 38, 1);
    CHECK(orientation->GetInteractionStateAsEnum() == vtkCameraOrientationRepresentation::InteractionStateType::Hovering);
    orientation->ApplyInteractionState(vtkCameraOrientationRepresentation::InteractionStateType::Outside);
    window->SetSize(1000, 600);
    orientation->GetTransform()->Identity();
    orientation->BuildRepresentation();
    origin = renderer->GetOrigin();
    orientation->ComputeInteractionState(origin[0] + 196, origin[1] + 120, 1);
    CHECK(orientation->GetPickedAxis() == 0);
    CHECK(orientation->GetPickedDir() == 0);
}

TEST_CASE("Viewport orientation switches camera before and after dragging at a fixed size")
{
    testApplication();
    QRenderWindow item;
    vtkNew<vtkGenericOpenGLRenderWindow> window;
    window->SetReadyForRendering(false);
    window->SetSize(600, 400);
    vtkNew<vtkRenderWindowInteractor> interactor;
    interactor->SetRenderWindow(window);
    interactor->EnableRenderOff();
    auto user_data = item.initializeVTK(window);
    auto* data = QRenderWindow::Data::SafeDownCast(user_data);
    REQUIRE(data != nullptr);
    data->orientationWidget->SquareResize();
    auto* orientation = ViewportOrientationRepresentation::SafeDownCast(data->orientationWidget->GetRepresentation());
    REQUIRE(orientation != nullptr);
    int selections = 0;
    vtkNew<vtkCallbackCommand> selection_observer;
    selection_observer->SetClientData(&selections);
    selection_observer->SetCallback([](vtkObject*, unsigned long, void* client_data, void*) { ++*static_cast<int*>(client_data); });
    data->style_->AddObserver(vtkCommand::SelectionChangedEvent, selection_observer);
    auto* camera = data->renderer_->GetActiveCamera();
    for (int cycle = 0; cycle < 2; ++cycle) {
        if (cycle == 1)
            window->SetSize(1200, 800);
        data->orientationWidget->SquareResize();
        CHECK(orientation->GetRenderer()->GetSize()[0] == 120);
        CHECK(orientation->GetRenderer()->GetSize()[1] == 120);
        const int* origin = orientation->GetRenderer()->GetOrigin();
        const int x = origin[0] + 98;
        const int y = origin[1] + 60;
        camera->SetPosition(0, 0, 1);
        camera->SetViewUp(0, 1, 0);
        orientation->GetTransform()->Identity();
        orientation->BuildRepresentation();
        interactor->SetEventPosition(x, y);
        interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
        interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
        interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
        const double* direction = camera->GetDirectionOfProjection();
        CHECK(direction[0] == -1.0);
        CHECK(direction[1] == 0.0);
        CHECK(direction[2] == 0.0);
        interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
        interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
        interactor->SetEventPosition(x + 12, y + 12);
        interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
        CHECK(orientation->GetInteractionStateAsEnum() == vtkCameraOrientationRepresentation::InteractionStateType::Rotating);
        interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
        CHECK(orientation->GetInteractionStateAsEnum() != vtkCameraOrientationRepresentation::InteractionStateType::Rotating);
    }
    CHECK(selections == 0);
    item.destroyingVTK(window, user_data);
}

TEST_CASE("Clipping widget does not enlarge camera framing on reset or orientation clicks")
{
    testApplication();
    QRenderWindow item;
    vtkNew<vtkGenericOpenGLRenderWindow> window;
    window->SetReadyForRendering(false);
    window->SetSize(600, 400);
    vtkNew<vtkRenderWindowInteractor> interactor;
    interactor->SetRenderWindow(window);
    interactor->EnableRenderOff();
    auto user_data = item.initializeVTK(window);
    auto* data = QRenderWindow::Data::SafeDownCast(user_data);
    REQUIRE(data != nullptr);

    vtkNew<vtkCubeSource> source;
    source->SetBounds(-0.05, 0.05, -0.05, 0.05, -0.05, 0.05);
    vtkNew<vtkPolyDataMapper> mapper;
    mapper->SetInputConnection(source->GetOutputPort());
    vtkNew<vtkActor> actor;
    actor->SetMapper(mapper);
    data->renderer_->AddActor(actor);
    data->renderer_->ResetCamera();
    auto* camera = data->renderer_->GetActiveCamera();
    const double expected_scale = camera->GetParallelScale();
    double expected_bounds[6];
    data->renderer_->ComputeVisiblePropBounds(expected_bounds);

    // 使用实际视口初始化的控件；其屏幕尺寸自适应几何不应参与模型取景。
    auto* plane = data->plane_widget_->GetDisplaySizedImplicitPlaneRepresentation();
    plane->SetOrigin(0, 0, 0);
    data->plane_widget_->On();
    data->orientationWidget->SquareResize();
    auto* orientation = ViewportOrientationRepresentation::SafeDownCast(data->orientationWidget->GetRepresentation());
    REQUIRE(orientation != nullptr);

    SECTION("repeated reset restores the model scale after zooming")
    {
        camera->SetParallelScale(expected_scale * 3);
        for (int cycle = 0; cycle < 5; ++cycle) {
            INFO("reset cycle=" << cycle);
            plane->BuildRepresentation();
            data->renderer_->ResetCamera();
            CHECK(camera->GetParallelScale() == Catch::Approx(expected_scale));
        }
    }
    SECTION("orientation clicks reset framing without including the clipping widget")
    {
        camera->SetParallelScale(expected_scale * 3);
        for (int cycle = 0; cycle < 5; ++cycle) {
            INFO("orientation cycle=" << cycle);
            camera->SetPosition(0, 0, camera->GetDistance());
            camera->SetViewUp(0, 1, 0);
            orientation->GetTransform()->Identity();
            orientation->BuildRepresentation();
            const int* origin = orientation->GetRenderer()->GetOrigin();
            interactor->SetEventPosition(origin[0] + 98, origin[1] + 60);
            interactor->InvokeEvent(vtkCommand::MouseMoveEvent);
            interactor->InvokeEvent(vtkCommand::LeftButtonPressEvent);
            interactor->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
            CHECK(std::abs(camera->GetDirectionOfProjection()[0]) == 1.0);
            CHECK(camera->GetDirectionOfProjection()[1] == 0.0);
            CHECK(camera->GetDirectionOfProjection()[2] == 0.0);
            CHECK(camera->GetParallelScale() == Catch::Approx(expected_scale));
        }
    }

    double bounds[6];
    data->renderer_->ComputeVisiblePropBounds(bounds);
    for (int i = 0; i < 6; ++i)
        CHECK(bounds[i] == Catch::Approx(expected_bounds[i]));
    CHECK(data->plane_widget_->GetEnabled());
    item.destroyingVTK(window, user_data);
}

TEST_CASE("Viewport orientation reuses its image for unchanged rotation and hover")
{
    testApplication();
    vtkNew<vtkGenericOpenGLRenderWindow> window;
    window->SetReadyForRendering(false);
    window->SetSize(120, 120);
    vtkNew<vtkRenderer> renderer;
    window->AddRenderer(renderer);
    vtkNew<ViewportOrientationRepresentation> orientation;
    orientation->SetRenderer(renderer);
    orientation->BuildRepresentation();
    vtkNew<vtkPropCollection> props;
    orientation->GetActors2D(props);
    REQUIRE(props->GetNumberOfItems() == 1);
    auto* actor = vtkTexturedActor2D::SafeDownCast(props->GetItemAsObject(0));
    REQUIRE(actor != nullptr);
    REQUIRE(actor->GetTexture() != nullptr);
    auto* image = actor->GetTexture()->GetInput();
    REQUIRE(image != nullptr);
    auto image_time = image->GetMTime();
    void* pixels = image->GetScalarPointer();
    // widget 会反复写相同旋转；图像及存储必须保持不变，避免重复上传。
    for (int i = 0; i < 20; ++i) {
        orientation->GetTransform()->Identity();
        orientation->GetTransform()->RotateZ(0);
        orientation->BuildRepresentation();
    }
    CHECK(image->GetMTime() == image_time);
    CHECK(image->GetScalarPointer() == pixels);
    // 正轴纹理和负轴圆环首帧即可见，验证原生分辨率缓存确实生成。
    auto* positive = static_cast<unsigned char*>(image->GetScalarPointer(103, 60, 0));
    auto* ring = static_cast<unsigned char*>(image->GetScalarPointer(12, 60, 0));
    CHECK(positive[3] > 200);
    CHECK(positive[0] > positive[1]);
    CHECK(ring[3] > 100);
    const int old_state = orientation->GetInteractionState();
    CHECK(orientation->containsPoint(98, 60));
    CHECK_FALSE(orientation->containsPoint(0, 0));
    CHECK(orientation->GetInteractionState() == old_state);
    orientation->ComputeInteractionState(98, 60, 1);
    orientation->BuildRepresentation();
    image_time = image->GetMTime();
    orientation->ComputeInteractionState(99, 60, 1);
    orientation->BuildRepresentation();
    CHECK(image->GetMTime() == image_time);
    orientation->GetTransform()->RotateZ(15);
    orientation->BuildRepresentation();
    CHECK(image->GetMTime() > image_time);
    CHECK(image->GetScalarPointer() == pixels);
    window->SetSize(0, 0);
    CHECK_FALSE(orientation->containsPoint(98, 60));
    CHECK(orientation->ComputeInteractionState(98, 60, 1) == static_cast<int>(vtkCameraOrientationRepresentation::InteractionStateType::Outside));
}

TEST_CASE("Viewport orientation uploads its persistent texture only when pixels change")
{
    testApplication();
    vtkNew<vtkRenderWindow> window;
    window->SetOffScreenRendering(1);
    window->SetMultiSamples(0);
    window->SetSize(120, 120);
    vtkNew<vtkRenderer> renderer;
    window->AddRenderer(renderer);
    vtkNew<ViewportOrientationRepresentation> orientation;
    orientation->SetRenderer(renderer);
    renderer->AddViewProp(orientation);
    orientation->BuildRepresentation();
    vtkNew<vtkPropCollection> props;
    orientation->GetActors2D(props);
    auto* actor = vtkTexturedActor2D::SafeDownCast(props->GetItemAsObject(0));
    REQUIRE(actor != nullptr);
    vtkNew<CountingTexture> texture;
    texture->SetInputData(actor->GetTexture()->GetInput());
    texture->SetColorModeToDirectScalars();
    texture->RepeatOff();
    actor->SetTexture(texture);
    window->Render();
    REQUIRE(texture->uploads == 1);
    for (int i = 0; i < 10; ++i) {
        orientation->GetTransform()->Identity();
        orientation->GetTransform()->RotateZ(0);
        window->Render();
    }
    CHECK(texture->uploads == 1);
    orientation->GetTransform()->RotateZ(15);
    window->Render();
    CHECK(texture->uploads == 2);
    orientation->ComputeInteractionState(60, 60, 1);
    window->Render();
    CHECK(texture->uploads == 3);
    orientation->ComputeInteractionState(61, 60, 1);
    window->Render();
    CHECK(texture->uploads == 3);
    window->SetSize(240, 240);
    window->Render();
    CHECK(texture->uploads == 4);
    CHECK(texture->GetInput()->GetDimensions()[0] == 240);
    CHECK(texture->GetInput()->GetDimensions()[1] == 240);
    orientation->ReleaseGraphicsResources(window);
    window->Render();
    CHECK(texture->uploads == 5);
}

TEST_CASE("QRenderWindow discards stale selection snapshots after mesh reload")
{
    testApplication();
    // queueSelection 为 protected：经子类 using 暴露，避免生产端测试开关。
    struct InspectableRenderWindow : QRenderWindow {
        using QRenderWindow::queueSelection;
    };
    InspectableRenderWindow item;
    int updates = 0;
    QObject::connect(&item, &QRenderWindow::selectedChanged, &item, [&updates] { ++updates; });

    vtkNew<vtkRenderWindow> window;
    vtkNew<vtkRenderWindowInteractor> interactor;
    interactor->SetRenderWindow(window);
    auto user_data = item.initializeVTK(window);
    auto* data = QRenderWindow::Data::SafeDownCast(user_data);
    REQUIRE(data != nullptr);

    MeshData mesh = MakeMeshData();
    MeshDataVtk model_data = MakeMeshDataVtk(mesh);
    item.loadMeshData(7, model_data);
    // 重载本身也会回传一次空选择，先消费掉再记录基线。
    QCoreApplication::processEvents();
    const int baseline = updates;

    // 先发布一条有效选择，作为后续迟到消息不得覆盖的对外快照。
    auto accepted = std::make_shared<Selection>();
    accepted->type = ElementEnum::Face;
    accepted->component_id = 7;
    accepted->ids = { 0, 1 };
    item.queueSelection(accepted, {}, {}, item.selectionRevision());
    QCoreApplication::processEvents();
    REQUIRE(updates == baseline + 1);
    auto* published = item.selectedIDs();
    REQUIRE(published != nullptr);
    CHECK(published->size() == 2);

    // 网格换代后旧代次的选择消息晚到：整批丢弃，内部缓存和对外快照都不能更新。
    auto stale = std::make_shared<Selection>();
    stale->type = ElementEnum::Face;
    stale->component_id = 7;
    stale->ids = { 5 };
    item.queueSelection(stale,
        { { 7, { { 5 }, std::numeric_limits<std::uint64_t>::max() } } }, {},
        item.selectionRevision());
    QCoreApplication::processEvents();
    CHECK(updates == baseline + 1);
    published = item.selectedIDs();
    REQUIRE(published != nullptr);
    CHECK(published->size() == 2);
    CHECK(published->ids(0) == 0);
    CHECK(published->ids(1) == 1);

    // 组件已不在当前管线中同样整批拒绝，空快照也不能把已有选择清掉。
    item.queueSelection(nullptr, { { 8, { { 6 }, 1 } } }, {}, item.selectionRevision());
    QCoreApplication::processEvents();
    CHECK(updates == baseline + 1);
    published = item.selectedIDs();
    REQUIRE(published != nullptr);
    CHECK(published->size() == 2);

    item.destroyingVTK(window, user_data);
    window->RemoveRenderer(data->overlay_renderer_);
    window->RemoveRenderer(data->renderer_);
    user_data = nullptr;
}

//! @brief 只保留全场景所选面或体，并同步纯几何和混合组件的开关。
TEST_CASE("QRenderWindow isolates selected elements across the entire scene", "[visibility][no-window]")
{
    testApplication();
    ModelLayer model;
    ComponentDatas components;
    const auto shape = BRepPrimAPI_MakeSphere(1.0).Shape();
    for (int i = 0; i < 4; ++i) {
        auto component = std::make_unique<ComponentData>();
        if (i < 3) {
            component->mesh = std::make_unique<MeshData>(MakeMeshData());
            component->mesh->blocks_.clear();
            component->mesh->solid_attributes_["solid_range"] = { 0.0, 1.0 };
        }
        component->geometry = std::make_unique<GeometryData>();
        component->geometry->setRootShape(shape);
        components.push_back(std::move(component));
    }
    const Index model_id = model.addModel("isolation fixture", std::move(components));
    const auto ids = model.modelById(model_id)->componentIds();
    session::SessionQuery session_query(model);
    QModelQuery query(&session_query);
    struct InspectableRenderWindow : QRenderWindow {
        using QRenderWindow::queueSelection;
        using QRenderWindow::ElementSelection;
    } item;
    item.setModelQuery(&query);
    item.onModelChanged(model_id);

    // 用新场景重放 GUI 快照，读取最终渲染输出，无需创建原生窗口。
    const auto inspect = [&](auto check_scene) {
        vtkNew<vtkGenericOpenGLRenderWindow> window;
        window->SetReadyForRendering(false);
        vtkNew<vtkRenderWindowInteractor> interactor;
        interactor->EnableRenderOff();
        interactor->SetRenderWindow(window);
        auto user_data = item.initializeVTK(window);
        auto* scene = QRenderWindow::Data::SafeDownCast(user_data);
        REQUIRE(scene);
        const auto cleanup = qScopeGuard([&] {
            item.destroyingVTK(window, user_data);
            window->RemoveRenderer(scene->overlay_renderer_);
            window->RemoveRenderer(scene->renderer_);
        });
        check_scene(*scene);
    };

    bool faces = false;
    bool stale = false;
    SECTION("selected faces") { faces = true; }
    SECTION("selected solids") {}
    SECTION("range change immediately clears the cached solid selection") { stale = true; }

    int notifications = 0;
    const auto conn = QObject::connect(&item, &QRenderWindow::componentVisibilityChanged, &item,
        [&](Index id, bool mesh, bool geometry) {
            ++notifications;
            CHECK(mesh == (id == ids[0] || id == ids[1]));
            CHECK_FALSE(geometry);
        });
    item.isolateSelectedSolids();
    CHECK(notifications == 0);

    inspect([&](auto& scene) {
        std::unordered_map<Index, InspectableRenderWindow::ElementSelection> selection;
        for (std::size_t i = 0; i < 2; ++i) {
            const auto actor = scene.mesh_actor_manager_->getComponentActor(ids[i]);
            REQUIRE(actor);
            selection.emplace(ids[i], InspectableRenderWindow::ElementSelection {
                { 0 }, actor->dataGeneration() });
        }
        const auto unselected_actor = scene.mesh_actor_manager_->getComponentActor(ids[2]);
        REQUIRE(unselected_actor);
        const InspectableRenderWindow::ElementSelection unselected {
            { 0 }, unselected_actor->dataGeneration() };
        auto packet = std::make_shared<Selection>();
        packet->type = faces ? ElementEnum::Face : ElementEnum::Solid;
        packet->ids = { 0 };
        item.queueSelection(packet, faces ? selection : decltype(selection) {},
            faces ? decltype(selection) {} : selection, item.selectionRevision());
        QCoreApplication::processEvents();
        if (stale) {
            REQUIRE(item.setAttriMode(ids[0], "solid_range", static_cast<int>(Mode::SCALAR),
                { { "display_range", QVariantList { 1.0, 1.0 } } }));
            item.isolateSelectedSolids(); // 渲染队列尚未回传空选择。
            CHECK(notifications == 0);
        } else {
            if (faces)
                item.isolateSelectedFaces();
            else
                item.isolateSelectedSolids();
            // 未选网格只改开关，网格代次仍相同，也不能接收其迟到选择。
            item.queueSelection(packet, {}, { { ids[2], unselected } }, item.selectionRevision());
            QCoreApplication::processEvents();
            item.isolateSelectedSolids();
        }
    });
    CHECK(notifications == (stale ? 0 : 4));

    // 重放真实快照，核对显示开关和过滤后的绘制输入。
    inspect([&](auto& scene) {
        for (std::size_t i = 0; i < ids.size(); ++i) {
            auto geometry = scene.geometry_actor_manager_->getComponentActor(ids[i]);
            REQUIRE(geometry);
            CHECK(geometry->isVisible() == stale);
            auto actor = scene.mesh_actor_manager_->getComponentActor(ids[i]);
            if (i == 3) {
                CHECK_FALSE(actor);
            } else {
                REQUIRE(actor);
                CHECK(actor->isVisibilityEnabled() == (stale || i < 2));
                if (!stale && i < 2) {
                    AttributeOperator attributes(actor.get());
                    CHECK(attributes.getFaceMapper()->GetInput()->GetNumberOfCells() == (faces ? 1 : 0));
                    CHECK((attributes.getSolidMapper()->GetInput()->GetNumberOfCells() > 0) == !faces);
                    CHECK(attributes.getEdgeMapper()->GetInput()->GetNumberOfCells() == 0);
                }
            }
        }
    });
    QObject::disconnect(conn);
    if (!stale) {
        item.setMeshVisibility(ids[0], true);
        inspect([&](auto& scene) {
            const auto restored = scene.mesh_actor_manager_->getComponentActor(ids[0]);
            REQUIRE(restored);
            AttributeOperator attributes(restored.get());
            CHECK(attributes.getFaceMapper()->GetInput()->GetNumberOfCells() > 1);
            CHECK(attributes.getSolidMapper()->GetInput()->GetNumberOfCells() > 0);
            CHECK(attributes.getEdgeMapper()->GetInput()->GetNumberOfCells() > 0);
            CHECK_FALSE(scene.geometry_actor_manager_->getComponentActor(ids[0])->isVisible());
            CHECK_FALSE(scene.mesh_actor_manager_->getComponentActor(ids[2])->isVisibilityEnabled());
        });
    }
}

TEST_CASE("QRenderWindow applies requested surface precision across scene rebuilds", "[precision]")
{
    testApplication();
    QRenderWindow item;
    int updates = 0;
    QObject::connect(&item, &QRenderWindow::surfacePrecisionChanged, &item, [&updates] { ++updates; });
    item.setSurfacePrecision(3);
    CHECK(item.getSurfacePrecision() == 3);
    CHECK(updates == 1);
    item.setSurfacePrecision(3); // 同档设置无变化，不重复更新。
    item.setSurfacePrecision(-1);
    item.setSurfacePrecision(4);
    CHECK(item.getSurfacePrecision() == 3);
    CHECK(updates == 1);
    const auto sphere = BRepPrimAPI_MakeSphere(10.0).Shape();

    // 请求先于场景存在：初始化即把当前档位应用到新 manager 与后续加载的组件。
    vtkNew<vtkGenericOpenGLRenderWindow> window;
    window->SetReadyForRendering(false);
    vtkNew<vtkRenderWindowInteractor> interactor;
    interactor->EnableRenderOff();
    interactor->SetRenderWindow(window);
    auto user_data = item.initializeVTK(window);
    auto* data = QRenderWindow::Data::SafeDownCast(user_data);
    data->geometry_actor_manager_->loadGeometry({ sphere, 123, nullptr });
    auto actor = data->geometry_actor_manager_->getComponentActor(123);
    REQUIRE(actor != nullptr);
    auto* mapper = vtkPolyDataMapper::SafeDownCast(GeometryActorSelectOp(actor).getPolyActor().GetMapper());
    REQUIRE(mapper != nullptr);
    auto* polygons = mapper->GetInput();
    REQUIRE(polygons != nullptr);
    const auto triangle_count = polygons->GetNumberOfCells();
    CHECK(triangle_count > 0);
    actor.reset();
    item.destroyingVTK(window, user_data);
    window->RemoveRenderer(data->overlay_renderer_);
    window->RemoveRenderer(data->renderer_);

    // 场景重建沿用目标档位，并为真实几何恢复相同精度的显示数据。
    vtkNew<vtkGenericOpenGLRenderWindow> rebuilt_window;
    rebuilt_window->SetReadyForRendering(false);
    vtkNew<vtkRenderWindowInteractor> rebuilt_interactor;
    rebuilt_interactor->EnableRenderOff();
    rebuilt_interactor->SetRenderWindow(rebuilt_window);
    user_data = item.initializeVTK(rebuilt_window);
    auto* rebuilt = QRenderWindow::Data::SafeDownCast(user_data);
    rebuilt->geometry_actor_manager_->loadGeometry({ sphere, 123, nullptr });
    QCoreApplication::processEvents();
    CHECK(item.getSurfacePrecision() == 3);
    auto rebuilt_actor = rebuilt->geometry_actor_manager_->getComponentActor(123);
    REQUIRE(rebuilt_actor != nullptr);
    auto* rebuilt_mapper = vtkPolyDataMapper::SafeDownCast(GeometryActorSelectOp(rebuilt_actor).getPolyActor().GetMapper());
    REQUIRE(rebuilt_mapper != nullptr);
    auto* rebuilt_polygons = rebuilt_mapper->GetInput();
    REQUIRE(rebuilt_polygons != nullptr);
    CHECK(rebuilt_polygons->GetNumberOfCells() == triangle_count);
    rebuilt_actor.reset();
    item.destroyingVTK(rebuilt_window, user_data);
    rebuilt_window->RemoveRenderer(rebuilt->overlay_renderer_);
    rebuilt_window->RemoveRenderer(rebuilt->renderer_);
}
