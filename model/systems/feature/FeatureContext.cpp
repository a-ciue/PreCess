/**
 * @file FeatureContext.cpp
 * @brief 固定功能服务：查询宿主，任务与预览按构造身份交给框架。
 */
#include "FeatureContext.h"
#include "FeatureSystem.h"
#include "JobRunner.h"
#include "ModelLayer.h"
#include "ModelData.h"
#include "UndoStack.h"

namespace systems::feature {
UndoContext::UndoContext(FeatureSystem& system, std::string owner)
    : system_(system)
    , owner_(std::move(owner))
{
}

bool UndoContext::beginScope(std::string label)
{
    auto* stack = system_.undo_stack_;
    UndoStack::OwnerScope owner_scope(stack, owner_);
    return stack && stack->beginScope(std::move(label));
}

void UndoContext::cancelScope()
{
    auto* stack = system_.undo_stack_;
    UndoStack::OwnerScope owner_scope(stack, owner_);
    if (!stack || stack->scopeId() == 0)
        return;
    if (system_.model_layer_->writesPending() && !system_.model_layer_->hasWritePrivilege()) {
        system_.cancelPendingJobs(owner_);
        if (system_.deferCleanup([stack, owner = owner_, scope_id = stack->scopeId()] {
                UndoStack::OwnerScope owner_scope(stack, owner);
                if (stack->scopeId() == scope_id)
                    stack->cancelScope();
            }))
            return;
    }
    stack->cancelScope();
}

void UndoContext::revertScope()
{
    auto* stack = system_.undo_stack_;
    UndoStack::OwnerScope owner_scope(stack, owner_);
    if (stack && stack->scopeId() != 0)
        stack->revertScope();
}

bool UndoContext::scopeActive() const
{
    auto* stack = system_.undo_stack_;
    UndoStack::OwnerScope owner_scope(stack, owner_);
    return stack && stack->scopeId() != 0;
}

FeatureContext::FeatureContext(FeatureSystem& system, std::string owner, FeatureEventGateway& events,
    FeatureParams& params, InteractionContext& interaction)
    : model(*system.model_layer_)
    , events(events)
    , params(params)
    , interaction(interaction)
    , undo(system, owner)
    , system_(system)
    , owner_(std::move(owner))
{
}

std::optional<Index> FeatureContext::activeModel() const
{
    return system_.active_model_provider_ ? system_.active_model_provider_() : std::nullopt;
}

std::optional<Index> FeatureContext::activeComponent() const
{
    return system_.active_component_provider_ ? system_.active_component_provider_() : std::nullopt;
}

std::optional<ComponentOperator> FeatureContext::componentOperator(Index component_id) const
{
    return model.getComponentOperator(component_id);
}

std::shared_ptr<systems::job::Job> FeatureContext::runComputeJob(std::string label, systems::job::JobTaskFn task)
{
    UndoStack::OwnerScope owner_scope(system_.undo_stack_, owner_);
    return system_.submitComputeJob(std::move(label), std::move(task), owner_);
}

std::any FeatureContext::runFileImport(std::string label,
    std::function<std::vector<ModelPayload>(systems::job::ProgressFn)> parse)
{
    const auto install = [](ModelLayer& layer, std::vector<ModelPayload>& models, systems::job::ProgressFn) {
        for (auto& payload : models)
            layer.addModel(payload.model_name, std::move(payload.components));
    };
#ifndef __EMSCRIPTEN__
    if (system_.job_runner_) {
        return runWritebackJob(std::move(label), [](const ModelLayer&) { return 0; },
            [parse = std::move(parse)](int&, systems::job::ProgressFn report) {
                return parse(std::move(report));
            }, install, true);
    }
#endif
    auto models = parse([](double, const std::string&) { });
    install(model, models, { });
    return { };
}

std::any FeatureContext::runFileExport(std::string label,
    std::function<void(const ModelLayer&, systems::job::ProgressFn)> write)
{
#ifndef __EMSCRIPTEN__
    if (auto* runner = system_.job_runner_) {
        return runner->run(std::move(label), [layer = &model, write = std::move(write)]() mutable {
            return systems::job::JobWork { [layer, write = std::move(write)](systems::job::ProgressFn report) {
                write(*layer, std::move(report));
            } };
        }, { owner_, true });
    }
#endif
    write(model, [](double, const std::string&) { });
    return { };
}

std::shared_ptr<systems::job::Job> FeatureContext::runComponentJob(std::string label, Index component_id, ComponentJobTaskFn task)
{
    UndoStack::OwnerScope owner_scope(system_.undo_stack_, owner_);
    return system_.submitComponentJob(std::move(label), component_id, std::move(task), owner_);
}

std::shared_ptr<systems::job::Job> FeatureContext::runCapturedWriteback(std::string label, Index component_id,
    CaptureJobFn capture, WritebackFn write, bool masked)
{
    UndoStack::OwnerScope owner_scope(system_.undo_stack_, owner_);
    return system_.submitCapturedWriteback(std::move(label), component_id, std::move(capture), std::move(write), owner_, masked);
}

std::shared_ptr<systems::job::Job> FeatureContext::runCapturedWriteback(std::string label,
    LayerCaptureJobFn capture, LayerWritebackFn write, bool masked)
{
    UndoStack::OwnerScope owner_scope(system_.undo_stack_, owner_);
    return system_.submitCapturedWriteback(std::move(label), std::move(capture), std::move(write), owner_, masked);
}
}
