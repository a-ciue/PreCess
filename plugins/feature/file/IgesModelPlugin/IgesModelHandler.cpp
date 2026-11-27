/**
 * @file IgesModelHandler.cpp
 * @brief IGES 模型文件处理器实现
 * @author 范成通
 */
#include "IgesModelHandler.h"
#include "Core.h"
#include "ComponentData.h"
#include "GeometryData.h"
#include "IgesXdeComponentBuilder.h"
#include "ModelData.h"
#include "ModelLayer.h"

#include <BRep_Builder.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <IGESCAFControl_Reader.hxx>
#include <IGESControl_Writer.hxx>
#include <TDocStd_Document.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>
#include <XCAFApp_Application.hxx>
#include <spdlog/spdlog.h>

namespace systems::io {

/**
 * @brief 读取 IGES 文件
 */
std::optional<ComponentDatas> IgesModelHandler::readComponents(const fs::path& path)
{
    Handle(TDocStd_Document) doc;
    Handle(XCAFApp_Application)::DownCast(XCAFApp_Application::GetApplication())
        ->NewDocument("MDTV-XCAF", doc);

    IGESCAFControl_Reader reader;
    // 使用UTF-8编码字符串路径，配合C++17 std::filesystem处理中文路径
    IFSelect_ReturnStatus stat = reader.ReadFile(core::pathUtf8(path).c_str());
    if (stat != IFSelect_RetDone) {
        spdlog::error("Failed to read IGES file: {}", core::pathUtf8(path));
        return std::nullopt;
    }

    if (!reader.Transfer(doc)) {
        spdlog::error("Failed to transfer IGES file: {}", core::pathUtf8(path));
        return std::nullopt;
    }

    return IgesXdeComponentBuilder::buildComponents(*doc);
}

/**
 * @brief 写入 IGES 文件
 */
void IgesModelHandler::writeComponents(const ModelLayer& mgr,
    const std::vector<Index>& component_ids,
    const fs::path& path)
{
    if (component_ids.empty()) {
        spdlog::error("IgesModelHandler: writeComponents called with empty component_ids");
        return;
    }

    // 收集要导出的 shape
    std::vector<TopoDS_Shape> shapes;
    shapes.reserve(component_ids.size());

    for (Index cid : component_ids) {
        const ComponentData* comp = mgr.findComponent(cid);
        if (!comp) {
            spdlog::warn("IgesModelHandler: component {} not found, skip", cid);
            continue;
        }
        if (!comp->geometry || !comp->geometry->rootShape) {
            spdlog::warn("IgesModelHandler: component {} has no geometry(rootShape), skip", cid);
            continue;
        }
        // 重建拓扑并复用只读曲线曲面；几何 BRep 不携带原离散缓存。
        shapes.push_back(BRepBuilderAPI_Copy(*comp->geometry->rootShape, false, false).Shape());
    }

    if (shapes.empty()) {
        spdlog::error("IgesModelHandler: no geometry shapes to export for given components");
        return;
    }

    // 多组件：合并成一个 compound 写出（与 STEP 插件保持一致）
    TopoDS_Shape shape_to_write;
    if (shapes.size() == 1) {
        shape_to_write = shapes.front();
    } else {
        BRep_Builder builder;
        TopoDS_Compound compound;
        builder.MakeCompound(compound);
        for (const auto& s : shapes) {
            builder.Add(compound, s);
        }
        shape_to_write = compound;
    }

    IGESControl_Writer writer;

    Standard_Boolean transferStatus = writer.AddShape(shape_to_write);
    if (!transferStatus) {
        spdlog::error("IgesModelHandler: Failed when transferring shape(s) to IGES writer.");
        return;
    }

    writer.ComputeModel();

    // 写入文件，使用UTF-8编码字符串路径
    Standard_Boolean writeStatus = writer.Write(core::pathUtf8(path).c_str());
    if (!writeStatus) {
        spdlog::error("IgesModelHandler: Failed to write IGES file: {}", core::pathUtf8(path));
        return;
    }

    spdlog::info("IgesModelHandler: Successfully wrote IGES file: {}", core::pathUtf8(path));
}

} // namespace systems::io
