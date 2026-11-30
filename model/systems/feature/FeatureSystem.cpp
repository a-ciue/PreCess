/**
 * @file FeatureSystem.cpp
 */
#include "FeatureSystem.h"
#include "FeatureHandler.h"
#include "FeatureRegistrar.h"
#include "JobRunner.h"
#include "ModelLayer.h"
#include "ModelScope.h"
#include "ShadowComponent.h"
#include "UndoStack.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

namespace systems::feature {
namespace {
    void validateNavigationMenu(const FeatureNavigationMenu& menu)
    {
        if (menu.id.empty() || menu.id.find('/') != std::string::npos || menu.title.empty() || !std::isfinite(menu.order))
            throw std::invalid_argument("FeatureSystem: navigation menu requires an id without '/', title and finite order");
    }

    bool hasNavigationMenu(const std::vector<FeatureNavigationMenu>& menus, const std::string& id)
    {
        return std::any_of(menus.begin(), menus.end(), [&](const auto& menu) { return menu.id == id; });
    }

    void validateNavigationGroup(const FeatureNavigationGroup& group, const std::vector<FeatureNavigationMenu>& menus)
    {
        if (!hasNavigationMenu(menus, group.menu_id))
            throw std::invalid_argument("FeatureSystem: navigation group references an unregistered menu: " + group.menu_id);
        if (group.id.empty() != group.title.empty() || group.id.find('/') != std::string::npos || group.id == "default" || !std::isfinite(group.order))
            throw std::invalid_argument("FeatureSystem: navigation group requires an id without '/' and title; default is reserved for the ungrouped region");
    }

    void validateNavigationEntries(const std::vector<FeatureNavigationEntry>& entries,
        const std::vector<FeatureNavigationMenu>& menus, const std::vector<FeatureNavigationGroup>& groups)
    {
        for (const auto& entry : entries) {
            if (!hasNavigationMenu(menus, entry.menu_id))
                throw std::invalid_argument("FeatureSystem: navigation entry references an unregistered menu: " + entry.menu_id);
            if (!entry.group_id.empty() && !std::any_of(groups.begin(), groups.end(), [&](const auto& group) {
                    return group.menu_id == entry.menu_id && group.id == entry.group_id;
                }))
                throw std::invalid_argument("FeatureSystem: navigation entry references an unregistered group: " + entry.group_id);
            if (!std::isfinite(entry.order))
                throw std::invalid_argument("FeatureSystem: navigation entry order must be finite");
        }
    }
}

bool FeatureSystem::tryRegisterNavigationMenu(FeatureNavigationMenu menu)
{
    model_layer_->assertOperationIdle();
    validateNavigationMenu(menu);
    if (hasNavigationMenu(navigation_menus_, menu.id))
        return false;
    navigation_menus_.push_back(std::move(menu));
    on_feature_infos_changed_();
    return true;
}

bool FeatureSystem::tryRegisterNavigationGroup(FeatureNavigationGroup group)
{
    model_layer_->assertOperationIdle();
    validateNavigationGroup(group, navigation_menus_);
    if (std::any_of(navigation_groups_.begin(), navigation_groups_.end(), [&](const auto& existing) {
            return existing.menu_id == group.menu_id && existing.id == group.id;
        }))
        return false;
    navigation_groups_.push_back(std::move(group));
    on_feature_infos_changed_();
    return true;
}

std::vector<FeatureNavigationMenu> FeatureSystem::getNavigationMenus() const
{
    return navigation_menus_;
}

std::vector<FeatureNavigationGroup> FeatureSystem::getNavigationGroups() const
{
    return navigation_groups_;
}

void FeatureSystem::setNavigationEntries(std::vector<FeatureNavigationEntry> categories)
{
    model_layer_->assertOperationIdle();
    FeatureNavigation navigation;
    for (auto& category : categories)
        navigation.addEntry(std::move(category));
    validateNavigationEntries(navigation.entries(), navigation_menus_, navigation_groups_);
    if (navigation_entries_ == navigation.entries())
        return;
    navigation_entries_ = navigation.entries();
    on_feature_infos_changed_();
}

void FeatureSystem::setNavigationOrder(std::vector<FeatureNavigationOrder> orders)
{
    model_layer_->assertOperationIdle();
    std::vector<FeatureNavigationOrder> accepted;
    for (auto& order : orders) {
        if (order.id.empty())
            continue;
        if (!order.parent.starts_with("group:") && !order.parent.starts_with("entry:"))
            throw std::invalid_argument("FeatureSystem::setNavigationOrder: menu and group order must be declared at registration");
        if (!std::isfinite(order.order))
            throw std::invalid_argument("FeatureSystem::setNavigationOrder: order must be finite");
        if (!std::any_of(accepted.begin(), accepted.end(), [&](const auto& existing) { return existing.parent == order.parent && existing.id == order.id; }))
            accepted.push_back(std::move(order));
    }
    if (navigation_order_ == accepted)
        return;
    navigation_order_ = std::move(accepted);
    on_feature_infos_changed_();
}

std::vector<FeatureNavigationOrder> FeatureSystem::getNavigationOrder() const
{
    return navigation_order_;
}

std::vector<FeatureNavigationEntry> FeatureSystem::getNavigationEntries() const
{
    struct Candidate {
        FeatureNavigationEntry category;
        std::string provider;
    };
    std::map<std::string, Candidate> candidates;
    // 宿主入口不随功能卸载而消失；系统不预设业务类别或菜单路径。
    for (const auto& category : navigation_entries_)
        candidates.emplace(category.id, Candidate { category, "" });
    for (const auto& [name, entry] : entries_) {
        for (const auto& category : entry.info.navigation.entries()) {
            auto found = candidates.find(category.id);
            // 插件描述优先；同类按功能身份选来源，不依赖加载顺序。
            if (found == candidates.end() || found->second.provider.empty() || name < found->second.provider) {
                candidates.insert_or_assign(category.id, Candidate { category, name });
            }
        }
    }
    std::vector<FeatureNavigationEntry> result;
    for (const auto& [id, candidate] : candidates)
        result.push_back(candidate.category);
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.order != b.order ? a.order < b.order : a.id < b.id;
    });
    return result;
}

