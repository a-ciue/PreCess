# 插件 API 与生命周期

以所用 SDK 的头文件为准：`FeatureHandler.h`、`FeatureRegistrar.h`、`FeatureNavigation.h`、`FeatureContext.h`、`ComponentOperator.h` 和交互相关头文件。SDK 处于预览阶段，接口可能不兼容。

## 注册、参数和导航

- 插件继承 `QObject` 和 `systems::PluginBase`，通过 `HandlerCreatorDestroyerFactory` 在插件侧创建、销毁 Handler，保持 DLL 边界两侧分配释放配对。
- 算法、编辑、模型文件导入导出和通用功能使用 `FeatureHandler`，JSON 的 `system` 为 `FeatureSystem`。旧 Edit 接口仅服务已有调用者。
- `setup` 声明参数、菜单、按键和事件订阅；`activate/deactivate` 对应反复进出功能，`teardown` 对应注销。上下文服务始终可调用，查询或任务结果可空；订阅句柄须保活并随生命周期退订。
- `ctx.events.subscribe<ParameterChangedEvent>` 自动按所属功能过滤，全局监听用 `ctx.events.bus()`；Button 参数只处理参数下标。目标优先用 Selector，活动组件只作提示；点 gid 经 `ModelLayer::pointIdMap()` 解析组件，局部边/面选择携 `component_id`。

## 统一功能入口

功能入口通过 `navigation().addEntry` 注册：

```cpp
registrar.addParameter({ ArgTypeEnum::Int, "迭代数", "100" });
registrar.addNavigationMenu({ "features", "功能", 80 });
registrar.addNavigationGroup({ "features", "solve", "求解" });
registrar.navigation().addEntry({ "analysis", "分析", "", 20, "features", "solve" });
registrar.navigation().setLabel("稳态求解器");
```

- 菜单为 `{id, title, order=1000}`，分组为 `{menu_id, id, title, order=0}`，入口为 `{id, title, icon, order=0, menu_id, group_id}`。父节点引用须有效；空 `group_id` 表示未分组。菜单、分组 ID 不含 `/`，`default` 为保留 ID。
- 父节点在功能注册成功后统一接纳，首次定义保留至会话结束；卸载后空菜单和分组隐藏。
- 相同入口 ID 聚合子功能，同一功能的多个入口共用参数和状态。单个子功能直接显示参数，多个显示选择器；空常驻入口禁用执行，无入口的功能归入“功能”菜单。
- 顺序值为有限 `double`，同值按稳定 ID 排序。入口顺序写在描述中，`setLabel/setIcon/setOrder` 配置子功能；同一功能在各入口使用相同默认顺序，宿主可覆盖。`setEntryDefault(id, parameter, value)` 设置入口参数预设，Combo 值为索引字符串。
- 导航在 setup 声明；JSON 只保留身份和能力，不使用 `menu_path` 或插件 `addOrder`。

## 模型写与 undo

- 写入使用 `ComponentOperator` 的语义函数或 `editableMesh(MeshEditKind)`；申请可写网格即标脏，拓扑修改用 `Topology`，仅坐标变化用 `NonTopology`。通知由框架收尾，不直接改裸字段或手调通知。
- 正式 `execute` 由框架记 undo；事件只写自己的预览层，通过 `ctx.undo.beginScope/revertScope/cancelScope` 管理，正式执行确认、退出回滚由框架负责。插件不调用 undo/redo，操作边界内禁止模态对话框或嵌套事件循环；契约见 `FeatureContext.h`。
- 回写任务的模型输入须在宿主线程只读捕获并自持。几何结果由插件构造，不原地修改与 undo 前像共享的 TShape。

## 文件导入与导出

