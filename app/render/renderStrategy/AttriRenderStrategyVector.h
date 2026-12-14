#pragma once
#include "IAttributeRenderStrategy.h"
#include "AttributeOperator.h"
#include <array>
class AttriRenderStrategyVector : public IAttributeRenderStrategy {
public:
    void render(
        AttributeOperator op,
        const std::string& attr_name,
        std::map<std::string, std::any> args) override;

    /** @brief 根据最新可见单元刷新箭头输入，保留箭头参数。 */
    void refreshInput(AttributeOperator op);

private:
    /** @brief 为有效的向量属性安装箭头过滤器与绘制样式。 */
    void createGlyph3D(AttributeOperator& op, const std::array<double, 3>& color, double scale);
    std::string attribute_;
    ElementType domain_ { ElementType::VERTEX };
};