const std::string FeatureSystem::name = "FeatureSystem";

FeatureSystem::FeatureEntry::FeatureEntry(FeatureSystem& system, const HandlerMetaData& meta_data)
    : info { .name = meta_data.name,
        .display_name = meta_data.display_name,
        .description = meta_data.description,
        .interactive = meta_data.interactive }
    , params(std::vector<core::ArgType> { })
    , interaction_context(system, interaction_state)
    , event_gateway(*system.event_bus_, *system.model_layer_, system.undo_stack_, meta_data.name,
          [&system](std::function<void()> replay) { system.deferEvent(std::move(replay)); })
    , context(system, meta_data.name, event_gateway, params, interaction_context)
{
}

FeatureSystem::FeatureSystem(ModelLayer& model_layer, core::EventBus& event_bus, UndoStack* undo_stack, bool synchronous_jobs)
    : model_layer_(&model_layer)
    , event_bus_(&event_bus)
    , undo_stack_(undo_stack)
    , synchronous_jobs_(synchronous_jobs)
{
    on_feature_infos_changed_ = []() { };
}

FeatureSystem::~FeatureSystem()
{
    // 原生宿主拆解同样先停在飞任务，避免取消请求后提前回滚真实模型。
    if (job_runner_) {
        if (auto job = job_runner_->currentJob(); job && entries_.contains(job->owner())) {
            // 拆解不再进入此前待切换的目标，先让在飞计算和已有清理实际退出。
            if (pending_feature_)
                pending_feature_ = "";
            job_runner_->stop();
        }
    }
    // 析构逐项兜住回调异常，继续其余功能和模型收尾。
    const auto cleanup = [](const char* step, const auto& callback) {
        try {
            callback();
        } catch (const std::exception& error) {
            spdlog::error("FeatureSystem shutdown '{}': {}", step, error.what());
        } catch (...) {
            spdlog::error("FeatureSystem shutdown '{}': unknown exception", step);
        }
    };
    cleanup("deactivate", [&] { exitCurrentFeature(); });
    for (auto&& [feature_name, entry] : entries_) {
        if (entry.handler) {
            cleanup(feature_name.c_str(), [&] { flushAfterCallback([&] { entry.handler->teardown(entry.context); }); });
        }
    }
    // 层兜底：系统拆解前关闭残留层（teardown 后、flush 前——恢复 before₀ 自带 flush）
    cleanup("preview", [&] { if (undo_stack_) undo_stack_->cancelScope(); });
    cleanup("notifications", [&] { model_layer_->flushNotifications(); });
}

