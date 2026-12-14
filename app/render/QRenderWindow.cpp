#include "QRenderWindow.h"
#include "FeatureSystem.h"
#include "GeometryActorManager.h"
#include "GeometryDataVtk.h"
#include "InteractionService.h"
#include "InteractionState.h"
#include "MeshActorManager.h"
#include "MeshIdQuery.h"
#include "QFeatureSystemAdaptor.h"
#include "QModelQuery.h"
#include "QRenderWindowStyle.h"
#include "QSelection.h"
#include "SelectManager.h"
#include "Selection.h"
#include "ViewportOrientationRepresentation.h"
#include "renderStrategy/AttributeCommon.h"

#include <QQuickWindow>
#include <spdlog/spdlog.h>
#include <vtkCallbackCommand.h>
#include <vtkCamera.h>
#include <vtkDisplaySizedImplicitPlaneRepresentation.h>
#include <vtkDisplaySizedImplicitPlaneWidget.h>
#include <vtkDoubleArray.h>
#include <vtkMapper.h>
#include <vtkMath.h>
#include <vtkObjectFactory.h>
#include <vtkPlane.h>
#include <vtkPolyData.h>
#include <vtkUnstructuredGrid.h>
#include <vtkProperty2D.h>
#include <vtkTextProperty.h>

#include <algorithm>
#include <any>
#include <array>
#include <cmath>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
/** @brief 在 Qt 边界读取可选双端点区间，拒绝会被 QVariant 静默转换的非数值输入。 */
std::optional<std::array<double, 2>> readScalarRange(const QVariant& value)
{
    if (!value.isValid())
        return std::nullopt;
    if (value.typeId() != QMetaType::QVariantList)
        throw std::invalid_argument("标量范围必须为数值列表");
    const auto limits = value.toList();
    if (limits.isEmpty())
        return std::nullopt;
    if (limits.size() != 2)
        throw std::invalid_argument("标量范围必须为空或包含两个端点");
    std::array<double, 2> range;
    // QML 数值为 double；同时接受原生调用常用数值类型，不接受字符串、布尔值或空端点。
    for (qsizetype i = 0; i < 2; ++i) {
        switch (limits[i].typeId()) {
        case QMetaType::Int:
        case QMetaType::UInt:
        case QMetaType::LongLong:
        case QMetaType::ULongLong:
        case QMetaType::Float:
        case QMetaType::Double:
            range[i] = limits[i].toDouble();
            break;
        default:
            throw std::invalid_argument("标量范围端点必须为数值");
        }
    }
    return range;
}

constexpr double kOrientationSize = 120.0;
constexpr double kOrientationPadding = 12.0;
constexpr double kScaleBarFontPixels = 12.0;

//! @brief 同步视口渐变、比例尺和标量色柱配色。
void applyViewportPalette(QRenderWindow::Data* data, bool dark)
{
    if (dark) {
        data->renderer_->SetBackground(66.0 / 255.0, 99.0 / 255.0, 95.0 / 255.0);
        data->renderer_->SetBackground2(102.0 / 255.0, 132.0 / 255.0, 126.0 / 255.0);
    } else {
        // 图标亮青 #3CBFC6 与白色混合：下端保留 32%，上端保留 8%。
        data->renderer_->SetBackground(193.0 / 255.0, 235.0 / 255.0, 237.0 / 255.0);
        data->renderer_->SetBackground2(239.0 / 255.0, 250.0 / 255.0, 250.0 / 255.0);
    }
    const double red = dark ? 1.0 : 54.0 / 255.0;
    const double green = dark ? 1.0 : 84.0 / 255.0;
    const double blue = dark ? 1.0 : 96.0 / 255.0;
    data->scale_bar_axis_->GetProperty()->SetColor(red, green, blue);
    data->scale_bar_axis_->GetLabelTextProperty()->SetColor(red, green, blue);
    const double scalar_text = dark ? 1.0 : 0.0;
    data->mesh_actor_manager_->setScalarBarTextColor(scalar_text, scalar_text, scalar_text);
}

//! @brief 仅在渲染线程应用逻辑像素到 VTK 像素的换算，初建和跨屏更新共用此路径。
void applyOverlayScale(vtkRenderWindow* window, QRenderWindow::Data* data, qreal ratio)
{
    auto* orientation = static_cast<ViewportOrientationRepresentation*>(data->orientationWidget->GetRepresentation());
    const int size = std::max(1, static_cast<int>(std::lround(kOrientationSize * ratio)));
    const int padding = static_cast<int>(std::lround(kOrientationPadding * ratio));
    orientation->SetSize(size, size);
    orientation->SetPadding(padding, padding);
    // VTK 字号以点为单位，文本映射器还会乘 window DPI / 72；抵消它以免重复缩放。
    const double dpi = std::max(1, window->GetDPI());
    data->scale_bar_axis_->GetLabelTextProperty()->SetFontSize(
        std::max(1, static_cast<int>(std::lround(kScaleBarFontPixels * ratio * 72.0 / dpi))));
    data->scale_bar_axis_->SetTickLength(static_cast<int>(std::lround(5.0 * ratio)));
    data->scale_bar_axis_->SetMinorTickLength(static_cast<int>(std::lround(3.0 * ratio)));
    data->scale_bar_axis_->SetTickOffset(static_cast<int>(std::lround(2.0 * ratio)));
}

//! @brief 相机/视口输入未变则整段跳过；变化时按 1-2-5 整数档反算精确段长并居中重设端点，
//!        使标尺段长与刻度值随相机缩放联动更新
class ScaleBarRangeUpdater : public vtkCommand {
public:
    static ScaleBarRangeUpdater* New() { return new ScaleBarRangeUpdater; }

    vtkAxisActor2D* axis_ { };
    vtkRenderer* renderer_ { };

