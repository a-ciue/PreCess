#include "GeometrySelectManager.h"
#include "GeometryActorManagerSelectOp.h"
#include "GeometryActorSelectOp.h"
#include "GeometrySelectorHighlight.h"
#include "MeshAreaPick.h"
#include "Selection.h"

#include <IVtkTools_ShapePicker.hxx>
#include <NCollection_List.hxx>
#include <vtkCompositePolyDataMapper.h>
#include <vtkDataObject.h>
#include <vtkPartitionedDataSet.h>
#include <vtkRenderer.h>

#include <array>
#include <map>
#include <set>
#include <utility>
#include <vector>

GeometrySelectManager::GeometrySelectManager(vtkRenderer& renderer, vtkActor& highlight_actor, GeometryActorManagerSelectOp& op)
    : op_(&op)
    , renderer_(&renderer)
    , highlight_actor_(&highlight_actor)
{
    highlight_data_ = vtkSmartPointer<vtkPartitionedDataSet>::New();
    highlight_mapper_ = vtkSmartPointer<vtkCompositePolyDataMapper>::New();
    highlight_mapper_->SetInputDataObject(highlight_data_);

    picker_ = vtkSmartPointer<IVtkTools_ShapePicker>::New();
    picker_->SetRenderer(renderer_);
    picker_->SetAreaSelection(false);

    op_->observeShapePicker(picker_.Get());
}

void GeometrySelectManager::select(double posx, double posy, SelectOp op)
{
    if (this->select_mode_ == SelectMode::None)
        return;

    // 无已注册几何组件时不触碰 picker，避免空拾取崩溃
    if (!op_->hasRegisteredComponents())
        return;

    const int n = picker_->Pick(posx, posy, 0.0, renderer_);
    if (n <= 0) {
        if (op == SelectOp::Toggle)
            this->clearSelection();
        return;
    }

    const auto& pickedShapes = picker_->GetPickedShapesIds(false);
    if (pickedShapes.IsEmpty())
        return;

    const IVtk_IdType shapeId = pickedShapes.First();
    auto component_id = op_->getComponentIdByShapeId(shapeId);
    if (!component_id)
        return;

    auto select_op = op_->getSelectOp(*component_id);
    if (!select_op)
        return;

    auto* sel = getOrCreateSelector(*component_id);
    if (!sel)
        return;

    if (select_mode_ == SelectMode::GeometrySolid) {
        GeomSolidId solidId = kInvalidGeomSolidId;
        std::vector<IVtk_IdType> faceSubIds;
        if (select_op->resolvePickedSolid(picker_.Get(), shapeId, solidId, faceSubIds))
            static_cast<GeometrySolidSelectorHighlight*>(sel)->toggleSolid(solidId, faceSubIds, op);
    } else {
        IVtk_IdType subId = -1;
        auto geomId = select_op->resolvePickedSubshape(picker_.Get(), shapeId, select_mode_, subId);
        if (!geomId)
            return;
        switch (select_mode_) {
        case SelectMode::GeometryFace:
            static_cast<GeometryFaceSelectorHighlight*>(sel)->toggle(subId, *geomId, op);
            break;
        case SelectMode::GeometryEdge:
            static_cast<GeometryEdgeSelectorHighlight*>(sel)->toggle(subId, *geomId, op);
            break;
        case SelectMode::GeometryVertex:
            static_cast<GeometryVertexSelectorHighlight*>(sel)->toggle(subId, *geomId, op);
            break;
        }
    }
}