void FeatureSystem::cancelPendingJobs(const std::string& owner)
{
    if (auto* runner = taskRunner(); !owner.empty() && runner)
        if (auto job = runner->currentJob(); job && job->owner() == owner)
            job->cancel();
}

bool FeatureSystem::registerHandler(const HandlerMetaData& meta_data, SystemHandlerPtr handler)
{
    model_layer_->assertOperationIdle();
    if (!handler) {
        return false;
    }
    // 同名插件描述刷新不应丢失用户已编辑的参数；声明变化时仍载入新默认值。
    std::optional<FeatureParams> previous_params;
    if (auto previous = entries_.find(meta_data.name); previous != entries_.end())
        previous_params = previous->second.params;
    // 同名功能先注销旧的再替换
    if (entries_.count(meta_data.name)) {
        spdlog::warn("FeatureSystem::registerHandler: feature '{}' already registered, replacing it", meta_data.name);
        unregisterHandler(meta_data);
    }

    // 节点内就地构造全部服务；只保留引用，不跨 setup 持有可能因扩容失效的迭代器。
    FeatureEntry& entry = entries_.try_emplace(meta_data.name, *this, meta_data).first->second;

    // setup、参数准备与父节点校验全部成功后才接纳共享定义，失败不抢占首次注册。
    FeatureRegistrar registrar;
    try {
        handler->setup(registrar, entry.context);

        // 参数对象地址不变，context 内部引用继续有效。
        entry.params = FeatureParams(registrar.argTypes());
        if (previous_params && std::equal(previous_params->types().begin(), previous_params->types().end(), registrar.argTypes().begin(), registrar.argTypes().end(), [](const auto& a, const auto& b) {
                return a.name == b.name && a.type == b.type && a.content == b.content;
            }))
            entry.params = std::move(*previous_params);
        entry.info.arg_types = registrar.argTypes();
        entry.info.file_type = registrar.fileType();
        entry.info.navigation = registrar.navigation();
        entry.info.key_bindings = registrar.keyBindings();

        auto menus = navigation_menus_;
        auto groups = navigation_groups_;
        for (const auto& menu : registrar.navigationMenus()) {
            validateNavigationMenu(menu);
            if (!hasNavigationMenu(menus, menu.id))
                menus.push_back(menu);
        }
        for (const auto& group : registrar.navigationGroups()) {
            validateNavigationGroup(group, menus);
            if (!std::any_of(groups.begin(), groups.end(), [&](const auto& existing) {
                    return existing.menu_id == group.menu_id && existing.id == group.id;
                }))
                groups.push_back(group);
        }
        validateNavigationEntries(entry.info.navigation.entries(), menus, groups);
        entry.handler = std::move(handler);
        navigation_menus_.swap(menus);
        navigation_groups_.swap(groups);
    } catch (...) {
        entries_.erase(meta_data.name);
        throw;
    }

    spdlog::info("FeatureSystem::registerHandler: Registered feature '{}'", meta_data.name);
    on_feature_infos_changed_();
    return true;
}

std::vector<FileFeatureInfo> FeatureSystem::getFileTypes(FileDirection direction) const
{
    std::vector<FileFeatureInfo> result;
    for (const auto& [name, entry] : entries_) {
        const auto& declared = entry.info.file_type;
        if (entry.handler && declared && declared->direction == direction)
            result.push_back({ name, entry.info.display_name, declared->extensions });
    }
    std::sort(result.begin(), result.end(), [](const auto& left, const auto& right) {
        return left.display_name != right.display_name ? left.display_name < right.display_name : left.feature < right.feature;
    });
    return result;
}

