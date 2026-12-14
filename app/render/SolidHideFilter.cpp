#include "SolidHideFilter.h"

#include <spdlog/spdlog.h>
#include <vtkCellArray.h>
#include <vtkCellData.h>
#include <vtkCellType.h>
#include <vtkDataSetAttributes.h>
#include <vtkGenericCell.h>
#include <vtkIdList.h>
#include <vtkInformation.h>
#include <vtkInformationVector.h>
#include <vtkObjectFactory.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkSmartPointer.h>
#include <vtkUnstructuredGrid.h>
#include <vtkUnsignedCharArray.h>

#include <cstddef>
#include <vector>

vtkStandardNewMacro(SolidHideFilter);
vtkCxxSetObjectMacro(SolidHideFilter, HiddenCellIds, vtkIdTypeArray);

SolidHideFilter::SolidHideFilter() = default;

SolidHideFilter::~SolidHideFilter()
{
    this->SetHiddenCellIds(nullptr);
}

void SolidHideFilter::PrintSelf(ostream& os, vtkIndent indent)
{
    this->Superclass::PrintSelf(os, indent);
    os << indent << "HiddenCellIds: "
       << (this->HiddenCellIds ? this->HiddenCellIds->GetNumberOfValues() : 0) << "\n";
}

namespace {

//! @brief 用新对象包裹输入数据集的连通性包装，使输出拥有独立 MTime。
//! 空隐藏集透传时若直接共享 cell array 对象，隐藏→显示切换后下游可能因
//! MTime 未变化而复用旧缓存（与 FaceHideFilter 同源的拾取缓存问题）。
//! @return 包装后的连通性；cells 为空时返回 nullptr。
vtkSmartPointer<vtkCellArray> wrapCells(vtkCellArray* cells)
{
    if (!cells)
        return nullptr;
    auto wrapped = vtkSmartPointer<vtkCellArray>::New();
    wrapped->ShallowCopy(cells);
    return wrapped;
}

//! @brief 透传完整输入数据：共享点坐标与点属性，连通性另建包装以保证独立 MTime。
//! 输入必须来自 createSolidGrid：点集、连通性与多面体面/面位置数组均由
//! SetPolyhedralCells 成对安装，这里不再重复判空。
void emitPassthrough(vtkUnstructuredGrid* output, vtkUnstructuredGrid* input)
{
    output->SetPoints(input->GetPoints());
    output->GetPointData()->ShallowCopy(input->GetPointData());
    output->GetCellData()->ShallowCopy(input->GetCellData());
    // 与单元无关的整体元数据，直接浅拷贝即可，无需逐 tuple 复制。
    output->GetFieldData()->ShallowCopy(input->GetFieldData());

    output->SetPolyhedralCells(input->GetCellTypes(), wrapCells(input->GetCells()),
        wrapCells(input->GetPolyhedronFaceLocations()), wrapCells(input->GetPolyhedronFaces()));
}

} // namespace