void GeometrySelectManager::selectAreaNonPenetrating(int xmin, int ymin, int xmax, int ymax, SelectOp op)
{
    const bool pick_lines = (select_mode_ == SelectMode::GeometryEdge || select_mode_ == SelectMode::GeometryVertex);

    std::vector<vtkActor*> targets;
    std::map<vtkProp*, Index> pick_prop_to_comp;
    for (Index comp_id : op_->getAllComponentIds()) {
        auto select_op = op_->getSelectOp(comp_id);
        if (!select_op || !select_op->isVisible())
            continue;
        vtkActor& poly = select_op->getPolyActor();
        if (pick_lines) {
            vtkActor& line = select_op->getLineActor();
            targets.push_back(&poly);
            targets.push_back(&line);
            pick_prop_to_comp[&line] = comp_id;
        } else {
            targets.push_back(&poly);
            pick_prop_to_comp[&poly] = comp_id;
        }
    }
    if (targets.empty())
        return;

    auto hits = area_pick::executeAreaPicks(renderer_, targets,
        xmin, ymin, xmax, ymax, vtkDataObject::FIELD_ASSOCIATION_CELLS);
    if (hits.empty())
        return;

    for (const auto& [actor_prop, cell_ids] : hits) {
        auto it = pick_prop_to_comp.find(actor_prop);
        if (it == pick_prop_to_comp.end() || cell_ids.empty())
            continue;
        const Index comp_id = it->second;

        auto select_op = op_->getSelectOp(comp_id);
        if (!select_op)
            continue;
        auto* picked = vtkActor::SafeDownCast(actor_prop);
        if (!picked)
            continue;

        auto* sel = getOrCreateSelector(comp_id);
        if (!sel)
            continue;

        if (select_mode_ == SelectMode::GeometrySolid) {
            std::set<IVtk_IdType> unique_sub_ids;
            for (vtkIdType cell_id : cell_ids) {
                auto subId = select_op->subshapeIdOfCell(*picked, cell_id);
                if (subId)
                    unique_sub_ids.insert(*subId);
            }
            auto solids = select_op->resolveSolidIdsOfSubshapes(unique_sub_ids);
            for (const auto& [solidId, faceSubIds] : solids)
                static_cast<GeometrySolidSelectorHighlight*>(sel)->toggleSolid(solidId, faceSubIds, op);
            continue;
        }

        std::map<IVtk_IdType, Index> picked_map;
        for (vtkIdType cell_id : cell_ids) {
            auto subId = select_op->subshapeIdOfCell(*picked, cell_id);
            if (!subId)
                continue;
            auto geomId = select_op->resolveSubshapeGeomId(*subId, select_mode_);
            if (!geomId)
                continue;
            picked_map.emplace(*subId, *geomId);
        }

        switch (select_mode_) {
        case SelectMode::GeometryFace:
            for (const auto& [subId, geomId] : picked_map)
                static_cast<GeometryFaceSelectorHighlight*>(sel)->toggle(subId, geomId, op);
            break;
        case SelectMode::GeometryEdge:
            for (const auto& [subId, geomId] : picked_map)
                static_cast<GeometryEdgeSelectorHighlight*>(sel)->toggle(subId, geomId, op);
            break;
        case SelectMode::GeometryVertex:
            for (const auto& [subId, geomId] : picked_map)
                static_cast<GeometryVertexSelectorHighlight*>(sel)->toggle(subId, geomId, op);
            break;
        default:
            break;
        }
    }
}

void GeometrySelectManager::selectArea(int xmin, int ymin, int xmax, int ymax, SelectOp op)
{
    if (this->select_mode_ == SelectMode::None)
        return;

    if (!op_->hasRegisteredComponents())
        return;

    if (!penetrating_) {
        selectAreaNonPenetrating(xmin, ymin, xmax, ymax, op);
        return;
    }

    picker_->SetAreaSelection(true);
    const int n = picker_->Pick(xmin, ymin, xmax, ymax, renderer_);
    picker_->SetAreaSelection(false);

    if (n <= 0)
        return;

    std::set<IVtk_IdType> unique_shape_ids;
    for (const IVtk_IdType shapeId : picker_->GetPickedShapesIds(true))
        unique_shape_ids.insert(shapeId);

    std::map<Index, std::map<IVtk_IdType, Index>> picked_by_component;
    std::map<Index, std::map<GeomSolidId, std::vector<IVtk_IdType>>> solids_by_component;

    for (const IVtk_IdType shapeId : unique_shape_ids) {
        auto component_id = op_->getComponentIdByShapeId(shapeId);
        if (!component_id)
            continue;

        auto select_op = op_->getSelectOp(*component_id);
        if (!select_op)
            continue;

        if (select_mode_ == SelectMode::GeometrySolid) {
            auto solids = select_op->resolvePickedSolids(picker_.Get(), shapeId);
            auto& dst = solids_by_component[*component_id];
            for (auto& [solidId, faceSubIds] : solids) {
                auto [it, inserted] = dst.emplace(solidId, std::move(faceSubIds));
                (void)inserted;
                (void)it;
            }
            continue;
        }

        auto& picked = picked_by_component[*component_id];
        for (const auto& [subId, geomId] :
            select_op->resolvePickedSubshapes(picker_.Get(), shapeId, select_mode_)) {
            picked.emplace(subId, geomId);
        }
    }

    for (const auto& [component_id, solids] : solids_by_component) {
        auto* sel = getOrCreateSelector(component_id);
        if (!sel)
            continue;
        for (const auto& [solidId, faceSubIds] : solids)
            static_cast<GeometrySolidSelectorHighlight*>(sel)->toggleSolid(solidId, faceSubIds, op);
    }

    for (const auto& [component_id, picked] : picked_by_component) {
        auto* sel = getOrCreateSelector(component_id);
        if (!sel)
            continue;
        switch (select_mode_) {
        case SelectMode::GeometryFace:
            for (const auto& [subId, geomId] : picked)
                static_cast<GeometryFaceSelectorHighlight*>(sel)->toggle(subId, geomId, op);
            break;
        case SelectMode::GeometryEdge:
            for (const auto& [subId, geomId] : picked)
                static_cast<GeometryEdgeSelectorHighlight*>(sel)->toggle(subId, geomId, op);
            break;
        case SelectMode::GeometryVertex:
            for (const auto& [subId, geomId] : picked)
                static_cast<GeometryVertexSelectorHighlight*>(sel)->toggle(subId, geomId, op);
            break;
        default:
            break;
        }
    }
}