void FeatureSystem::unregisterHandler(const HandlerMetaData& meta_data)
{
    model_layer_->assertOperationIdle();
    auto it = entries_.find(meta_data.name);
    if (it == entries_.end()) {
        spdlog::warn("FeatureSystem::unregisterHandler: Feature '{}' not found", meta_data.name);
        return;
    }
    // 注销同步完成；活动功能复用切出流程，再 teardown 与移除条目。
    if (current_feature_ == meta_data.name)
        exitCurrentFeature();
    if (it->second.handler) {
        flushAfterCallback([&] { it->second.handler->teardown(it->second.context); });
    }
    // 注销只清理该功能的残留预览，不影响其他功能的层。
    it->second.context.undo.cancelScope();
    entries_.erase(it);
    spdlog::info("FeatureSystem::unregisterHandler: Unregistered feature '{}'", meta_data.name);
    on_feature_infos_changed_();
}

std::any FeatureSystem::invoke(const std::string& unique_name)
{
    if (model_layer_->writesPending() && !model_layer_->hasWritePrivilege()) {
        spdlog::warn("FeatureSystem::invoke: '{}' rejected while model operation is pending", unique_name);
        return { };
    }
    auto it = entries_.find(unique_name);
    if (it == entries_.end() || !it->second.handler) {
        spdlog::error("FeatureSystem::invoke: Feature '{}' not found", unique_name);
        return { };
    }

    // 操作边界（统一装配，无模式分支）：execute 返回后统一 flush 本次操作的组件变更通知；
    // ModelScope 析构收尾与退出原因无关：异常时先 flush 再传播，部分写入的通知不丢。
    // 正式边界以功能显示名记录，收尾吸收并关闭本功能预览；插件不配对提交。
    // 异常路径同样保留部分效果的可撤销语义。
    FeatureEntry& entry = it->second;
    // 所有者上下文（先于边界构造、后于其析构）：本功能开的边界/层带功能唯一名——
    // 自己的 execute 使用并在收尾吸收预览；其他正式操作开边界即撤销
    ModelScope scope(*model_layer_, undo_stack_, entry.info.display_name,
        ModelScope::Kind::Execute, unique_name);
    struct ExecuteOwnerScope {
        const std::string*& current;
        const std::string* previous;
        ~ExecuteOwnerScope() { current = previous; }
    } execute_owner { executing_owner_, std::exchange(executing_owner_, &it->first) };
    const auto previous_job = job_runner_ ? job_runner_->currentJob() : nullptr;
    try {
        auto result = entry.handler->execute(entry.context);
        // 无状态栏的原生调用维持同步失败抛异常的约定。
        if (synchronous_jobs_ && !job_runner_) {
            const auto* job = std::any_cast<std::shared_ptr<systems::job::Job>>(&result);
            if (job && *job && (*job)->state() == systems::job::JobState::Failed)
                throw std::runtime_error((*job)->error());
        }
        return result;
    } catch (...) {
        if (job_runner_)
            if (auto job = job_runner_->currentJob(); job && job != previous_job && job->owner() == unique_name)
                job->cancel();
        throw;
    }
}

void FeatureSystem::flushAfterCallback(const std::function<void()>& fn)
{
    // 生命周期回调（setup/teardown/activate/deactivate）不成记录：仅 flush 边界——
    // ModelScope 析构收尾与退出原因无关（异常路径同样 flush 再传播）
    ModelScope scope(*model_layer_, undo_stack_, { }, ModelScope::Kind::Cleanup);
    fn();
}

bool FeatureSystem::setParameter(const std::string& unique_name, std::size_t index, core::ArgObject value)
{
    auto it = entries_.find(unique_name);
    if (it == entries_.end()) {
        spdlog::error("FeatureSystem::setParameter: Feature '{}' not found", unique_name);
        return false;
    }
    if (index >= it->second.params.count()) {
        spdlog::error("FeatureSystem::setParameter: param index {} out of range for feature '{}'", index, unique_name);
        return false;
    }
    it->second.params.setValue(index, value);
    event_bus_->publish(ParameterChangedEvent { unique_name, index, std::move(value) });
    return true;
}

std::vector<FeatureInfo*> FeatureSystem::getFeatureInfos()
{
    std::vector<FeatureInfo*> infos;
    infos.reserve(entries_.size());
    for (auto&& [feature_name, entry] : entries_) {
        infos.push_back(&entry.info);
    }
    return infos;
}

const FeatureParams* FeatureSystem::params(const std::string& unique_name) const
{
    auto it = entries_.find(unique_name);
    return it == entries_.end() ? nullptr : &it->second.params;
}

