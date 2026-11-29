/**
 * @file FeatureContext.h
 * @brief 功能上下文：功能访问软件环境的入口
 */
#ifndef FEATURE_CONTEXT_H
#define FEATURE_CONTEXT_H
#include "ComponentOperator.h" // std::optional<ComponentOperator> 需要完整类型
#include "Core.h"
#include "FeatureEventGateway.h" // events 成员类型（功能经其订阅事件，调用点需完整类型）
#include "Job.h" // runJob 成员类型（systems::job::Job / JobTaskFn）

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

class ModelLayer;

namespace systems::feature {
class FeatureParams;
class InteractionContext;
class FeatureSystem;
struct FeatureContext;

//! @brief 任务在 Qt 宿主中的呈现方式。调度、模型占用和撤销规则由框架统一处理。
enum class JobPresentation {
    StatusOnly, //!< 只在状态栏显示任务。
    BusyOverlay, //!< 额外显示忙碌遮罩，暂停业务区交互。
};

//! 影子组件任务体：写面 = 影子目标组件的操作句柄（scope 限目标组件，无 io、无其他组件访问）
//! report 为心跳（含取消检查）；写入落影子层，由框架在 undo 边界内提交/丢弃
using ComponentJobTaskFn = std::function<void(ComponentOperator& shadow_target, systems::job::ProgressFn report)>;

//! GUI 回写段：框架在发布前校验目标，在持有操作占用的提交段交付就绪写面。
using WritebackFn = std::function<void(ComponentOperator&, systems::job::ProgressFn)>;
//! GUI 准备段：框架持有模型操作占用，按目标只读捕获输入，返回纯计算任务。
using CaptureJobFn = std::function<systems::job::JobTaskFn(const ComponentOperator&)>;
//! GUI 准备与提交覆盖整个模型层；worker 仍只拿自持输入和结果。
using LayerCaptureJobFn = std::function<systems::job::JobTaskFn(const ModelLayer&)>;
using LayerWritebackFn = std::function<void(ModelLayer&, systems::job::ProgressFn)>;

/**
 * @brief 临时预览视图：插件控制两次 execute 之间的开层、重试和取消。
 *
 * 捕获由 UndoStack 持有。事件回调只更新自己的层，不维护正式历史；
 * execute 收尾由框架吸收层的最早前像与最终效果，关闭层并形成操作记录。
 * 插件无需提交层或配对正式操作边界。
 */
class UndoContext {
public:
    //! @brief 开启本功能预览，捕获覆盖层内组件与结构修改；无栈返回 false。
    bool beginScope(std::string label);
    //! @brief 回滚关闭本功能预览；忙时请求取消并由框架延后清理。
    void cancelScope();
    //! @brief 回滚本功能预览，保持层身份供重试。
    void revertScope();
    //! @brief 本功能是否有进行中的预览。
    bool scopeActive() const;

private:
    friend struct FeatureContext;
    UndoContext(FeatureSystem& system, std::string owner);
    FeatureSystem& system_;
    const std::string owner_;
};

/**
 * @brief 功能上下文，由 FeatureSystem 装配并在 setup()/activate()/execute() 时传给功能
 *
 * 固定绑定所属系统与功能身份；框架服务始终可调用，查询结果可为空。
 * 宿主动态 provider 由系统持有，晚装配仍生效。功能层不反向依赖 app 层。
 *
 * @note activeModel/activeComponent 是对象树选中态的动态查询，只视作一种提示：
 *       不要强制要求用户执行功能前在对象树中选中 component；目标组件优先经
 *       `Selector` 类型参数（FeatureParams）让用户显式选择后解析。
 */
struct FeatureContext {
    ModelLayer& model; //> 模型层入口
    FeatureEventGateway& events; //> 事件网关，功能在 setup() 中订阅事件（回调返回后自动 flush 组件变更通知）
    FeatureParams& params; //> 本功能的持久参数集
    InteractionContext& interaction; //> 视口交互入口，功能在 setup() 中订阅拾取/悬停回调
    //! @brief 查询对象树当前模型提示；无 provider 返回空。
    std::optional<Index> activeModel() const;
    //! @brief 查询对象树当前组件提示；无 provider 返回空。
    std::optional<Index> activeComponent() const;
    //! @brief 按身份查询所属模型的组件操作句柄。
    std::optional<ComponentOperator> componentOperator(Index component_id) const;
    UndoContext undo; //> undo 上下文（插件层接口入口；语义见 UndoContext 注释）
    /**
     * @brief 执行无需回写模型的任务，例如统计或导出文件。
     * 任务期间可只读借用 model。共享数据和缓存保持只读，模型引用只在任务回调内使用。
     * 任务从受理到清理结束持续占用模型，执行方式由宿主决定。
     * @param label 状态栏显示的任务名称。
     * @param task 执行回调。每次调用 report 时检查取消请求，业务失败通过异常上报。
     * @param presentation 任务的界面呈现方式。后台执行期间状态栏提供进度和取消入口。
     * @return 受理后返回 Job，拒绝时返回空。同步宿主在正式 execute 内完成任务，返回终态 Job。
     */
    std::shared_ptr<systems::job::Job> runJob(std::string label, systems::job::JobTaskFn task,
        JobPresentation presentation = JobPresentation::StatusOnly);

    /**
     * @brief 单组件影子回写的语法糖，框架负责复制组件并提交副本。
     * 后台回调修改副本，宿主线程提交。计算失败或提交前取消时丢弃副本。
     * 需要后台执行器并固定开启忙碌遮罩。仅在无预览层的正式 execute 中首次模型写入前提交。
     * 目标限无几何和映射的组件。
     */
    std::shared_ptr<systems::job::Job> runComponentJob(std::string label, Index component_id, ComponentJobTaskFn task);

