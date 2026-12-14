#ifndef MESH_SELECT_MANAGER_H
#define MESH_SELECT_MANAGER_H
#include "Core.h"
#include "Selection.h"
#include "SelectorHighlight.h"

#include <memory>
#include <unordered_map>
#include <vector>
#include <vtkSmartPointer.h>
#include <vtkType.h>

class vtkRenderer;
class vtkActor;
#ifdef __EMSCRIPTEN__
class vtkPointPicker;
#else
class vtkHardwarePicker;
#endif
class vtkCompositePolyDataMapper;
class vtkPartitionedDataSet;
class MeshActorManagerSelectOp;
class IMeshIdQuery;

//! @brief 网格顶点吸附结果（snapMeshVertex 返回值）
struct MeshVertexSnap {
    Index component_id { -1 };
    Index point_id { -1 }; //> 组件内局部点 id
    std::array<double, 3> world_pos {}; //> 数据集存储的精确坐标（同一顶点跨次拾取位级一致）
};

class MeshSelectManager {
public:
    MeshSelectManager(vtkRenderer& renderer, vtkActor& highlight_actor, MeshActorManagerSelectOp& op);

    void select(double posx, double posy, SelectOp op = SelectOp::Toggle);
    /**
     * @brief 矩形框选入口（Ctrl+左键拖拽）：框选永不清空，由各 selector 按 op
     *        （Append->并集 / Remove->差集 / Toggle->对称差）做集合运算；无命中也不清空。
     *        框选是否穿透由 setPenetrating() 控制（UI 开关）；单选恒为非穿透。
     */
    void selectArea(int xmin, int ymin, int xmax, int ymax, SelectOp op = SelectOp::Toggle);

    /**
     * @brief 设置框选是否穿透（穿透与非穿透并存，由 UI 开关决定走哪条）
     * @param enabled true  穿透：屏幕矩形反投影成一次视锥；候选按模式区分——
     *                      点直接遍历组件公共点表（查可选位图 + 视锥六面，含近远平面，可选内部节点）；
     *                      体直接对裁剪后体网格求交并经 vtkOriginalCellIds 还原（可选内部体单元）；
     *                      面/边只用显式面与独立边 actor 做视锥求交，不从体数据派生边面；
     *                false 非穿透：走硬件拾取，受深度遮挡只命中可见最前一层
     */
    void setPenetrating(bool enabled);

    void setSelectMode(SelectMode select_mode);
    /**
     * @brief 设置面选择的角度扩散参数，并同步到已创建的面选择器
     * @param enabled 是否启用按角度扩散
     * @param angle_deg 相邻面法向夹角阈值，单位为度
     */
    void setFaceSelectionByAngle(bool enabled, double angle_deg);
    //! @brief 吸附网格顶点：命中返回组件 id、局部点 id 与世界坐标；未命中返回 std::nullopt
    std::optional<MeshVertexSnap> snapMeshVertex(double posx, double posy);
    void clearSelection();
    /** @brief 清除指定组件的面或体选择，返回是否清理了对应选择器。 */
    bool clearElementSelection(Index component_id);
    void setMeshIdQuery(const IMeshIdQuery* id_query);
    std::unique_ptr<Selection> getSelection();
    /**
     * @brief 导出各组件保留的原始模型面 ID，包含已隐藏的选择
     *
     * 仅供面选择模式：FaceSelectorHighlight 在拾取时通过 PrecessFaceIds
     * 转换并保存原模型面 ID，裁剪或隐藏后的渲染下标不会外泄。
     * @return component_id → 原模型面 id 列表；非面选择模式返回空表
     */
    std::unordered_map<Index, std::vector<vtkIdType>> selectedFacesByComponent();
    /**
     * @brief 导出体选择：组件 id → 原始体 id；仅在体选择模式下有内容
     *
     * 返回值是 solid_data_ 的原始单元 id（该网格恒等映射，故等于其单元下标），
     * 与 MeshPipelineData::hideSolids 同一 ID 空间；体表面经
     * vtkGeometryFilter/vtkExtractGeometry 后仍以 vtkOriginalCellIds 保留该 id。
     */
    std::unordered_map<Index, std::vector<vtkIdType>> selectedSolidsByComponent();
    void setHighlightVisible(bool visible);
    void setHighlightVisible(Index component_id, bool visible);

private:
    std::unordered_map<vtkProp*, std::unordered_set<vtkIdType>> pickActorsInBatch(
        vtkPlanes* frustum, int xmin, int ymin, int xmax, int ymax);
    void pickComponentsInPlace(vtkPlanes* frustum, SelectOp op);
    SelectorHighlight* getOrCreateSelector(Index component_id);
    void applyHighlightStyle(SelectMode mode);

    MeshActorManagerSelectOp* op_;
    const IMeshIdQuery* id_query_ {};
    SelectMode select_mode_ { SelectMode::None };
    vtkRenderer* renderer_ { };
    vtkSmartPointer<vtkHardwarePicker> component_picker_;
#ifdef __EMSCRIPTEN__
    vtkSmartPointer<vtkPointPicker> vertex_picker_; //> GLES3/WebGL2 未实现 glPointSize，硬件点拾取不可用，用纯软件拾取的 vtkPointPicker
#else
    vtkSmartPointer<vtkHardwarePicker> vertex_picker_; //> 顶点吸附专用（SnapToMeshPoint，独立于组件拾取模式）
#endif

    vtkActor* highlight_actor_ { };
    vtkSmartPointer<vtkCompositePolyDataMapper> highlight_mapper_;
    vtkSmartPointer<vtkPartitionedDataSet> highlight_data_; //> 高亮部分的 Data
    bool highlight_visible_ { true };

    FaceSelectionSpreadOptions face_selection_spread_options_;
    bool penetrating_ { false }; //> 框选是否穿透（UI 开关；默认非穿透）
    std::unordered_map<Index, std::unique_ptr<SelectorHighlight>> component_selectors_; //> 每个 component 对应的选择器
};

#endif