interaction::InteractionState* FeatureSystem::activeInteraction()
{
    for (auto&& [feature_name, entry] : entries_) {
        if (entry.info.interactive && entry.interaction_state.active) {
            return &entry.interaction_state;
        }
    }
    return nullptr;
}

bool FeatureSystem::setFeatureActive(const std::string& unique_name)
{
    model_layer_->assertOwnerThread();
    if (!unique_name.empty()) {
        auto target = entries_.find(unique_name);
        if (target == entries_.end() || !target->second.handler) {
            spdlog::warn("FeatureSystem::setFeatureActive: feature '{}' not found", unique_name);
            return false;
        }
    }
    if (model_layer_->writesPending()) {
        if (!pending_feature_ && unique_name == current_feature_)
            return true;
        // 即使当前处于清理授权段，也只登记目标，避免生命周期回调重入销毁条目。
        if (!pending_feature_ && !deferCleanup([this] {
                auto target = std::exchange(pending_feature_, std::nullopt);
                applyFeatureActive(*target);
            }))
            return false;
        pending_feature_ = unique_name;
        cancelPendingJobs(current_feature_);
        return true;
    }
    applyFeatureActive(unique_name);
    return true;
}

void FeatureSystem::exitCurrentFeature()
{
    if (current_feature_.empty())
        return;
    auto cur = entries_.find(current_feature_);
    // 回调失败仍完成预览、会话和交互清理，再把错误交给调用边界。
    std::exception_ptr failure;
    if (cur != entries_.end() && cur->second.handler) {
        // deactivate 的渲染清理先挂上，再回滚预览、折叠会话并下线交互。
        try {
            flushAfterCallback([&] { cur->second.handler->deactivate(cur->second.context); });
        } catch (...) {
            failure = std::current_exception();
        }
        if (undo_stack_) {
            undo_stack_->cancelScope();
            undo_stack_->endSession(current_feature_);
        }
        if (cur->second.info.interactive)
            cur->second.interaction_context.setActive(false);
    }
    current_feature_.clear();
    if (failure)
        std::rethrow_exception(failure);
}

void FeatureSystem::applyFeatureActive(const std::string& unique_name)
{
    if (unique_name == current_feature_)
        return;
    exitCurrentFeature();
    if (unique_name.empty())
        return;
    FeatureEntry& entry = entries_.at(unique_name);
    {
        ModelScope scope(*model_layer_, undo_stack_, { }, ModelScope::Kind::Notify);
        entry.handler->activate(entry.context);
    }
    if (entry.info.interactive)
        entry.interaction_context.setActive(true);
    current_feature_ = unique_name;
    if (undo_stack_)
        undo_stack_->beginSession(unique_name, entry.info.display_name);
}

void FeatureSystem::setOnFeatureInfosChanged(std::function<void()> callback)
{
    on_feature_infos_changed_ = std::move(callback);
}

void FeatureSystem::setActiveModelProvider(std::function<std::optional<Index>()> provider)
{
    active_model_provider_ = std::move(provider);
}

void FeatureSystem::setActiveComponentProvider(std::function<std::optional<Index>()> provider)
{
    active_component_provider_ = std::move(provider);
}

void FeatureSystem::setRenderRefreshCallback(std::function<void()> callback)
{
    render_refresh_callback_ = std::move(callback);
}

void FeatureSystem::deactivateOtherInteractions(const interaction::InteractionState& state)
{
    for (auto&& [name, entry] : entries_)
        if (&entry.interaction_state != &state)
            entry.interaction_state.active = false;
}

void FeatureSystem::notifyRenderRefresh()
{
    if (render_refresh_callback_)
        render_refresh_callback_();
}

void FeatureSystem::setJobRunner(systems::job::JobRunner* runner)
{
    model_layer_->assertOperationIdle();
    if (runner)
        runner->assertHost(*model_layer_, undo_stack_);
    job_runner_ = runner;
}

bool FeatureSystem::shouldRunJobSynchronously(const std::string& owner) const noexcept
{
    return synchronous_jobs_ && executing_owner_ && *executing_owner_ == owner && undo_stack_
        && undo_stack_->inOperation() && !undo_stack_->inPreviewCallback();
}