    void Execute(vtkObject*, unsigned long, void*) override
    {
        vtkCamera* cam = renderer_ ? renderer_->GetActiveCamera() : nullptr;
        if (!axis_ || !cam)
            return;
        const int* size = renderer_->GetSize();
        if (!size || size[0] <= 0 || size[1] <= 0)
            return;

        // 相机/视口输入未变则整段跳过（含 std::tan 与 niceNumber 的超越函数），
        // 空闲时几乎零开销；仅在缩放/调窗口时重算
        const bool parallel = cam->GetParallelProjection() != 0;
        const double parallel_scale = cam->GetParallelScale();
        const double distance = cam->GetDistance();
        const double view_angle = cam->GetViewAngle();
        if (parallel == last_parallel_
            && parallel_scale == last_parallel_scale_
            && distance == last_distance_
            && view_angle == last_view_angle_
            && size[0] == last_size_x_
            && size[1] == last_size_y_)
            return;
        last_parallel_ = parallel;
        last_parallel_scale_ = parallel_scale;
        last_distance_ = distance;
        last_view_angle_ = view_angle;
        last_size_x_ = size[0];
        last_size_y_ = size[1];

        // 解析式求世界/像素比，避免每帧三次投影/反投影矩阵运算：
        // 平行投影窗口世界高度 = 2*parallelScale；透视投影焦平面世界高度 = 2*距离*tan(fov/2)
        double world_per_pixel;
        if (parallel) {
            world_per_pixel = 2.0 * parallel_scale / size[1];
        } else {
            world_per_pixel = 2.0 * distance
                * std::tan(vtkMath::RadiansFromDegrees(view_angle) / 2.0) / size[1];
        }

        // 以视口宽度 22% 为参考段长，换算为参考世界长度后取 1-2-5 整数档
        constexpr double kTargetFrac = 0.22;
        const double ref_world = kTargetFrac * size[0] * world_per_pixel;
        const double nice = niceNumber(ref_world);

        // 按 nice 整数值反算精确像素段长（除数合并为一次乘法，省一次浮点除法），
        // 使标尺始终精确代表 nice 个世界单位；缩放时段长连续伸缩。段长变化才重设端点，
        // 避免无缩放时逐帧重建轴几何
        const double needed_frac = nice / (world_per_pixel * size[0]);
        const double half = needed_frac * 0.5;
        if (needed_frac != last_frac_) {
            last_frac_ = needed_frac;
            axis_->GetPositionCoordinate()->SetValue(0.5 - half, 0.05);
            axis_->GetPosition2Coordinate()->SetValue(0.5 + half, 0.05);
        }

        // 刻度值跨档才 SetRange：vtkAxisActor2D 每次 SetRange 都会重建刻度文本，
        // 同一档位内段长虽变但 nice 值不变，跳过以避免冗余文本重建
        if (nice == last_range_)
            return;
        last_range_ = nice;
        axis_->SetRange(0.0, nice);
    }

private:
    //! @brief 就近量化到 1-2-5 序列（如 0.037→0.05、12.6→10），刻度跨档才变化
    static double niceNumber(double value)
    {
        if (value <= 0.0)
            return 0.0;
        const double exp10 = std::floor(std::log10(value));
        const double base = std::pow(10.0, exp10);
        const double frac = value / base; // 归一化到 [1,10)
        // 1-2-5-10 的几何中值分界，就近取档
        const double nice_frac = frac < 1.5 ? 1.0 : (frac < 3.5 ? 2.0 : (frac < 7.5 ? 5.0 : 10.0));
        return nice_frac * base;
    }

    // 相机/视口输入缓存（早退判定，空闲时跳过 std::tan 与 niceNumber 的超越函数运算）
    bool last_parallel_ = false;
    double last_parallel_scale_ = 0.0;
    double last_distance_ = 0.0;
    double last_view_angle_ = 0.0;
    int last_size_x_ = 0;
    int last_size_y_ = 0;
    // 输出缓存（段长/刻度未变则跳过轴几何与文本重建）
    double last_frac_ = -1.0; //> 上次写入的段长（归一化视口宽度，初始必触发一次）
    double last_range_ = -1.0; //> 上次写入的刻度值（初始必触发一次）
};

//! @brief IMeshIdQuery 到 QModelQuery 的桥接适配器，使 vtkPart 无需感知 Qt/QML 类型
class QModelIdQueryAdapter : public IMeshIdQuery {
public:
    explicit QModelIdQueryAdapter(QModelQuery* query) noexcept
        : query_(query)
    {
    }

    std::optional<Index> findEdgeByEndpoints(Index component_id, Index p0, Index p1) const override
    {
        if (!query_)
            return std::nullopt;
        return query_->findEdgeByEndpoints(component_id, p0, p1);
    }

    Index pointGlobalId(Index component_id, Index local_point_id) const override
    {
        if (!query_)
            return -1;
        return query_->pointGlobalId(component_id, local_point_id);
    }

private:
    QModelQuery* query_ { };
};

}

QRenderWindow::QRenderWindow() = default;

QRenderWindow::~QRenderWindow() = default;

void QRenderWindow::itemChange(ItemChange change, const ItemChangeData& value)
{
    QQuickVTKItem::itemChange(change, value);
    if (change == ItemDevicePixelRatioHasChanged)
        updateOverlayScale(value.realValue);
    else if (change == ItemSceneChange)
        updateOverlayScale(value.window ? value.window->devicePixelRatio() : 1.0);
}

void QRenderWindow::updateOverlayScale(qreal ratio)
{
    if (!std::isfinite(ratio) || ratio <= 0.0)
        return;
    if (ratio == overlay_device_pixel_ratio_)
        return;
    overlay_device_pixel_ratio_ = ratio;
    dispatch_async([ratio](vtkRenderWindow* window, vtkUserData user_data) {
        applyOverlayScale(window, Data::SafeDownCast(user_data), ratio);
    });
}

