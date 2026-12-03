/**
 * @file NastranImportHandler.h
 * @brief Nastran 网格导入 Feature。
 */
#pragma once
#include "ComponentData.h"
#include "FeatureHandler.h"
#include "MeshData.h"
#include "ModelFileFeatures.h"
#include "NastranReader.h"

#include <optional>

namespace systems::feature {
class NastranImportHandler final : public FeatureHandler {
public:
    void setup(FeatureRegistrar& registrar, FeatureContext&) override
    {
        file::setupImport(registrar, { "nas", "bdf" });
    }

    std::any execute(FeatureContext& context) override
    {
        return file::importModels(context, "导入 Nastran 网格",
            [](const std::filesystem::path& path, const job::ProgressFn& report) -> std::optional<ComponentDatas> {
                auto component = std::make_unique<ComponentData>();
                component->name = "网格";
                component->mesh = io::readNastranMesh(path, report);

                ComponentDatas components;
                components.push_back(std::move(component));
                return components;
            });
    }
};
}
