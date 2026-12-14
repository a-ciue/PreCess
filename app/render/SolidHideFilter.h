#pragma once

/**
 * @file SolidHideFilter.h
 * @brief 类型保真的 vtkUnstructuredGrid 整单元移除过滤器（右键隐藏体功能使用）
 *
 * 通用整单元移除过滤器在复制单元属性时存在把整型数组（含拾取身份数组
 * vtkOriginalCellIds，vtkIdTypeArray）提升为 vtkFloatArray 的风险，导致下游
 * vtkIdTypeArray::SafeDownCast 失败、拾取 id 映射错乱。本过滤器改用
 * vtkDataSetAttributes::CopyAllocate(COPYTUPLE)+CopyData 复制单元属性，输出
 * 保持每个数组的原始数据类型。
 *
 * 点集不做压缩重排：输出与输入共享同一份点坐标与点属性（与面/边/体数据共享
 * 组件点集的既有模式一致），仅重建单元连通性；多面体（VTK_POLYHEDRON）的面
 * 拓扑经 vtkGenericCell 的 GetFace/GetPointIds 原样保留。
 *
 * 前置条件：输入必须由 createSolidGrid 构造（点集、连通性、多面体 faces 与
 * faceLocations 由同一次 SetPolyhedralCells 成对提供；单元下标与原始体 ID 恒等，
 * 即 vtkOriginalCellIds[i] == i）。本过滤器不做输入残缺或 ID 空间错配的容错；
 * ID 错配不会抛异常，会静默隐藏错位单元。
 */

#include <vtkIdTypeArray.h>
#include <vtkUnstructuredGridAlgorithm.h>

class SolidHideFilter : public vtkUnstructuredGridAlgorithm {
public:
    static SolidHideFilter* New();
    vtkTypeMacro(SolidHideFilter, vtkUnstructuredGridAlgorithm);
    void PrintSelf(ostream& os, vtkIndent indent) override;

    //! @brief 待移除单元的 id 数组，按输入网格的单元下标解释（无需排序）；nullptr/空数组表示不移除。
    //!        调用方保证“原始体 ID == 输入单元下标”（输入满足 vtkOriginalCellIds[i] == i）；
    //!        本过滤器不读取 vtkOriginalCellIds，只按位置索引。
    void SetHiddenCellIds(vtkIdTypeArray* ids);
    vtkGetObjectMacro(HiddenCellIds, vtkIdTypeArray);

protected:
    SolidHideFilter();
    ~SolidHideFilter() override;

    int RequestData(vtkInformation*, vtkInformationVector**, vtkInformationVector*) override;

private:
    SolidHideFilter(const SolidHideFilter&) = delete;
    void operator=(const SolidHideFilter&) = delete;

    vtkIdTypeArray* HiddenCellIds {};
};