void GeometrySelectManager::setPenetrating(bool enabled)
{
    penetrating_ = enabled;
}

void GeometrySelectManager::setSelectMode(SelectMode select_mode)
{
    this->select_mode_ = select_mode;
    this->clearSelection();

    op_->setShapePickerMode(select_mode);

    applyHighlightStyle(select_mode);
}

void GeometrySelectManager::applyHighlightStyle(SelectMode mode)
{
    switch (mode) {
    case SelectMode::GeometryFace:
        GeometryFaceSelectorHighlight::setupHighlightStyle(*highlight_actor_, *highlight_mapper_);
        break;
    case SelectMode::GeometryEdge:
        GeometryEdgeSelectorHighlight::setupHighlightStyle(*highlight_actor_, *highlight_mapper_);
        break;
    case SelectMode::GeometryVertex:
        GeometryVertexSelectorHighlight::setupHighlightStyle(*highlight_actor_, *highlight_mapper_);
        break;
    case SelectMode::GeometrySolid:
        GeometrySolidSelectorHighlight::setupHighlightStyle(*highlight_actor_, *highlight_mapper_);
        break;
    }
}

void GeometrySelectManager::clearSelection()
{
    this->component_selectors_.clear();
    highlight_data_->Initialize();
}

std::optional<std::pair<Index, std::array<double, 3>>> GeometrySelectManager::snapGeometryVertex(double posx, double posy)
{
    // 无已注册几何组件时不触碰 picker，避免空拾取崩溃
    if (!op_->hasRegisteredComponents())
        return std::nullopt;

    if (picker_->Pick(posx, posy, 0.0, renderer_) <= 0) {
        return std::nullopt;
    }
    const auto& picked_shapes = picker_->GetPickedShapesIds(false);
    if (picked_shapes.IsEmpty()) {
        return std::nullopt;
    }

    const IVtk_IdType shape_id = picked_shapes.First();
    auto component_id = op_->getComponentIdByShapeId(shape_id);
    auto select_op = component_id ? op_->getSelectOp(*component_id) : std::nullopt;
    if (!select_op) {
        return std::nullopt;
    }

    IVtk_IdType sub_id = -1;
    auto geom_id = select_op->resolvePickedSubshape(picker_.Get(), shape_id, SelectMode::GeometryVertex, sub_id);
    if (!geom_id) {
        return std::nullopt;
    }
    auto point = select_op->vertexPoint(sub_id);
    if (!point) {
        return std::nullopt;
    }
    return std::pair<Index, std::array<double, 3>> { *geom_id, *point };
}

void GeometrySelectManager::setHighlightVisible(bool visible)
{
    if (highlight_visible_ == visible)
        return;
    highlight_visible_ = visible;
    highlight_mapper_->SetInputDataObject(visible ? highlight_data_.Get() : nullptr);
}

void GeometrySelectManager::setHighlightVisible(Index component_id, bool visible)
{
    auto it = component_selectors_.find(component_id);
    if (it == component_selectors_.end())
        return;
    if (visible)
        it->second->enableHighlight();
    else
        it->second->disableHighlight();
}

std::unique_ptr<Selection> GeometrySelectManager::getSelection()
{
    auto result = std::make_unique<Selection>();

    for (auto& [comp_id, sel] : component_selectors_) {
        auto selection = sel->get();
        for (const auto& id : selection.ids)
            result->ids.push_back(id);
        if (selection.ids.size()) {
            result->component_id = comp_id;
            result->type = selection.type;
        }
    }

    return result;
}

GeometrySelectorHighlight* GeometrySelectManager::getOrCreateSelector(Index component_id)
{
    auto it = component_selectors_.find(component_id);
    if (it != component_selectors_.end())
        return it->second.get();

    auto select_op = op_->getSelectOp(component_id);
    if (!select_op)
        return nullptr;

    unsigned int pid = component_selectors_.size();
    std::unique_ptr<GeometrySelectorHighlight> sel;
    switch (select_mode_) {
    case SelectMode::GeometryFace:
        sel = std::make_unique<GeometryFaceSelectorHighlight>(*highlight_data_, pid, std::move(*select_op));
        break;
    case SelectMode::GeometryEdge:
        sel = std::make_unique<GeometryEdgeSelectorHighlight>(*highlight_data_, pid, std::move(*select_op));
        break;
    case SelectMode::GeometryVertex:
        sel = std::make_unique<GeometryVertexSelectorHighlight>(*highlight_data_, pid, std::move(*select_op));
        break;
    case SelectMode::GeometrySolid:
        sel = std::make_unique<GeometrySolidSelectorHighlight>(*highlight_data_, pid, std::move(*select_op));
        break;
    default:
        return nullptr;
    }

    auto* ptr = sel.get();
    component_selectors_[component_id] = std::move(sel);
    return ptr;
}