int SolidHideFilter::RequestData(
    vtkInformation*,
    vtkInformationVector** input_vector,
    vtkInformationVector* output_vector)
{
    auto* input = vtkUnstructuredGrid::GetData(input_vector[0]);
    auto* output = vtkUnstructuredGrid::GetData(output_vector);
    if (!input || !output) {
        spdlog::error("SolidHideFilter::RequestData 输入或输出数据为空：输入有效={}，输出有效={}",
            input != nullptr, output != nullptr);
        return 0;
    }

    const vtkIdType cell_count = input->GetNumberOfCells();

    // 空隐藏集、全部越界 id 与零单元输入都在下方统一退化为透传。
    const vtkIdType hidden_count = this->HiddenCellIds ? this->HiddenCellIds->GetNumberOfValues() : 0;

    // 标记待移除单元，越界 id 忽略。hidden id 按单元格下标解释——调用方保证其等于
    // 原始体 ID（输入恒等映射），本过滤器不查 vtkOriginalCellIds。
    std::vector<char> removed(static_cast<size_t>(cell_count), 0);
    vtkIdType hidden_valid_count = 0;
    for (vtkIdType i = 0; i < hidden_count; ++i) {
        const vtkIdType id = this->HiddenCellIds->GetValue(i);
        if (id >= 0 && id < cell_count) {
            if (!removed[static_cast<size_t>(id)])
                ++hidden_valid_count;
            removed[static_cast<size_t>(id)] = 1;
        }
    }
    if (hidden_valid_count == 0) {
        // 没有任何有效隐藏 id：退化为透传，避免留下与输入重复的完整重建。
        emitPassthrough(output, input);
        return 1;
    }

    // kept_count 为真实保留单元数；全部隐藏时得到空输出。
    const vtkIdType kept_count = cell_count - hidden_valid_count;

    // 点集不压缩：输出共享输入点坐标与点属性，仅重建单元连通性。
    // 未被保留单元引用的点仍留在输出中，下游 vtkGeometryFilter/vtkExtractEdges 只读不写。
    output->SetPoints(input->GetPoints());
    output->GetPointData()->ShallowCopy(input->GetPointData());
    // 与单元无关的整体元数据，直接浅拷贝即可，无需逐 tuple 复制。
    output->GetFieldData()->ShallowCopy(input->GetFieldData());

    // COPYTUPLE 只做整元组拷贝，输出数组按输入数组同类型创建（整型不提升为浮点）。
    vtkCellData* in_cell_data = input->GetCellData();
    vtkCellData* out_cell_data = output->GetCellData();
    out_cell_data->CopyAllocate(in_cell_data, kept_count, 0, vtkDataSetAttributes::COPYTUPLE);

    // 多面体单元只写连通性会丢掉面拓扑，必须同时重建 faces 与 faceLocations，
    // 因此先按保留单元重建三套数组，最后一次性交给 SetCells/SetPolyhedralCells。
    vtkNew<vtkUnsignedCharArray> out_types;
    vtkNew<vtkCellArray> out_cells;
    vtkNew<vtkCellArray> out_faces;
    vtkNew<vtkCellArray> out_face_locations;
    vtkNew<vtkGenericCell> cell;
    vtkNew<vtkIdList> face_ids;
    // faceLocations 只服务 SetPolyhedralCells，输入不含多面体时整列无需构建。
    vtkCellArray* in_polyhedron_faces = input->GetPolyhedronFaces();
    const bool input_has_polyhedra = in_polyhedron_faces && in_polyhedron_faces->GetNumberOfCells() > 0;
    bool has_polyhedra = false;
    vtkIdType out_cell_id = 0;
    for (vtkIdType cell_id = 0; cell_id < cell_count; ++cell_id) {
        if (removed[static_cast<size_t>(cell_id)])
            continue;
        const int type = input->GetCellType(cell_id);
        if (type == VTK_POLYHEDRON) {
            has_polyhedra = true;
            input->GetCell(cell_id, cell);
            out_cells->InsertNextCell(cell->GetPointIds());
            // 每个面的点 id 追加到 faces，并记录本单元拥有的新面 id。
            face_ids->Initialize();
            const vtkIdType face_count = cell->GetNumberOfFaces();
            for (vtkIdType face = 0; face < face_count; ++face) {
                out_faces->InsertNextCell(cell->GetFace(face)->GetPointIds());
                face_ids->InsertNextId(out_faces->GetNumberOfCells() - 1);
            }
            out_face_locations->InsertNextCell(face_ids);
        } else {
            // 普通单元同样用 vtkGenericCell 取扁平点 id，避免 GetFaceStream 在不同
            // VTK 版本或单元类型下返回面流格式的歧义。
            input->GetCell(cell_id, cell);
            out_cells->InsertNextCell(cell->GetPointIds());
            // faceLocations 按单元索引，普通单元一律用空条目占位，
            // 保证多面体单元的面 id 列表与单元下标对齐；无多面体时跳过以免无用分配。
            if (input_has_polyhedra)
                out_face_locations->InsertNextCell(0, nullptr);
        }
        out_types->InsertNextValue(static_cast<unsigned char>(type));
        out_cell_data->CopyData(in_cell_data, cell_id, out_cell_id);
        ++out_cell_id;
    }

    if (has_polyhedra)
        output->SetPolyhedralCells(out_types, out_cells, out_face_locations, out_faces);
    else
        output->SetCells(out_types, out_cells);

    return 1;
}
