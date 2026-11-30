/**
 * @file TaskDemoHandler.h
 * @brief 演示无回写任务、影子组件修改和类型化回写
 */
#pragma once
#include "FeatureHandler.h"

namespace systems::feature {
/**
 * @brief 任务演示：execute 按参数选择三类任务
 *
 * - 模式 0 用 ctx.runJob 演示只读任务。任务上报进度，用户仍可浏览界面和调整参数。
 * - 模式 1 用 ctx.runComponentJob 在影子组件中添加一个点。任务显示忙碌遮罩，提交后可撤销。
 * - 模式 2 用 ctx.runWritebackJob 计算新点并在宿主线程回写。显式选择 StatusOnly，仅在状态栏显示进度，提交后可撤销。
 *
 * 计算期间每次调用 report 都会检查取消请求，框架在提交前再次检查。
 */
class TaskDemoHandler : public FeatureHandler {
public:
    void setup(FeatureRegistrar& reg, FeatureContext& ctx) override;
    std::any execute(FeatureContext& ctx) override;
};
}