    /** @brief 由系统构造完整上下文，所属模型与功能身份不再通过闭包装配。 */
    FeatureContext(FeatureSystem& system, std::string owner, FeatureEventGateway& events,
        FeatureParams& params, InteractionContext& interaction);

    //! @brief 已有自持输入时，可直接提供计算和回写回调，默认显示忙碌遮罩。
    template <typename Compute, typename Write>
        requires std::is_invocable_v<Compute&, systems::job::ProgressFn>
        && !std::is_void_v<std::invoke_result_t<Compute&, systems::job::ProgressFn>>
        && std::is_invocable_v<Write&, ComponentOperator&,
            std::decay_t<std::invoke_result_t<Compute&, systems::job::ProgressFn>>&, systems::job::ProgressFn>
    std::shared_ptr<systems::job::Job> runWritebackJob(
        std::string label, Index component_id, Compute compute, Write write,
        JobPresentation presentation = JobPresentation::BusyOverlay)
    {
        auto compute_without_capture = [compute = std::move(compute)](int&, systems::job::ProgressFn report) mutable -> decltype(auto) {
            return std::invoke(compute, std::move(report));
        };
        return runWritebackJob(std::move(label), component_id, [](const ComponentOperator&) { return 0; }, std::move(compute_without_capture), std::move(write), presentation);
    }

    /**
     * @brief 捕获目标组件的输入，计算成功后在宿主线程回写。
     * 框架先占用模型，capture 从只读目标提取输入。compute 失败或提交前取消时跳过 write。
     * 提交时沿用发布时的正式撤销边界或预览层身份。
     * compute 和 write 都可上报进度，计算期间的 report 同时检查取消请求。
     * @param presentation 默认显示忙碌遮罩。需要持续交互的预览可传入 JobPresentation::StatusOnly。
     */
    template <typename Capture, typename Compute, typename Write>
        requires std::is_invocable_v<const Capture&, const ComponentOperator&>
    std::shared_ptr<systems::job::Job> runWritebackJob(
        std::string label, Index component_id, Capture capture, Compute compute, Write write,
        JobPresentation presentation = JobPresentation::BusyOverlay)
    {
        using Input = std::decay_t<std::invoke_result_t<const Capture&, const ComponentOperator&>>;
        using Result = std::decay_t<std::invoke_result_t<Compute&, Input&, systems::job::ProgressFn>>;
        // 访问阶段由 Runner 定序；一个载体同时持有输入与结果，不再分别共享。
        struct Payload {
            std::optional<Input> input;
            std::optional<Result> result;
        };
        auto payload = std::make_shared<Payload>();
        auto prepare = [capture = std::move(capture), compute = std::move(compute), payload](const ComponentOperator& op) {
            payload->input.emplace(std::invoke(capture, op));
            return systems::job::JobTaskFn {
                [compute, payload](systems::job::ProgressFn report) mutable {
                    payload->result.emplace(std::invoke(compute, *payload->input, std::move(report)));
                }
            };
        };
        auto apply = [write = std::move(write), payload](ComponentOperator& op, systems::job::ProgressFn report) mutable {
            std::invoke(write, op, *payload->result, std::move(report));
        };
        return runCapturedWriteback(std::move(label), component_id, std::move(prepare), std::move(apply), presentation);
    }

    /**
     * @brief 捕获模型层输入，计算成功后在宿主线程安装结果。
     * 支持增删模型、安装几何以及修改多个组件。插件负责准备自持输入和独立的几何结果。
     * 同步宿主的正式 execute 沿用当前边界完成回写，返回终态 Job。
     * @param presentation 默认显示忙碌遮罩。传入 JobPresentation::StatusOnly 时只显示状态栏。
     */
    template <typename Capture, typename Compute, typename Write>
        requires std::is_invocable_v<const Capture&, const ModelLayer&>
    std::shared_ptr<systems::job::Job> runWritebackJob(
        std::string label, Capture capture, Compute compute, Write write,
        JobPresentation presentation = JobPresentation::BusyOverlay)
    {
        using Input = std::decay_t<std::invoke_result_t<const Capture&, const ModelLayer&>>;
        using Result = std::decay_t<std::invoke_result_t<Compute&, Input&, systems::job::ProgressFn>>;
        struct Payload {
            std::optional<Input> input;
            std::optional<Result> result;
        };
        auto payload = std::make_shared<Payload>();
        auto prepare = [capture = std::move(capture), compute = std::move(compute), payload](const ModelLayer& layer) {
            payload->input.emplace(std::invoke(capture, layer));
            return systems::job::JobTaskFn {
                [compute, payload](systems::job::ProgressFn report) mutable {
                    payload->result.emplace(std::invoke(compute, *payload->input, std::move(report)));
                }
            };
        };
        auto apply = [write = std::move(write), payload](ModelLayer& layer, systems::job::ProgressFn report) mutable {
            std::invoke(write, layer, *payload->result, std::move(report));
        };
        return runCapturedWriteback(std::move(label), std::move(prepare), std::move(apply), presentation);
    }

private:
    //! @brief 类型化入口复用系统的目标捕获、占用与提交规则。
    std::shared_ptr<systems::job::Job> runCapturedWriteback(std::string label, Index component_id,
        CaptureJobFn capture, WritebackFn write, JobPresentation presentation);
    std::shared_ptr<systems::job::Job> runCapturedWriteback(std::string label,
        LayerCaptureJobFn capture, LayerWritebackFn write, JobPresentation presentation);
    FeatureSystem& system_;
    const std::string owner_;
};
}
#endif // FEATURE_CONTEXT_H
