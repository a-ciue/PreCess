#include "MeshAreaPick.h"
#include "CoincidentTopology.h"
#include "MeshActorSelectOp.h"
#include "SelectorHighlight.h"

#include <unordered_set>

#include <vtkActor.h>
#include <vtkCellData.h>
#include <vtkDataObject.h>
#include <vtkDataSet.h>
#include <vtkExtractSelection.h>
#include <vtkGeometryFilter.h>
#include <vtkHardwarePicker.h>
#include <vtkIdTypeArray.h>
#include <vtkMapper.h>
#include <vtkPartitionedDataSet.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>

#include <spdlog/spdlog.h>

namespace {
void _cancel_highlight(vtkIdTypeArray* selected_ids)
{
    selected_ids->SetNumberOfValues(0);
    selected_ids->Modified();
}

vtkIdType _is_selected(vtkIdType new_solid, const vtkIdTypeArray& selected_ids_)
{
    vtkIdTypeArray& selected_ids = const_cast<vtkIdTypeArray&>(selected_ids_);
    vtkIdType id_idx = selected_ids.LookupTypedValue(new_solid);
    return id_idx;
}
}

SolidSelectorHighlight::SolidSelectorHighlight(vtkRenderer& renderer, vtkPartitionedDataSet& highlight_data,
    unsigned int partition_id, MeshActorSelectOp select_op)
    : renderer_(&renderer)
    , select_op_(std::move(select_op))
    , highlight_data_(&highlight_data)
    , partition_id_(partition_id)
{
    this->selected_ids_->SetName("vtkOriginalCellIds");
    this->selected_ids_->SetNumberOfComponents(1);
    this->selected_ids_->SetNumberOfValues(0);

    extract_filter_ = select_op_.extractSolid(selected_ids_);
    geom_filter_->SetInputConnection(extract_filter_->GetOutputPort());
    geom_filter_->Update();
    highlight_data_->SetPartition(partition_id_, geom_filter_->GetOutput());
}

SolidSelectorHighlight::~SolidSelectorHighlight()
{
    highlight_data_->SetPartition(partition_id_, nullptr);
}

SelectionVtk SolidSelectorHighlight::get()
{
    SelectionVtk back_selection;
    back_selection.type = ElementEnum::Solid;
    for (vtkIdType i = 0; i < selected_ids_->GetNumberOfValues(); ++i) {
        back_selection.ids.push_back(selected_ids_->GetValue(i));
    }
    return back_selection;
}

void SolidSelectorHighlight::clear()
{
    _cancel_highlight(this->selected_ids_);
    disableHighlight();
}

void SolidSelectorHighlight::disableHighlight()
{
    highlight_data_->SetPartition(partition_id_, nullptr);
    highlight_data_->Modified();
}

void SolidSelectorHighlight::enableHighlight()
{
    if (selected_ids_->GetNumberOfValues() == 0) {
        disableHighlight();
        return;
    }
    geom_filter_->Update();
    highlight_data_->SetPartition(partition_id_, geom_filter_->GetOutput());
    highlight_data_->Modified();
}

void SolidSelectorHighlight::select(double posx, double posy)
{
    // 兼容路径：自行构建 picker 并拾取；生产路径由 MeshSelectManager 预拾后调下方的 picker 重载。
    vtkNew<vtkHardwarePicker> picker;
    picker->PickFromListOn();
    picker->AddPickList(&select_op_.getSolidActor());
    picker->Pick(posx, posy, 0, renderer_);

    select(posx, posy, picker.GetPointer(), picker->GetActor(),
        picker->GetCellId(), picker->GetPointId(), SelectOp::Toggle);
}

void SolidSelectorHighlight::select(double posx, double posy,
    vtkHardwarePicker* picker, vtkActor* picked_actor,
    vtkIdType picked_cell_id, vtkIdType /*picked_point_id*/, SelectOp op)
{
    // 边和体都有 vtkOriginalCellIds，先确认 actor，再检查局部和原始下标。
    auto* picked_data = picked_actor == &select_op_.getSolidActor() && picker ? picker->GetDataSet() : nullptr;
    auto* ids = picked_data
        ? vtkIdTypeArray::SafeDownCast(picked_data->GetCellData()->GetArray("vtkOriginalCellIds")) : nullptr;
    const auto selected_solid_id = ids && picked_cell_id >= 0 && picked_cell_id < ids->GetNumberOfValues()
        ? ids->GetValue(picked_cell_id) : vtkIdType { -1 };
    if (selected_solid_id < 0 || selected_solid_id >= select_op_.getOriginalSolidCount()) {
        if (op == SelectOp::Toggle)
            clear();
        return;
    }

    // 检查该体是否已经被选中
    vtkIdType id_idx = _is_selected(selected_solid_id, *this->selected_ids_);
    // 按 op 决定单个体选中语义：Append 仅加入；Remove 仅剔除；Toggle 翻转（保持原点击切换语义）
    switch (op) {
    case SelectOp::Append:
        if (id_idx < 0) {
            selected_ids_->InsertNextValue(selected_solid_id);
            selected_ids_->ClearLookup();
            spdlog::debug("SolidSelectorHighlight::select: point {} selected.", selected_solid_id);
        }
        break;
    case SelectOp::Remove:
        if (id_idx >= 0) {
            selected_ids_->RemoveTuple(id_idx);
            spdlog::debug("SolidSelectorHighlight::select: point {} canceled.", selected_solid_id);
        }
        break;
    case SelectOp::Toggle:
        if (id_idx >= 0) {
            selected_ids_->RemoveTuple(id_idx);
            spdlog::debug("SolidSelectorHighlight::select: point {} canceled.", selected_solid_id);
        } else {
            selected_ids_->InsertNextValue(selected_solid_id);
            selected_ids_->ClearLookup(); // 清除查找缓存，确保下一次查找正确
            spdlog::debug("SolidSelectorHighlight::select: point {} selected.", selected_solid_id);
        }
        break;
    }
    this->selected_ids_->Modified();
    enableHighlight();
}