systems::job::JobRunner* FeatureSystem::taskRunner() const noexcept
{
    return job_runner_ ? job_runner_ : synchronous_runner_.get();
}

std::shared_ptr<systems::job::Job> FeatureSystem::runSynchronousJob(std::string label,
    std::function<systems::job::JobWork()> prepare, systems::job::JobOptions options)
{
    if (!taskRunner()) {
        synchronous_runner_ = std::make_unique<systems::job::JobRunner>(*model_layer_, undo_stack_);
        synchronous_runner_->setOnFinished([this](systems::job::Job&) { flushDeferredEvents(); });
    }
    options.run_on_owner_thread = true;
    return taskRunner()->run(std::move(label), std::move(prepare), std::move(options));
}

std::shared_ptr<systems::job::Job> FeatureSystem::submitWriteJob(std::string label, const std::string& owner,
    std::function<systems::job::JobWork()> prepare, std::optional<std::uint64_t> preview_scope, bool masked)
{
    if (!job_runner_)
        return nullptr;
    return job_runner_->run(label, [this, prepare = std::move(prepare), label, owner, preview_scope]() mutable {
        auto work = prepare();
        if (!work.task)
            return work;
        work.commit = [this, apply = std::move(work.commit), label, owner, preview_scope](systems::job::ProgressFn report) {
            ModelScope scope(*model_layer_, undo_stack_, label,
                preview_scope ? ModelScope::Kind::Preview : ModelScope::Kind::Execute, owner);
            if (preview_scope && undo_stack_->scopeId() != *preview_scope)
                throw ModelOperationBusy("FeatureSystem: preview result no longer owns its scope");
            apply(std::move(report));
        };
        return work; }, { owner, masked, false, !preview_scope });
}

std::shared_ptr<systems::job::Job> FeatureSystem::submitComputeJob(std::string name,
    systems::job::JobTaskFn task, const std::string& owner, bool masked)
{
    auto prepare = [task = std::move(task)]() mutable { return systems::job::JobWork { std::move(task), { } }; };
    if (shouldRunJobSynchronously(owner))
        return runSynchronousJob(std::move(name), std::move(prepare), { owner, masked });
    if (!job_runner_)
        return nullptr;
    return job_runner_->run(std::move(name), std::move(prepare), { owner, masked });
}

std::shared_ptr<systems::job::Job> FeatureSystem::submitCapturedWriteback(std::string label,
    Index component_id, CaptureJobFn capture, WritebackFn write, const std::string& owner, bool masked)
{
    return submitCapturedWriteback(std::move(label), [this, component_id, capture = std::move(capture)](const ModelLayer&) {
        auto target = model_layer_->getComponentOperator(component_id);
        if (!target)
            return systems::job::JobTaskFn { };
        return capture(*target); }, [component_id, write = std::move(write)](ModelLayer& layer, systems::job::ProgressFn report) {
        auto target = layer.getComponentOperator(component_id);
        if (!target)
            throw std::runtime_error("FeatureSystem: occupied writeback target disappeared");
        write(*target, std::move(report)); }, owner, masked);
}

std::shared_ptr<systems::job::Job> FeatureSystem::submitCapturedWriteback(std::string label,
    LayerCaptureJobFn capture, LayerWritebackFn write, const std::string& owner, bool masked)
{
    std::optional<std::uint64_t> preview_scope;
    if (undo_stack_) {
        // 同步 execute 内发布属于正式操作；事件只能回写自己的有效预览。
        if (undo_stack_->inPreviewCallback() || !undo_stack_->inOperation()) {
            const auto id = undo_stack_->scopeId();
            if (!id || undo_stack_->inOperation())
                return nullptr;
            preview_scope = id;
        }
    }
    auto prepare = [this, capture = std::move(capture), write = std::move(write)] {
        // 已占用且无写授权；插件捕获误写在模型底层拒绝。
        return systems::job::JobWork { capture(*model_layer_), [this, write](systems::job::ProgressFn report) { write(*model_layer_, std::move(report)); } };
    };
    // 同步回写沿用当前 execute，后台回写才需要重开提交边界。
    if (shouldRunJobSynchronously(owner))
        return runSynchronousJob(std::move(label), std::move(prepare), { .owner = owner, .masked = masked, .continue_operation = true });
    return submitWriteJob(std::move(label), owner, std::move(prepare), preview_scope, masked);
}