QQuickVTKItem::vtkUserData QRenderWindow::initializeVTK(vtkRenderWindow* renderWindow)
{
    vtkNew<Data> vtk;

    // 渲染窗口统一使用平行投影：高放大倍数下避免透视投影的视锥非线性误差，
    // 测量与比例尺按世界坐标计算天然准确。SetParallelProjection 需在 AddRenderer
    // 之前设置，确保首帧渲染即生效。
    vtk->renderer_->GetActiveCamera()->SetParallelProjection(true);

    // VTK 的 CoincidentTopology 是进程级全局状态，在渲染窗口初始化阶段统一设置。
    vtkMapper::SetResolveCoincidentTopologyToPolygonOffset();
    vtkMapper::SetResolveCoincidentTopologyPolygonOffsetParameters(0.0, 0.0);

    vtk->renderer_->SetGradientBackground(true);

    vtk->style_->SetDefaultRenderer(vtk->renderer_);
    renderWindow->GetInteractor()->SetInteractorStyle(vtk->style_);

    renderWindow->AddRenderer(vtk->renderer_);

    // 叠加渲染层：测量文字标注置顶显示（SetLayer(1) 自动 PreserveColorBuffer，
    // 每帧只清深度、保留颜色，文字不被模型遮挡）
    renderWindow->SetNumberOfLayers(2);
    vtk->overlay_renderer_->SetLayer(1);
    vtk->overlay_renderer_->InteractiveOff();
    vtk->overlay_renderer_->SetActiveCamera(vtk->renderer_->GetActiveCamera()); // 共享相机，免逐帧同步
    renderWindow->AddRenderer(vtk->overlay_renderer_);

    // 比例尺（叠加层底部中央的一段标尺轴）：端点坐标系为归一化视口，初始段长占视口 22%；
    // ScaleBarRangeUpdater 每帧按 1-2-5 整数档反算精确段长并居中重设端点，使标尺始终精确
    // 代表显示的整数世界长度，刻度值与段长随缩放联动更新
    vtk->scale_bar_axis_->GetPositionCoordinate()->SetCoordinateSystemToNormalizedViewport();
    vtk->scale_bar_axis_->GetPositionCoordinate()->SetValue(0.39, 0.05);
    vtk->scale_bar_axis_->GetPosition2Coordinate()->SetCoordinateSystemToNormalizedViewport();
    vtk->scale_bar_axis_->GetPosition2Coordinate()->SetValue(0.61, 0.05);
    // 固定逻辑字号，不再让 VTK 根据视口尺寸重算文字大小。
    vtk->scale_bar_axis_->UseFontSizeFromPropertyOn();
    vtk->scale_bar_axis_->SetNumberOfLabels(3);
    vtk->scale_bar_axis_->SetLabelFormat("%.6g");
    vtk->scale_bar_axis_->SetTitleVisibility(false);
    vtk->scale_bar_axis_->PickableOff();
    vtk->scale_bar_axis_->SetVisibility(false);
    vtk->overlay_renderer_->AddActor(vtk->scale_bar_axis_);

    vtkNew<ScaleBarRangeUpdater> scale_bar_updater;
    scale_bar_updater->axis_ = vtk->scale_bar_axis_.GetPointer();
    scale_bar_updater->renderer_ = vtk->overlay_renderer_.GetPointer();
    vtk->overlay_renderer_->AddObserver(vtkCommand::StartEvent, scale_bar_updater);

    this->data_ = vtk.GetPointer();
    vtk->mesh_actor_manager_ = std::make_unique<MeshActorManager>();
    vtk->mesh_actor_manager_->bindRender(vtk->renderer_);
    applyViewportPalette(vtk.GetPointer(), dark_background_);
    vtk->geometry_actor_manager_ = std::make_unique<GeometryActorManager>();
    vtk->geometry_actor_manager_->bindRender(vtk->renderer_);
    vtk->geometry_actor_manager_->setSurfacePrecision(surface_precision_);

    select_manager_ = std::make_unique<SelectManager>(*vtk->renderer_,
        vtk->mesh_actor_manager_->op(), vtk->geometry_actor_manager_->op());
    if (mesh_id_query_)
        select_manager_->setMeshIdQuery(mesh_id_query_.get());
    vtk->style_->SetSelectManager(this->select_manager_.get());
    if (penetrating_)
        select_manager_->setPenetrating(penetrating_);

    // 通用交互服务：网格/几何顶点吸附均经选择系统封装接口完成，不接触 picker
    interaction_service_ = std::make_unique<InteractionService>(*vtk->renderer_, *vtk->overlay_renderer_,
        *select_manager_);
    if (mesh_id_query_)
        interaction_service_->setMeshIdQuery(mesh_id_query_.get());
    vtk->style_->SetInteractionService(interaction_service_.get());
    // 交互状态由功能参数开关驱动（FeatureSystem::activeInteraction），渲染层随取随用
    interaction_service_->state_provider = [this]() -> systems::interaction::InteractionState* {
        auto* feature_system = feature_adaptor_ ? feature_adaptor_->featureSystem() : nullptr;
        return feature_system ? feature_system->activeInteraction() : nullptr;
    };
    // 注入渲染刷新回调（与 setFeatureAdaptor 互补，确保两者先后顺序均能生效）
    injectRenderRefreshCallback();

    vtkNew<ViewportOrientationRepresentation> orientation;
    vtk->orientationWidget->SetRepresentation(orientation);
    applyOverlayScale(renderWindow, vtk, overlay_device_pixel_ratio_);
    vtk->orientationWidget->AnimateOff();
    vtk->orientationWidget->SetParentRenderer(vtk->renderer_);
    vtk->orientationWidget->SetInteractor(renderWindow->GetInteractor()); // 设置坐标系控件大小（占屏幕比例）
    vtk->orientationWidget->On();

    vtkNew<vtkDisplaySizedImplicitPlaneRepresentation> rep;
    // 裁剪手柄随屏幕尺寸缩放，不参与模型取景，避免相机重置时反复扩大范围。
    rep->UseBoundsOff();
    // 连接回调函数到平面控件，更新裁剪平面
    struct PlaneCallback : public vtkCommand {
        static PlaneCallback* New() { return new PlaneCallback; }
        void Execute(vtkObject* caller, unsigned long, void*) override
        {
            auto plane_widget = reinterpret_cast<vtkDisplaySizedImplicitPlaneWidget*>(caller);
            vtkDisplaySizedImplicitPlaneRepresentation* rep = reinterpret_cast<vtkDisplaySizedImplicitPlaneRepresentation*>(
                plane_widget->GetRepresentation());
            MeshClipPlane parameters;
            parameters.enabled = true;
            rep->GetOrigin(parameters.origin.data());
            rep->GetNormal(parameters.normal.data());
            publish_(parameters);
        }
        std::function<void(const MeshClipPlane&)> publish_;
    };
    vtkNew<PlaneCallback> callback;
    vtk->clip_revision_ = clip_revision_;
    callback->publish_ = [this, scene = vtk.GetPointer()](const MeshClipPlane& plane) {
        publishClipPlane(plane, scene->clip_revision_);
    };
    vtk->plane_widget_->SetInteractor(renderWindow->GetInteractor());
    vtk->plane_widget_->SetRepresentation(rep);
    vtk->plane_widget_->AddObserver(vtkCommand::InteractionEvent, callback);
    if (mesh_clip_.enabled) {
        rep->SetOrigin(mesh_clip_.origin.data());
        rep->SetNormal(mesh_clip_.normal.data());
        vtk->plane_widget_->On();
    }

    // 先恢复窗口样式，再重放数据，避免新 Actor 将隐藏、线框或透明重置为默认表面。
    vtk->mesh_actor_manager_->setCurrentRenderStyle(mesh_style_);
    vtk->geometry_actor_manager_->setCurrentRenderStyle(geometry_style_);
    // initializeVTK 的 GUI 同步边界只重放已完成结果，不访问 GUI Filter。
    for (const auto& [component_id, snapshot] : mesh_snapshots_) {
        vtk->mesh_actor_manager_->loadMesh(component_id, snapshot, vtk->renderer_);
        // 每个组件安装后恢复着色，只有原色柱目标允许更新共享色柱。
        vtk->mesh_actor_manager_->applyScalarConfig(component_id, *snapshot, component_id == scalar_bar_component_id_);
    }
    if (model_query_) {
        for (const auto& [id, visible] : geometry_visibility_) {
            if (auto geometry = model_query_->getGeometryVtkDataByComponent(id)) {
                vtk->geometry_actor_manager_->loadGeometry(*geometry,
                    model_query_->getComponentName(id).toStdString());
                vtk->geometry_actor_manager_->setVisibility(id, visible);
            }
        }
    }
    render_selection_revision_ = selection_revision_;
    vtk->selection_observer_tag_ = vtk->style_->AddObserver(vtkCommand::SelectionChangedEvent, this, &QRenderWindow::publishSelection);
    publishSelection();
    return vtk;
}