void SolidSelectorHighlight::setupHighlightStyle(vtkActor& actor, vtkMapper& mapper)
{
    mapper.SetRelativeCoincidentTopologyPolygonOffsetParameters(0, highlight::SOLID_UNITS);

    actor.SetMapper(&mapper);
    vtkNew<vtkProperty> prop;
    prop->SetColor(1.0, 1.0, 0.0); // 黄色高亮
    prop->EdgeVisibilityOn();
    prop->SetEdgeColor(1.0, 0.0, 0.0); // 红色边框
    prop->SetLineWidth(2.0);
    actor.SetProperty(prop);
}

void SolidSelectorHighlight::selectArea(
    const std::unordered_map<vtkProp*, std::unordered_set<vtkIdType>>& hits,
    int /*xmin*/, int /*ymin*/, int /*xmax*/, int /*ymax*/, SelectOp op, vtkPlanes* /*frustum*/)
{
    // 反查 render cell id -> 原 solid id（去重），再按 op 做集合运算（见下方 switch）
    std::unordered_set<vtkIdType> to_add;

    // 普通框选以体 Actor 实际绘制的数据为准，含原始内部线框。
    auto it = hits.find(&select_op_.getSolidActor());
    if (it != hits.end() && !it->second.empty()) {
        const auto& picked = it->second;
        spdlog::debug("[SolidArea] surface picked.size()={}", picked.size());

        // 反查：solid_actor mapper 输入 poly data 上挂的 vtkOriginalCellIds 跟着
        // solid_filter_(可能含 clip)透传，索引是 render cell 下标
        auto* target = vtkActor::SafeDownCast(&select_op_.getSolidActor());
        auto* mapper = vtkPolyDataMapper::SafeDownCast(target->GetMapper());
        vtkPolyData* poly = mapper ? mapper->GetInput() : nullptr;
        auto* orig_cell_ids = poly
            ? vtkIdTypeArray::SafeDownCast(poly->GetCellData()->GetArray("vtkOriginalCellIds"))
            : nullptr;
        if (orig_cell_ids) {
            const auto solid_count = select_op_.getOriginalSolidCount();
            for (vtkIdType cid : picked) {
                if (cid >= 0 && cid < orig_cell_ids->GetNumberOfValues()) {
                    const auto orig = orig_cell_ids->GetValue(cid);
                    if (orig >= 0 && orig < solid_count)
                        to_add.insert(orig);
                }
            }
        }
    }

    applySolidSelection(to_add, op);
}

void SolidSelectorHighlight::selectPenetratingSolids(
    vtkDataSet* clipped_vol, const std::unordered_set<vtkIdType>& cell_indices, SelectOp op)
{
    // 穿透选体：MeshAreaPick 返回的 cell_indices 是 clipped_vol 的输入 cell 下标，此处用该网格自带的 vtkOriginalCellIds 做第二层还原，得到原始 solid id。
    spdlog::debug("[SolidPenetrating] cell_indices.size()={}", cell_indices.size());
    auto* orig = clipped_vol ? vtkIdTypeArray::SafeDownCast(
        clipped_vol->GetCellData()->GetArray("vtkOriginalCellIds")) : nullptr;
    std::unordered_set<vtkIdType> to_add;
    if (orig) {
        for (vtkIdType c : cell_indices) {
            if (c >= 0 && c < orig->GetNumberOfTuples()) {
                const vtkIdType o = orig->GetValue(c);
                if (o >= 0)
                    to_add.insert(o);
            }
        }
    }
    applySolidSelection(to_add, op);
}

void SolidSelectorHighlight::applySolidSelection(
    const std::unordered_set<vtkIdType>& to_add, SelectOp op)
{
    if (to_add.empty())
        return;
    // 按 op 对命中的体做集合运算：Append->并集；Remove->差集；Toggle->对称差。
    std::unordered_set<vtkIdType> cur;
    for (vtkIdType i = 0; i < selected_ids_->GetNumberOfValues(); ++i)
        cur.insert(selected_ids_->GetValue(i));
    std::unordered_set<vtkIdType> result;
    switch (op) {
    case SelectOp::Append:
        result = cur;
        result.insert(to_add.begin(), to_add.end());
        break;
    case SelectOp::Remove:
        for (auto id : cur)
            if (to_add.find(id) == to_add.end())
                result.insert(id);
        break;
    case SelectOp::Toggle:
        for (auto id : cur)
            if (to_add.find(id) == to_add.end())
                result.insert(id);
        for (auto id : to_add)
            if (cur.find(id) == cur.end())
                result.insert(id);
        break;
    }
    selected_ids_->SetNumberOfValues(0);
    selected_ids_->ClearLookup();
    for (vtkIdType orig : result)
        selected_ids_->InsertNextValue(orig);
    selected_ids_->Modified();
    enableHighlight();
}
