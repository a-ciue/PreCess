/**
 * @file IgesXdeComponentBuilder.h
 * @brief IGES XDE 组件构建器
 * @author 范成通
 */
#pragma once
#include "ComponentData.h"
#include <optional>

class TDocStd_Document;

namespace systems::io {

class IgesXdeComponentBuilder {
public:
    static std::optional<ComponentDatas> buildComponents(TDocStd_Document& doc);
};

}