/**
 * @file MeshPipelineData.h
 * @brief GUI 线程持有的网格基础数据、面/体隐藏及裁剪管线。
 */
#pragma once

#include "Core.h"
#include "renderStrategy/AttributeCommon.h"
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <vtkSmartPointer.h>
#include <vtkType.h>

struct MeshData;
class vtkPlane;
class vtkPolyData;
class vtkUnstructuredGrid;

/** @brief 跨线程传递的裁剪参数，不共享可变 vtkPlane。 */
struct MeshClipPlane {
    bool enabled { false };
    std::array<double, 3> origin { };
    std::array<double, 3> normal { 1.0, 0.0, 0.0 };
};

/** @brief 当前组件采用的标量显示配置，不包含界面联动和历史偏好。 */
struct ScalarDisplayConfig {
    std::string attribute;
    std::optional<std::array<double, 2>> mapping;
    std::optional<std::array<double, 2>> display;
};

/**
 * @brief 已完成计算的网格快照；发布后不再改写，数组由源数据或 VTK 自持。
 *
 * 数据集包装在接收侧另建，底层数组只读共享；源网格同时保活诊断、属性用的视图。
 */
struct MeshDataSnapshot {
    std::uint64_t generation { };
    std::uint64_t revision { };
    /** @brief 本次生成快照时是否重建可见网格输出；缓存重放不依据此标记。 */
    bool mesh_outputs_rebuilt { false };
    bool visible { true };
    /** @brief 全场景元素隔离时，只绘制并拾取保留单元。 */
    bool elements_isolated { false }; // TODO：绘制和拾取改为依据最终显隐后，与管线中的隔离标记一并移除。
    MeshClipPlane clip;
    std::optional<ScalarDisplayConfig> scalar_config;
    std::shared_ptr<const MeshData> source;
    std::shared_ptr<const MeshDataVtk> model_data;
    vtkSmartPointer<vtkPolyData> original_faces;
    vtkSmartPointer<vtkPolyData> original_edges;
    vtkSmartPointer<vtkUnstructuredGrid> original_solids;
    vtkSmartPointer<vtkPolyData> visible_faces;
    vtkSmartPointer<vtkPolyData> visible_edges;
    vtkSmartPointer<vtkPolyData> solid_surface;
    vtkSmartPointer<vtkPolyData> solid_internal_edges;
    vtkSmartPointer<vtkUnstructuredGrid> clipped_solids;
    std::shared_ptr<const std::vector<unsigned char>> selectable_points;
};

/** @brief 在创建线程串行修改网格数据，主动计算后向渲染端发布轻量快照。 */
class MeshPipelineData {
public:
    /** @brief 绑定创建线程，所有后续计算也必须在该线程执行。 */
    MeshPipelineData();
    ~MeshPipelineData();