void QRenderWindow::destroyingVTK(vtkRenderWindow* renderWindow, vtkUserData userData)
{
    auto* vtk = Data::SafeDownCast(userData);
    // 场景图重建会先释放旧 Data，再调用 initializeVTK；服务持有旧 renderer 的
    // 裸指针，必须在此渲染线程边界销毁，不能拖到下一次 unique_ptr 赋值或 GUI 析构。
    // 回调持有非 VTK 对象 this，必须在服务和场景图拆解前解除。
    vtk->style_->RemoveObserver(vtk->selection_observer_tag_);
    vtk->selection_observer_tag_ = 0;
    vtk->style_->SetInteractionService(nullptr);
    vtk->style_->SetSelectManager(nullptr);
    interaction_service_.reset();
    select_manager_.reset();
    data_ = nullptr;
    if (vtk->renderer_) {
        vtk->renderer_->RemoveAllViewProps();
    }
}

void QRenderWindow::resetCamera()
{
    dispatch_async([this](vtkRenderWindow* renderWindow, vtkUserData userData) {
        auto* vtk = Data::SafeDownCast(userData);
        if (vtk->renderer_) {
            vtk->renderer_->ResetCamera();
        }
        scheduleRender();
    });
}

bool QRenderWindow::event(QEvent* ev)
{
    switch (ev->type()) {
    case QEvent::MouseButtonPress: {
        auto e = static_cast<QMouseEvent*>(ev);
        _click.reset(e->clone());
        break;
    }
    case QEvent::MouseMove: {
        if (!_click)
            return QQuickVTKItem::event(ev);

        auto e = static_cast<QMouseEvent*>(ev);
        if ((_click->position() - e->position()).manhattanLength() > 5) {
            QQuickVTKItem::event(QScopedPointer<QMouseEvent>(_click.release()).get());
            return QQuickVTKItem::event(e);
        }
        break;
    }
    case QEvent::MouseButtonRelease: {
        if (!_click)
            return QQuickVTKItem::event(ev);

        auto e = static_cast<QMouseEvent*>(ev);
        if (e->button() == Qt::RightButton) {
            emit rightClicked();
            return QQuickVTKItem::event(ev);
        }
        if (e->button() == Qt::LeftButton)
            setClick();
        emit clicked();
        return QQuickVTKItem::event(ev);
        break;
    }
    default:
        break;
    }
    return QQuickVTKItem::event(ev);
}

void QRenderWindow::deleteModel(Index model_id)
{
    const auto ids = model_query_ ? model_query_->getComponentIds(model_id) : std::vector<Index> { };
    for (auto id : ids)
        deleteComponent(id);
}

void QRenderWindow::deleteComponent(Index component_id)
{
    if (scalar_bar_component_id_ == component_id)
        scalar_bar_component_id_ = -1;
    mesh_pipeline_data_.erase(component_id);
    mesh_snapshots_.erase(component_id);
    emit scalarRangeChanged(component_id);
    geometry_visibility_.erase(component_id);
    dispatch_async([component_id, revision = selection_revision_, this](vtkRenderWindow*, vtkUserData user_data) {
        auto* vtk = Data::SafeDownCast(user_data);
        render_selection_revision_ = revision;
        select_manager_->clearSelection();
        vtk->mesh_actor_manager_->deleteComponent(component_id);
        vtk->geometry_actor_manager_->deleteComponent(component_id);
        publishSelection();
    });
}

void QRenderWindow::setMeshClip(bool on)
{
    const auto revision = ++clip_revision_;
    if (!on) {
        auto plane = mesh_clip_;
        plane.enabled = false;
        applyClipPlane(plane);
    }
    dispatch_async([on, revision](vtkRenderWindow*, vtkUserData user_data) {
        auto* vtk = Data::SafeDownCast(user_data);
        vtk->clip_revision_ = revision;
        if (on) {
            double bounds[6] { };
            vtk->renderer_->ComputeVisiblePropBounds(bounds);
            double origin[3] { (bounds[0] + bounds[1]) / 2, (bounds[2] + bounds[3]) / 2,
                (bounds[4] + bounds[5]) / 2 };
            vtk->plane_widget_->GetDisplaySizedImplicitPlaneRepresentation()->SetOrigin(origin);
            vtk->plane_widget_->InvokeEvent(vtkCommand::InteractionEvent);
            vtk->plane_widget_->On();
        } else {
            vtk->plane_widget_->Off();
        }
    });
}

void QRenderWindow::publishClipPlane(const MeshClipPlane& plane, std::uint64_t revision)
{
    QMetaObject::invokeMethod(&selection_dispatcher_, [this, plane, revision] {
        if (revision == clip_revision_)
            applyClipPlane(plane); }, Qt::QueuedConnection);
}

void QRenderWindow::applyClipPlane(const MeshClipPlane& plane)
{
    mesh_clip_ = plane;
    std::vector<std::pair<Index, std::shared_ptr<const MeshDataSnapshot>>> snapshots;
    for (auto& [component_id, pipeline] : mesh_pipeline_data_) {
        pipeline->setClipPlane(plane);
        // 隐藏网格只记录最新平面并保留待更新标记，恢复显示时由现有快照入口补算。
        if (pipeline->generation() != 0 && pipeline->isVisibilityEnabled())
            snapshots.emplace_back(component_id, prepareMeshSnapshot(component_id));
    }
    dispatch_async([this, revision = selection_revision_, snapshots = std::move(snapshots)](vtkRenderWindow*, vtkUserData user_data) {
        auto* vtk = Data::SafeDownCast(user_data);
        // 裁剪会重排面下标，清理、安装和选择发布必须在同一次渲染回调内完成。
        render_selection_revision_ = revision;
        select_manager_->clearSelection();
        for (const auto& [component_id, snapshot] : snapshots)
            vtk->mesh_actor_manager_->loadMesh(component_id, snapshot, vtk->renderer_);
        publishSelection();
    });
}

std::shared_ptr<const MeshDataSnapshot> QRenderWindow::prepareMeshSnapshot(Index component_id)
{
    auto snapshot = mesh_pipeline_data_.at(component_id)->createSnapshot();
    if (snapshot->mesh_outputs_rebuilt)
        invalidateElementSelection();
    mesh_snapshots_[component_id] = snapshot;
    return snapshot;
}

void QRenderWindow::loadMeshData(Index component_id, const MeshDataVtk& data)
{
    // 查询结果是借用视图，在当前 GUI 调用内捕获自持数据再发布。
    auto& pipeline = mesh_pipeline_data_[component_id];
    if (!pipeline)
        pipeline = std::make_unique<MeshPipelineData>();
    pipeline->loadModelData(data);
    pipeline->setClipPlane(mesh_clip_);
    // 管线自行恢复仍适用的配置，只发布最终结果。
    publishMeshUpdate(component_id, pipeline->createSnapshot());
    publishComponentVisibility(component_id);
    emit scalarRangeChanged(component_id);
}

