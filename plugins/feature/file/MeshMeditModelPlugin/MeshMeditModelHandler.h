/**
 * @file MeshMeditModelHandler.h
 * @author 张家僮(htxz_6a6@163.com)
 */
#ifndef MESH_MEDIT_MODEL_HANDLER_H
#define MESH_MEDIT_MODEL_HANDLER_H
#include "Core.h"
#include "ComponentData.h"
#include <filesystem>
#include <optional>
#include <vector>

class ModelLayer;

class ModelData;

namespace systems::io {
namespace fs = std::filesystem;
/**
 * @brief .mesh 模型文件处理器
 */
class MeshMeditModelHandler {
public:
    MeshMeditModelHandler() = default;

    /**
     * @brief 读取模型文件，返回 ModelData 对象
     *
     * TODO: 由于 libmeshb7 库的实现要求，目前 path 必须是以 .mesh/.meshb 等特定拓展名结尾，以后可以考虑通过参数传递该信息，结合临时文件构造带对应拓展名文件给库作为输入。
     *
     * @param path 读入文件路径。
     * @return 读取到的模型对象
     */
    std::optional<ComponentDatas> readComponents(const fs::path& path);
    void writeComponents(const ModelLayer& mgr,
        const std::vector<Index>& component_ids,
        const fs::path& path);
};

}
#endif // !MESH_MEDIT_MODEL_HANDLER_H 