    /** @brief 捕获自持的原始网格并重置旧面隐藏，保留整体开关与裁剪参数。 */
    void loadModelData(const MeshDataVtk& data);
    /** @brief 更新整体网格开关，不改变隐藏集合。 */
    void setVisibility(bool visible);
    /** @brief 查询数据侧整体网格开关。 */
    bool isVisibilityEnabled() const { return visible_; }
    /** @brief 查询数据侧整体网格开关，供单线程调用者使用。 */
    bool isVisible() const { return visible_; }
    /** @brief 隐藏有效的原始面 ID，累积并去重。 */
    void hideFaces(const std::vector<vtkIdType>& face_ids);
    /** @brief 恢复指定原始面；整体关闭时仅显示指定面。 */
    void showFaces(const std::vector<vtkIdType>& face_ids);
    /** @brief 仅保留指定原始面，不改变同组件其他渲染对象的样式。 */
    void isolateFaces(const std::vector<vtkIdType>& face_ids);
    /** @brief 恢复全部人工隐藏面并结束面隔离。 */
    void showAllFaces();
    /** @brief 隐藏有效的原始体 ID，累积并去重；与面隐藏状态相互独立。
     *  “有效”指 0 <= id < solid_data_ 单元数；因该网格位置下标与原始体 ID 恒等，
     *  越界 id 被静默忽略。调用方必须传原始体 ID，不能传渲染后下标。 */
    void hideSolids(const std::vector<vtkIdType>& solid_ids);
    /** @brief 仅保留指定原始体，隐藏其余所有体；与面隔离相互独立。
     *  隐藏集为“全部单元下标 − 传入 id”；传入 id 全部越界时结果为隐藏全部体。 */
    void isolateSolids(const std::vector<vtkIdType>& solid_ids);
    /** @brief 恢复全部人工隐藏体，不影响面隐藏状态。 */
    void showAllSolids();
    /** @brief 只保留指定面和体，并停用隔离范围内的独立边及附属绘制。 */
    void isolateElements(const std::vector<vtkIdType>& face_ids, const std::vector<vtkIdType>& solid_ids);
    /** @brief 恢复面、体和独立边的正常绘制，保留裁剪与属性范围。 */
    void restoreElements();
    /** @brief 复制调用线程中的裁剪平面参数，nullptr 表示停用。 */
    void setClipPlane(vtkPlane* plane);
    /** @brief 应用来自渲染控件的裁剪值快照。 */
    void setClipPlane(const MeshClipPlane& plane);
    /** @brief 查询完整单值属性的有限值域，缓存不受隐藏和裁剪影响。 */
    std::optional<std::array<double, 2>> scalarRange(const std::string& attribute);
    /** @brief 校验并保存完整显示配置，空值取消着色和筛选；无效参数不改变当前结果。 */
    void setScalarConfig(std::optional<ScalarDisplayConfig> config);
    /** @brief 按需生成可见网格输出，发布带重建标记和递增版本的快照。 */
    std::shared_ptr<const MeshDataSnapshot> createSnapshot();
    /** @brief 返回原始网格代次，用于丢弃旧选择消息。 */
    std::uint64_t generation() const { return generation_; }

private:
    /** @brief 防止 GUI 管线意外被渲染线程调用。 */
    void assertOwnerThread() const;
    /** @brief 重建独立的计算实例，旧快照所引用的输出不再被修改。 */
    void rebuildOutputs();
    /** @brief 按共用优先级读取首先命中的原始数组及实体域。 */
    ScalarAttribute scalarValues(const std::string& attribute) const;

    std::thread::id owner_thread_;
    std::shared_ptr<const MeshData> source_;
    std::shared_ptr<const MeshDataVtk> model_data_;
    vtkSmartPointer<vtkPolyData> face_data_;
    vtkSmartPointer<vtkPolyData> edge_data_;
    vtkSmartPointer<vtkUnstructuredGrid> solid_data_;
    std::shared_ptr<MeshDataSnapshot> prepared_;
    std::vector<vtkIdType> hidden_face_ids_;
    std::vector<vtkIdType> hidden_solid_ids_; //> 原始体 ID；因 solid_data_ 恒等，等同单元下标
    /** @brief 未裁剪的可见体缓存。体隐藏变化或网格重载时清空。 */
    // TODO：持久化体范围提取和隐藏过滤器，隐藏集合变化时换入新 ID 数组。裁剪复用前两段输出，继续通过 publishSolids() 发布。
    vtkSmartPointer<vtkUnstructuredGrid> visible_solids_cache_;
    MeshClipPlane clip_;
    // 值域缓存属于本次源数据；筛选仅保存条件，不修改原始属性和连通性。
    std::map<std::string, std::optional<std::array<double, 2>>> scalar_ranges_;
    std::optional<ScalarDisplayConfig> scalar_config_;
    bool visible_ { true };
    bool elements_isolated_ { false }; // TODO：隐藏和隔离统一写入最终显隐，独立边、箭头、诊断和线框按显隐输出后移除。
    bool dirty_ { true };
    std::uint64_t generation_ { };
    std::uint64_t revision_ { };
};