void QRenderWindow::hideSelectedFaces() { applyElementOperation(ElementKind::Face, ElementOperation::Hide); }
void QRenderWindow::showSelectedFaces() { applyElementOperation(ElementKind::Face, ElementOperation::Show); }
void QRenderWindow::isolateSelectedFaces() { applyElementOperation(ElementKind::Face, ElementOperation::Isolate); }

void QRenderWindow::hideSelectedSolids() { applyElementOperation(ElementKind::Solid, ElementOperation::Hide); }
void QRenderWindow::isolateSelectedSolids() { applyElementOperation(ElementKind::Solid, ElementOperation::Isolate); }

std::vector<Index> QRenderWindow::getSceneComponentIds() const
{
    std::vector<Index> ids;
    for (const auto& [id, pipeline] : mesh_pipeline_data_) {
        if (pipeline->generation() != 0)
            ids.push_back(id);
    }
    for (const auto& [id, visible] : geometry_visibility_)
        ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}

void QRenderWindow::applyElementOperation(ElementKind kind, ElementOperation operation)
{
    // 体元素尚未提供“显示选中体”，菜单也未开放；保持空操作，避免误清选择。
    if (kind == ElementKind::Solid && operation == ElementOperation::Show)
        return;

    const bool is_face = kind == ElementKind::Face;
    using ElementIds = std::unordered_map<Index, std::vector<vtkIdType>>;
    const auto collect = [this, operation](const SelectedElements& selections, bool faces) {
        ElementIds valid;
        for (const auto& [id, selection] : selections) {
            if (!matchesElementSelection(id, selection))
                continue;
            const auto& snapshot = *mesh_snapshots_.at(id);
            if (!snapshot.visible && operation != ElementOperation::Show)
                continue;
            const auto count = faces ? snapshot.original_faces->GetNumberOfCells()
                                     : snapshot.original_solids->GetNumberOfCells();
            for (auto element_id : selection.ids) {
                if (element_id >= 0 && element_id < count)
                    valid[id].push_back(element_id);
            }
        }
        return valid;
    };
    // 隔离前收齐有效目标。随后发布快照会立即清理旧选择，因此先复制这批 ID。
    const bool isolate = operation == ElementOperation::Isolate;
    const auto faces = isolate || is_face ? collect(selected_faces_, true) : ElementIds {};
    const auto solids = isolate || !is_face ? collect(selected_solids_, false) : ElementIds {};
    if (faces.empty() && solids.empty())
        return;
    invalidateElementSelection();

    std::vector<std::pair<Index, std::shared_ptr<const MeshDataSnapshot>>> snapshots;
    GeometryVisibility geometry_updates;
    std::vector<Index> notifications;
    if (isolate) {
        const std::vector<vtkIdType> empty_ids;
        for (const auto id : getSceneComponentIds()) {
            const auto face = faces.find(id);
            const auto solid = solids.find(id);
            const bool keep = face != faces.end() || solid != solids.end();
            // 已关闭的网格保持原快照，待处理的裁剪留到重新显示时计算。
            if (auto pipeline = mesh_pipeline_data_.find(id);
                pipeline != mesh_pipeline_data_.end() && pipeline->second->generation() != 0
                && pipeline->second->isVisibilityEnabled()) {
                if (keep) {
                    pipeline->second->isolateElements(face != faces.end() ? face->second : empty_ids,
                        solid != solids.end() ? solid->second : empty_ids);
                } else {
                    pipeline->second->setVisibility(false);
                }
                snapshots.emplace_back(id, prepareMeshSnapshot(id));
            }
            if (auto geometry = geometry_visibility_.find(id); geometry != geometry_visibility_.end()) {
                geometry->second = false;
                geometry_updates.emplace(id, false);
            }
            notifications.push_back(id);
        }
    } else {
        const auto& selected = is_face ? faces : solids;
        for (const auto& [id, ids] : selected) {
            auto& pipeline = *mesh_pipeline_data_.at(id);
            if (operation == ElementOperation::Show) {
                pipeline.showFaces(ids);
                notifications.push_back(id);
            } else if (is_face) {
                pipeline.hideFaces(ids);
            } else {
                pipeline.hideSolids(ids);
            }
            snapshots.emplace_back(id, prepareMeshSnapshot(id));
        }
    }

    // 场景最终状态在同一渲染回调内安装，旧拾取下标和高亮一并清理。
    dispatch_async([this, revision = selection_revision_, snapshots = std::move(snapshots),
                       geometry_updates = std::move(geometry_updates)](vtkRenderWindow*, vtkUserData user_data) {
        auto* vtk = Data::SafeDownCast(user_data);
        render_selection_revision_ = revision;
        select_manager_->clearSelection();
        for (const auto& [id, snapshot] : snapshots)
            vtk->mesh_actor_manager_->loadMesh(id, snapshot, vtk->renderer_);
        for (const auto& [id, visible] : geometry_updates)
            vtk->geometry_actor_manager_->setVisibility(id, visible);
        publishSelection();
    });
    for (auto id : notifications)
        publishComponentVisibility(id);
}

void QRenderWindow::onModelChanged(Index model_id)
{
    if (!model_query_)
        return;
    for (auto component_id : model_query_->getComponentIds(model_id))
        onComponentChanged(component_id);
}

void QRenderWindow::onComponentChanged(Index component_id)
{
    if (!model_query_)
        return;
    if (model_query_->getGeometryVtkDataByComponent(component_id))
        geometry_visibility_.try_emplace(component_id, true);
    else
        geometry_visibility_.erase(component_id);
    const auto mesh_data = model_query_->getMeshDataByComponent(component_id);
    if (mesh_data)
        loadMeshData(component_id, *mesh_data);
    else {
        mesh_pipeline_data_.erase(component_id);
        mesh_snapshots_.erase(component_id);
    }
    const bool geometry_visible = geometry_visibility_.contains(component_id) && geometry_visibility_.at(component_id);
    dispatch_async([component_id, geometry_visible, has_mesh = mesh_data.has_value(), revision = selection_revision_, this](vtkRenderWindow*, vtkUserData user_data) {
        auto* vtk = Data::SafeDownCast(user_data);
        if (!model_query_)
            return;
        if (!has_mesh) {
            render_selection_revision_ = revision;
            select_manager_->clearSelection();
        }
        // 几何转换仍沿用现有渲染侧路径，显隐结果由 GUI 决定。
        if (auto geometry_data = model_query_->getGeometryVtkDataByComponent(component_id)) {
            vtk->geometry_actor_manager_->loadGeometry(*geometry_data,
                model_query_->getComponentName(component_id).toStdString());
            vtk->geometry_actor_manager_->setVisibility(component_id, geometry_visible);
        } else {
            vtk->geometry_actor_manager_->deleteComponent(component_id);
        }
        if (!has_mesh) {
            vtk->mesh_actor_manager_->deleteComponent(component_id);
            publishSelection();
        }
    });
    publishComponentVisibility(component_id);
}

