#ifndef GEOMETRY_ACTOR_SELECT_OP_H
#define GEOMETRY_ACTOR_SELECT_OP_H
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include <vtkSmartPointer.h>

#include "Core.h"
#include "GeometryActor.h"

class GeometryActorSelectOp;
class IVtkTools_ShapePicker;
class IVtkTools_SubPolyDataFilter;
class vtkActor;
class vtkRenderer;

class GeometryActorSelectOpFactory {
    friend GeometryActorSelectOp;

public:
    GeometryActorSelectOpFactory();
    GeometryActorSelectOpFactory(std::weak_ptr<GeometryActor> geometry_actor);
    std::optional<GeometryActorSelectOp> lock();

private:
    std::weak_ptr<GeometryActor> geometry_actor_;
};

class GeometryActorSelectOp {
    friend GeometryActorSelectOpFactory;

public:
    GeometryActorSelectOp(std::shared_ptr<GeometryActor> geometry_actor);

    static int toleranceForMode(SelectMode m);

    IVtk_IdType getShapeId() const;
    void disableSelectionModes(IVtkTools_ShapePicker* picker) const;
    void enableSelectionMode(IVtkTools_ShapePicker* picker, SelectMode mode) const;

    std::optional<Index> resolvePickedSubshape(IVtkTools_ShapePicker* picker, IVtk_IdType shapeId,
        SelectMode mode, IVtk_IdType& out_sub_id) const;

    std::vector<std::pair<IVtk_IdType, Index>> resolvePickedSubshapes(
        IVtkTools_ShapePicker* picker, IVtk_IdType shapeId, SelectMode mode) const;

    /**
     * @brief 取几何顶点子形状的世界坐标
     * @param sub_id IVtk 子形状 id（由 SM_Vertex 模式拾取得到）
     * @return 顶点坐标；子形状无效或不是顶点时返回 std::nullopt
     */
    std::optional<std::array<double, 3>> vertexPoint(IVtk_IdType sub_id) const;

    bool resolvePickedSolid(IVtkTools_ShapePicker* picker, IVtk_IdType shapeId,
        GeomSolidId& out_solid_id, std::vector<IVtk_IdType>& out_face_sub_ids) const;

    /**
     * @brief 解析一个 shapeId 下全部命中子形状所属的 solid（穿透框选用）
     * @note 单击用 resolvePickedSolid 取首项；框选时同一 shapeId 可能包含多个实体，
     *       需取全部子形状并按 GeomSolidId 去重。去重在拓扑查询前先按 subId 做一次，
     *       避免同一拓扑面的多个三角面重复枚举实体面。
     * @return solid id → 该实体所有面的子形状 id（按 GeomSolidId 去重）
     */
    std::map<GeomSolidId, std::vector<IVtk_IdType>> resolvePickedSolids(
        IVtkTools_ShapePicker* picker, IVtk_IdType shapeId) const;

    /**
     * @brief 一组子形状 id → 所属实体（去重），纯逻辑便于确定性回归测试
     * @note 先按 subId 去重，再按 GeomSolidId 归并，保证每个实体只出现一次。
     */
    std::map<GeomSolidId, std::vector<IVtk_IdType>> resolveSolidIdsOfSubshapes(
        const std::set<IVtk_IdType>& sub_ids) const;

    vtkSmartPointer<IVtkTools_SubPolyDataFilter> buildHighlight(SelectMode mode);

    /**
     * @brief 渲染 cell id → IVtk 子形状 id（非穿透框选用）
     * @param picked_actor 与拾取时一致的 actor（面/体模式传 poly actor，边/顶点模式传 line actor）
     * @param cell_id 该 actor 所渲染 polydata 的 cell 下标
     * @return 子形状 id；cell 越界或缺少 SUBSHAPE_IDS 数组时返回 std::nullopt
     * @note 该数组由 OCC IVtk 写入（IVtkVTK_ShapeData::ARRNAME_SUBSHAPE_IDS），与渲染数据一一对应，因此无需另行建立映射。
     */
    std::optional<IVtk_IdType> subshapeIdOfCell(vtkActor& picked_actor, vtkIdType cell_id);

    /**
     * @brief 子形状 id → 几何元素 id（非穿透框选用）
     * @param sub_id IVtk 子形状 id
     * @param mode   当前选择模式，决定按面 / 边 / 顶点解析
     * @return 几何元素 id；该子形状不属于当前模式对应的类型时返回 std::nullopt
     */
    std::optional<Index> resolveSubshapeGeomId(IVtk_IdType sub_id, SelectMode mode) const;

    vtkActor& getPolyActor();
    vtkActor& getLineActor();
    bool isVisible() const;

private:
    std::shared_ptr<GeometryActor> geometry_actor_;
};
#endif // GEOMETRY_ACTOR_SELECT_OP_H