- 按格式分别注册导入和导出 Feature，共享编解码器。在 `setup` 用 `registrar.setFileType` 声明方向与扩展名。
- 内置导入 Feature 用 `ctx.runWritebackJob` 捕获路径、解析批次并一次安装成功项。解析返回空时记录并跳过该文件，整批无结果时报告失败。解析抛异常或提交前取消时，丢弃未提交的结果。
- 导出先获取路径和组件选择，再用 `ctx.runJob` 只读借用模型并写出文件。任务结束后释放对模型的借用。

## 任务执行

Feature 任务共用单槽 `JobRunner`，提交被拒时返回空。插件不得以同步写绕过占用，也不得自建线程修改真实模型。

- `runJob(label, task)` 用于无需回写模型的任务，例如统计、只读检查和文件导出。`task` 返回 `void`，失败时抛异常。任务可以只读借用模型直到回调返回。通过 `const` 对象访问指针成员时，同样要保持指向的数据和缓存只读。任务本身没有提交阶段，预览和撤销仍由外层功能执行边界管理。
- `runWritebackJob` 用于导入、编辑等需要修改模型的任务。`capture` 在宿主线程通过 `const ModelLayer&` 或 `const ComponentOperator&` 准备自持输入，`compute` 从自持输入产生结果，`write` 在宿主线程把结果写回模型层或组件。正式执行沿用撤销边界，事件回写只进入发布时的预览层。提交途中抛异常时，已经写入的部分仍可撤销。
- 按组件回写时，已有自持输入可省略 `capture`。目标不存在时任务被拒。框架允许几何组件，插件按业务验证目标是否具备所需数据。准备回调抛异常时框架释放占用。
- 宿主选择同步或后台执行。浏览器与默认原生会话在正式 `execute` 内完成任务并返回终态 Job，原生宿主通过 `FeatureSystem::invoke` 调用功能。预览或事件任务需要后台执行器。
- `runComponentJob(label, component_id, task)` 是 `runWritebackJob` 面向单个影子组件的语法糖。框架在准备阶段复制目标组件，后台执行 `task` 修改副本，最后在宿主线程把副本应用到真实组件。计算失败或提交前取消时丢弃副本。该入口需要后台执行器，固定开启忙碌遮罩，只允许在没有预览层的正式 `execute` 中、首次写模型前提交。目标组件不能带几何或映射。示例见 `examples/TaskDemoPlugin`。

### 任务呈现

`runJob` 和 `runWritebackJob` 都可在最后传入 `JobPresentation`。Qt 宿主在后台任务执行期间通过状态栏展示进度和取消入口。

- `runJob` 默认 `JobPresentation::StatusOnly`，用户可继续浏览和进行只读交互。需要忙碌遮罩的无回写任务可显式传入 `JobPresentation::BusyOverlay`，例如正式文件导出。
- `runWritebackJob` 默认 `JobPresentation::BusyOverlay`，额外显示忙碌遮罩并暂停业务工具栏和视口交互。需要持续交互的回写任务可显式传入 `JobPresentation::StatusOnly`，例如 `examples/ScalePreviewPlugin` 的缩放预览。

两种模式都持续占用模型直到任务收尾，期间拒绝模型修改和 undo/redo。执行线程由会话配置决定。

计算段 `report` 是进度心跳和取消检查，提交段只展示进度。提交开始前仍可取消，开始后完成提交。无心跳计算无法及时取消，`job->cancel()` 仅请求停止。退出取消、等待和清理由框架负责。

## 视口交互与示例

`onPick/onHover` 在渲染线程运行，可写交互状态和标注；GUI 使用 `requestRefresh()` 或 `deferRefresh(op)`，不直接修改。能力、结果和环境分别走声明、事件、上下文，不依赖 app 层；契约见 `InteractionState.h`、`InteractionContext.h`，生命周期与事件示例见 `examples/FeatureDemoPlugin`。

公共头文件变化后，使用匹配 SDK、工具链和依赖全量重建主程序及全部插件，确保 ABI 一致。构建、安装与加载验证见 [build.md](build.md)。