void QRenderWindow::setVisibility(Index model_id, bool visibility)
{
    if (!model_query_)
        return;
    for (auto component_id : model_query_->getComponentIds(model_id))
        setComponentVisibility(component_id, visibility);
}

void QRenderWindow::setComponentVisibility(Index component_id, bool visibility)
{
    // 组件级操作一次提交网格和几何最终状态，避免先回传中间态再回传最终态。
    applyMeshVisibility(component_id, visibility);
    applyGeometryVisibility(component_id, visibility);
    publishComponentVisibility(component_id);
}

void QRenderWindow::setMeshVisibility(Index component_id, bool visibility)
{
    applyMeshVisibility(component_id, visibility);
    publishComponentVisibility(component_id);
}

void QRenderWindow::applyMeshVisibility(Index component_id, bool visibility)
{
    auto& pipeline = mesh_pipeline_data_[component_id];
    if (!pipeline)
        pipeline = std::make_unique<MeshPipelineData>();
    if (!visibility && !pipeline->isVisibilityEnabled())
        return;
    pipeline->setVisibility(visibility);
    // 显示网格时恢复人工隐藏/隔离；仅关闭整体开关时不动面、体隐藏集合。
    if (visibility) {
        pipeline->restoreElements();
    }

    // 未加载时只保存 GUI 意图，由首次有效快照携带，避免旧的无版本命令覆盖新状态。
    if (pipeline->generation() != 0) {
        const auto snapshot = prepareMeshSnapshot(component_id);
        const bool output_changed = snapshot->mesh_outputs_rebuilt;
        dispatch_async([component_id, visibility, snapshot, output_changed,
                           revision = selection_revision_, this](vtkRenderWindow*, vtkUserData user_data) {
            auto* vtk = Data::SafeDownCast(user_data);
            if (output_changed) {
                render_selection_revision_ = revision;
                select_manager_->clearSelection();
            }
            // 普通关闭只移除目标网格的元素选择，让回传仍包含其他网格的选中项。
            const bool elements_cleared = !visibility && !output_changed
                && select_manager_->clearMeshElementSelection(component_id);
            vtk->mesh_actor_manager_->loadMesh(component_id, snapshot, vtk->renderer_);
            if (!elements_cleared)
                select_manager_->setMeshHighlightVisible(component_id, visibility);
            select_manager_->refreshComponentHighlight();
            if (output_changed || elements_cleared)
                publishSelection();
        });
    }
}

void QRenderWindow::setGeometryVisibility(Index component_id, bool visibility)
{
    applyGeometryVisibility(component_id, visibility);
    publishComponentVisibility(component_id);
}

void QRenderWindow::applyGeometryVisibility(Index component_id, bool visibility)
{
    if (geometry_visibility_.contains(component_id)
        || (model_query_ && model_query_->getGeometryVtkDataByComponent(component_id)))
        geometry_visibility_[component_id] = visibility;
    dispatch_async([component_id, visibility, this](vtkRenderWindow*, vtkUserData user_data) {
        auto* vtk = Data::SafeDownCast(user_data);
        vtk->geometry_actor_manager_->setVisibility(component_id, visibility);
        select_manager_->setGeometryHighlightVisible(component_id, visibility);
        select_manager_->refreshComponentHighlight();
    });
}

QSelection* QRenderWindow::selectedIDs()
{
    if (!selection_snapshot_)
        return nullptr;
    // QML 包装对象单独持有副本，其生命周期和可变数据不与跨线程快照共享。
    auto* selection = new QSelection(std::make_unique<Selection>(*selection_snapshot_));
    QJSEngine::setObjectOwnership(selection, QJSEngine::JavaScriptOwnership);
    return selection;
}

void QRenderWindow::setSelectionRevision(int revision)
{
    if (selection_revision_ == revision)
        return;
    selection_revision_ = revision;
    emit selectionRevisionChanged();
    clearSelection();
}

void QRenderWindow::publishSelection()
{
    auto selection = select_manager_->getSelection();
    if (selection && selection->component_id < 0)
        selection->component_id = cur_component_id_;
    // 使用渲染端已安装的网格代次，供 GUI 拒绝重载前的迟到选择。
    const auto with_generation = [this](auto ids_by_component) {
        SelectedElements result;
        for (auto& [id, ids] : ids_by_component) {
            if (auto actor = data_->mesh_actor_manager_->getComponentActor(id))
                result.emplace(id, ElementSelection { std::move(ids), actor->dataGeneration() });
        }
        return result;
    };
    queueSelection(std::move(selection), with_generation(select_manager_->selectedFaceIdsByComponent()),
        with_generation(select_manager_->selectedSolidsByComponent()), render_selection_revision_);
}

bool QRenderWindow::matchesElementSelection(Index component_id, const ElementSelection& selection) const
{
    const auto found = mesh_snapshots_.find(component_id);
    return found != mesh_snapshots_.end() && found->second->generation == selection.generation;
}

void QRenderWindow::invalidateElementSelection()
{
    selected_faces_.clear();
    selected_solids_.clear();
}

void QRenderWindow::queueSelection(std::shared_ptr<const Selection> snapshot,
    SelectedElements faces, SelectedElements solids, int revision)
{
    QMetaObject::invokeMethod(&selection_dispatcher_, [this, snapshot,
            faces = std::move(faces), solids = std::move(solids), revision]() mutable {
            if (revision != selection_revision_)
                return;
            // 任一组件网格已换代或关闭即丢弃整批，让 QML 与内部命令看到同一份选择。
            const auto matches = [this](const SelectedElements& selected) {
                return std::ranges::all_of(selected, [this](const auto& entry) {
                    return matchesElementSelection(entry.first, entry.second)
                        && mesh_snapshots_.at(entry.first)->visible;
                });
            };
            if (!matches(faces) || !matches(solids))
                return;
            selection_snapshot_ = std::move(snapshot);
            selected_faces_ = std::move(faces);
            selected_solids_ = std::move(solids);
            emit selectedChanged(); }, Qt::QueuedConnection);
}

void QRenderWindow::publishComponentVisibility(Index component_id)
{
    const auto pipeline = mesh_pipeline_data_.find(component_id);
    const bool mesh_visible = pipeline != mesh_pipeline_data_.end() && pipeline->second->generation() != 0
        && pipeline->second->isVisibilityEnabled();
    const auto geometry = geometry_visibility_.find(component_id);
    emit componentVisibilityChanged(component_id, mesh_visible,
        geometry != geometry_visibility_.end() && geometry->second);
}

