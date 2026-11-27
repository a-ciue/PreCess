#pragma once
#include "ComponentData.h"
#include <optional>

class TDocStd_Document;

namespace systems::io {

class StepXdeComponentBuilder {
public:
    static std::optional<ComponentDatas> buildComponents(TDocStd_Document& doc);
};
}