std::shared_ptr<systems::job::Job> FeatureSystem::submitComponentJob(std::string label, Index component_id,
    ComponentJobTaskFn task, const std::string& owner)
{
    if (undo_stack_ && (!undo_stack_->inOperation() || undo_stack_->inPreviewCallback() || undo_stack_->scopeActive()))
        return nullptr;
    return submitWriteJob(label, owner, [this, component_id, task = std::move(task)] {
        auto target = model_layer_->getComponentOperator(component_id);
        if (!target || target->component().geometry || target->component().mapping)
            return systems::job::JobWork { };
        auto shadow = std::make_shared<systems::job::ShadowComponent>(*target);
        return systems::job::JobWork { [shadow, task](systems::job::ProgressFn report) {
            auto target = shadow->target();
            task(target, std::move(report));
            shadow->finishCompute();
        }, [this, shadow](systems::job::ProgressFn) { shadow->apply(*model_layer_); } }; }, std::nullopt, true);
}

bool FeatureSystem::deferCleanup(std::function<void()> cleanup)
{
    auto* runner = taskRunner();
    if (!runner)
        return false;
    return runner->deferUntilFinished([lifetime = std::weak_ptr<int>(lifetime_), cleanup = std::move(cleanup)] {
        if (!lifetime.expired())
            cleanup();
    });
}

void FeatureSystem::deferEvent(std::function<void()> replay)
{
    model_layer_->assertOwnerThread();
    deferred_events_.push_back(std::move(replay));
}

void FeatureSystem::flushDeferredEvents()
{
    model_layer_->assertOwnerThread();
    if (model_layer_->writesPending())
        return; // 迟到终态通知不在后继任务占用期取走通知。
    std::vector<std::function<void()>> pending;
    pending.swap(deferred_events_);
    for (auto& replay : pending) {
        try {
            replay();
        } catch (const std::exception& e) {
            // 发布者已错过，异常不外传（重放位于 GUI 事件处理栈内）：记日志保其余重放继续
            spdlog::error("FeatureSystem::flushDeferredEvents: deferred callback failed: {}", e.what());
        } catch (...) {
            spdlog::error("FeatureSystem::flushDeferredEvents: deferred callback failed with unknown exception");
        }
    }
}

bool FeatureSystem::dispatchKeyEvent(const KeyEvent& event)
{
    // 冻结期按键整体不派发（原始流与绑定路由双路径跳过）：遮罩已挡用户输入，
    // 此处为程序化派发（如自动化测试/脚本注入）的兜底——模型与影子须保持同源
    if (model_layer_->writesPending())
        return false;
    // 原始事件流先广播，观察者总能收到；再做按键绑定路由并返回消费结果。
    // 路由可能更新本功能预览；通知作用域也在异常退出时收尾，不建立正式记录。
    event_bus_->publish(event);
    ModelScope scope(*model_layer_, undo_stack_, { }, ModelScope::Kind::Notify);
    return routeKeyEvent(event);
}

bool FeatureSystem::routeKeyEvent(const KeyEvent& event)
{
    if (!event.pressed) {
        return false; // 按键绑定仅在按下时触发；释放流由功能自行订阅 KeyEvent
    }
    bool consumed = false;
    for (auto&& [feature_name, entry] : entries_) {
        for (const KeyBinding& binding : entry.info.key_bindings) {
            if (binding.key == event.key && binding.modifiers == event.modifiers) {
                // 显式 execute 声明走正式入口；普通按键回调只获得预览访问。
                // 通知由外层 dispatchKeyEvent 统一 flush。
                UndoStack::OwnerScope owner_scope(undo_stack_, feature_name);
                if (binding.execute) {
                    invoke(feature_name);
                    consumed = true;
                } else {
                    UndoStack::PreviewAccess preview_access(undo_stack_);
                    try {
                        consumed = entry.handler->onKeyEvent(event) || consumed;
                    } catch (const ModelOperationBusy& e) {
                        spdlog::warn("FeatureSystem: key callback rejected: {}", e.what());
                    }
                }
            }
        }
    }
    return consumed;
}
}