void QRenderWindow::setModelQuery(QModelQuery* query)
{
    assert(query != nullptr);
    model_query_ = query;
    mesh_id_query_ = std::make_unique<QModelIdQueryAdapter>(query);
    if (select_manager_)
        select_manager_->setMeshIdQuery(mesh_id_query_.get());
    if (interaction_service_)
        interaction_service_->setMeshIdQuery(mesh_id_query_.get());
}

void QRenderWindow::setSelectComponent(Index component_id)
{
    dispatch_async([component_id, this](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        if (!vtk)
            return;

        this->cur_component_id_ = component_id;
    });
}

void QRenderWindow::setSelectMode(QString select_mode)
{
    const auto revision = selection_revision_;
    dispatch_async([select_mode, revision, this](vtkRenderWindow*, vtkUserData) {
        render_selection_revision_ = revision;
        select_manager_->setSelectMode(select_mode.toStdString());
        publishSelection();
    });
}

void QRenderWindow::setPenetrating(bool enabled)
{
    penetrating_ = enabled;
    dispatch_async([enabled, this](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        if (select_manager_)
            select_manager_->setPenetrating(enabled);
    });
}

void QRenderWindow::setFaceSelectionByAngle(bool enabled, double angle_deg)
{
    dispatch_async([enabled, angle_deg, this](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        select_manager_->setFaceSelectionByAngle(enabled, angle_deg);
    });
}

void QRenderWindow::clearSelection()
{
    const auto revision = selection_revision_;
    dispatch_async([this, revision](vtkRenderWindow*, vtkUserData) {
        render_selection_revision_ = revision;
        select_manager_->clearSelection();
        publishSelection();
    });
}

void QRenderWindow::setFeatureAdaptor(QObject* adaptor)
{
    feature_adaptor_ = qobject_cast<systems::feature::QFeatureSystemAdaptor*>(adaptor);
    // 注入渲染刷新回调：功能经 requestRefresh() 触发 VTK 重绘
    injectRenderRefreshCallback();
}

void QRenderWindow::setScaleBarVisible(bool on)
{
    dispatch_async([on](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        vtk->scale_bar_axis_->SetVisibility(on);
    });
}

void QRenderWindow::setClick()
{
    dispatch_async([this](vtkRenderWindow* renderWindow, vtkUserData userData) {
        Data* vtk = Data::SafeDownCast(userData);
        vtk->style_->SetClick();
    });
}

bool QRenderWindow::setAttriMode(
    Index component_id,
    QString attr_name,
    int mode,
    QVariantMap args)
{
    if (component_id < 0)
        return false;
    // 模式和目标网格均有效后，才允许解除旧筛选或修改共享色柱归属。
    if (mode < static_cast<int>(Mode::RGB) || mode > static_cast<int>(Mode::VECTOR)) {
        spdlog::warn("无效的属性渲染模式: {}", mode);
        return false;
    }
    const auto pipeline = mesh_pipeline_data_.find(component_id);
    if (pipeline == mesh_pipeline_data_.end()) {
        spdlog::warn("属性渲染组件不存在");
        return false;
    }
    if (mode == static_cast<int>(Mode::SCALAR)) {
        try {
            // 只在边界解析一次；数据侧先校验完整配置，再替换当前结果。
            pipeline->second->setScalarConfig(ScalarDisplayConfig { attr_name.toStdString(),
                readScalarRange(args.value("scalar_range")), readScalarRange(args.value("display_range")) });
        } catch (const std::invalid_argument& error) {
            spdlog::warn("{}", error.what());
            return false;
        }
        publishMeshUpdate(component_id, pipeline->second->createSnapshot(), true);
        return true;
    }
    if (const auto snapshot = mesh_snapshots_.find(component_id);
        snapshot != mesh_snapshots_.end() && snapshot->second->scalar_config)
        deactivateScalarRange(component_id);
    scalar_bar_component_id_ = -1;
    dispatch_async([this, component_id, attr_name, mode, args](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        Mode mode_enum = static_cast<Mode>(mode);

        // QVariantMap 转 std::map<std::string, std::any>
        std::map<std::string, std::any> std_args;
        for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
            if (it.value().type() == QVariant::Double) {
                std_args[it.key().toStdString()] = it.value().toDouble();
            } else if (it.value().type() == QVariant::Int) {
                std_args[it.key().toStdString()] = it.value().toInt();
            } else if (it.value().type() == QVariant::String) {
                std_args[it.key().toStdString()] = it.value().toString().toStdString();
            } else if (it.value().type() == QVariant::List) {
                QVariantList list = it.value().toList();
                std::vector<double> vec;
                for (const auto& v : list) {
                    if (v.canConvert<double>())
                        vec.push_back(v.toDouble());
                }
                std_args[it.key().toStdString()] = vec;
            } else {
                spdlog::error("Unsupported QVariant type,type:{}", QString(QMetaType::typeName(it.value().type())).toStdString());
            }
        }
        spdlog::info("modeEnum: {}", static_cast<int>(mode_enum));
        if (vtk->mesh_actor_manager_ && vtk->mesh_actor_manager_->getCount(component_id)) {
            vtk->mesh_actor_manager_->setAttriMode(
                component_id,
                attr_name.toStdString(),
                mode_enum,
                std_args);
        }
        spdlog::info("-----setAttriMode:" + attr_name.toStdString());
    });
    return true;
}

void QRenderWindow::cancelComponentAttri(Index component_id)
{
    if (component_id < 0)
        return;
    if (const auto snapshot = mesh_snapshots_.find(component_id);
        snapshot != mesh_snapshots_.end() && snapshot->second->scalar_config) {
        // 即使没有筛选，也要清空完成快照中的标量描述，防止场景重建恢复旧着色。
        deactivateScalarRange(component_id);
        return;
    }
    // RGB、UV、向量取消只关闭着色，不经过标量管线或建立新快照。
    dispatch_async([component_id](vtkRenderWindow*, vtkUserData user_data) {
        Data::SafeDownCast(user_data)->mesh_actor_manager_->cancelAttri(component_id);
    });
}

QVariantList QRenderWindow::scalarRangeInfo(Index component_id, const QString& attribute)
{
    const auto pipeline = mesh_pipeline_data_.find(component_id);
    if (pipeline == mesh_pipeline_data_.end())
        return { };
    const auto original = pipeline->second->scalarRange(attribute.toStdString());
    if (!original)
        return { };
    return { (*original)[0], (*original)[1] };
}

void QRenderWindow::publishMeshUpdate(Index component_id, std::shared_ptr<const MeshDataSnapshot> snapshot, bool activate_scalar_bar)
{
    const bool mesh_outputs_rebuilt = snapshot->mesh_outputs_rebuilt;
    const auto previous = mesh_snapshots_.find(component_id);
    // 只有原有标量配置被解除时才取消着色，普通加载保留非标量策略。
    const bool scalar_deactivated = previous != mesh_snapshots_.end()
        && previous->second->scalar_config && !snapshot->scalar_config;
    mesh_snapshots_[component_id] = snapshot;
    if (mesh_outputs_rebuilt)
        invalidateElementSelection();
    if (!snapshot->scalar_config && scalar_bar_component_id_ == component_id)
        scalar_bar_component_id_ = -1;
    const bool show_scalar_bar = snapshot->scalar_config && (activate_scalar_bar || scalar_bar_component_id_ == component_id);
    if (snapshot->scalar_config && activate_scalar_bar)
        scalar_bar_component_id_ = component_id;
    // 网格安装、着色和选择发布保持在同一次渲染回调，保留选择版本校验。
    dispatch_async([this, component_id, snapshot = std::move(snapshot),
                       mesh_outputs_rebuilt, scalar_deactivated, show_scalar_bar, revision = selection_revision_](vtkRenderWindow*, vtkUserData user_data) {
        auto* vtk = Data::SafeDownCast(user_data);
        if (mesh_outputs_rebuilt) {
            render_selection_revision_ = revision;
            select_manager_->clearSelection();
            vtk->mesh_actor_manager_->loadMesh(component_id, snapshot, vtk->renderer_);
        }
        if (snapshot->scalar_config) {
            vtk->mesh_actor_manager_->applyScalarConfig(component_id, *snapshot, show_scalar_bar);
        } else if (scalar_deactivated) {
            vtk->mesh_actor_manager_->cancelAttri(component_id);
        }
        if (mesh_outputs_rebuilt)
            publishSelection();
    });
}

void QRenderWindow::deactivateScalarRange(Index component_id)
{
    if (const auto pipeline = mesh_pipeline_data_.find(component_id); pipeline != mesh_pipeline_data_.end()) {
        pipeline->second->setScalarConfig(std::nullopt);
        publishMeshUpdate(component_id, pipeline->second->createSnapshot());
    }
}

void QRenderWindow::setGeometryStyle(int style)
{
    geometry_style_ = static_cast<GeometryRenderStyle>(style);
    dispatch_async([style, this](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        if (vtk->geometry_actor_manager_) {
            vtk->geometry_actor_manager_->setCurrentRenderStyle(static_cast<GeometryRenderStyle>(style));
        }
        if (select_manager_) {
            select_manager_->setGeometryHighlightVisible(style != 7);
            select_manager_->refreshComponentHighlight();
        }
    });
    emit geometryStyleChanged();
}

int QRenderWindow::getGeometryStyle()
{
    return static_cast<int>(geometry_style_);
}

void QRenderWindow::setSurfacePrecision(int precision)
{
    if (!surface_precision::isValid(precision) || surface_precision_ == precision)
        return;
    surface_precision_ = precision;
    clearSelection();
    dispatch_async([precision](vtkRenderWindow*, vtkUserData user_data) {
        auto* vtk = Data::SafeDownCast(user_data);
        try {
            vtk->geometry_actor_manager_->setSurfacePrecision(precision);
        } catch (const std::exception& error) {
            spdlog::error("曲面显示精细度切换失败：{}", error.what());
        }
    });
    emit surfacePrecisionChanged();
}

int QRenderWindow::getSurfacePrecision() const
{
    return surface_precision_;
}

void QRenderWindow::setMeshStyle(int style)
{
    mesh_style_ = static_cast<MeshRenderStyle>(style);
    dispatch_async([style, this](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        if (vtk->mesh_actor_manager_) {
            vtk->mesh_actor_manager_->setCurrentRenderStyle(static_cast<MeshRenderStyle>(style));
        }
        if (select_manager_) {
            select_manager_->setMeshHighlightVisible(style != 7);
            select_manager_->refreshComponentHighlight();
        }
    });
    emit meshStyleChanged();
}

int QRenderWindow::getMeshStyle()
{
    return static_cast<int>(mesh_style_);
}

void QRenderWindow::setDarkBackground(bool dark)
{
    if (dark_background_ == dark)
        return;
    dark_background_ = dark;
    dispatch_async([dark](vtkRenderWindow*, vtkUserData user_data) {
        applyViewportPalette(Data::SafeDownCast(user_data), dark);
    });
    emit darkBackgroundChanged();
}

void QRenderWindow::setTopologyDiagnosticCategoryEnabled(int category, bool enabled)
{
    dispatch_async([category, enabled](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        if (vtk->mesh_actor_manager_)
            vtk->mesh_actor_manager_->setTopologyDiagnosticCategoryEnabled(category, enabled);
    });
}

void QRenderWindow::setDihedralAngleRange(double minimum, double maximum)
{
    dispatch_async([minimum, maximum](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        if (vtk->mesh_actor_manager_)
            vtk->mesh_actor_manager_->setDihedralAngleRange(minimum, maximum);
    });
}

void QRenderWindow::setGeometryTopologyDiagnosticCategoryEnabled(int category, bool enabled)
{
    dispatch_async([category, enabled, this](vtkRenderWindow* renderWindow,
                       vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        if (!vtk || !vtk->geometry_actor_manager_)
            return;
        vtk->geometry_actor_manager_->setTopologyDiagnosticCategoryEnabled(category, enabled);
    });
}

void QRenderWindow::setGeometryTopologyDiagnosticSmallEdgeLength(double threshold)
{
    dispatch_async([threshold](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        if (!vtk || !vtk->geometry_actor_manager_)
            return;
        vtk->geometry_actor_manager_->setTopologyDiagnosticSmallEdgeLength(threshold);
    });
}

void QRenderWindow::setGeometryTopologyDiagnosticSmallFaceArea(double threshold)
{
    dispatch_async([threshold](vtkRenderWindow* renderWindow, vtkUserData userData) -> void {
        Data* vtk = Data::SafeDownCast(userData);
        if (!vtk || !vtk->geometry_actor_manager_)
            return;
        vtk->geometry_actor_manager_->setTopologyDiagnosticSmallFaceArea(threshold);
    });
}

vtkStandardNewMacro(QRenderWindow::Data);

void QRenderWindow::injectRenderRefreshCallback()
{
    if (!feature_adaptor_ || !feature_adaptor_->featureSystem() || !interaction_service_)
        return;
    auto refresh = [this]() {
        dispatch_async([this](vtkRenderWindow* rw, vtkUserData) {
            interaction_service_->syncPending(); // 同步激活迁移并拉取标注到 VTK actor
            rw->Render();
        });
    };
    feature_adaptor_->featureSystem()->setRenderRefreshCallback(refresh);
    // 注入即排空一次：requestRefresh 的合并跳过以"置位必有在途消费者"为前提，
    // 兜底注入前（回调缺失期）置位而未被消费的挂起刷新
    refresh();
}
