#include "AttriRenderStrategyVector.h"
#include <vtkActor.h>
#include <vtkAlgorithmOutput.h>
#include <vtkArrowSource.h>
#include <vtkCellData.h>
#include <vtkDataArray.h>
#include <vtkGlyph3D.h>
#include <vtkPointData.h>
#include <vtkPolyData.h>
#include <vtkPolyDataMapper.h>
#include <vtkProperty.h>
#include <spdlog/spdlog.h>

namespace {
// 向量 glyph 只能使用 3 分量数组，提前拦截标量属性以避免触发 VTK OutputWindow。
bool isValidVectorArray(vtkDataArray* array, const std::string& attr_name)
{
    if (!array)
        return false;

    const int component_count = array->GetNumberOfComponents();
    if (component_count == 3)
        return true;

    spdlog::error(
        "Attribute {} has {} component(s), vector rendering requires 3 components. Use scalar mode for scalar attributes.",
        attr_name, component_count);
    return false;
}
}

void AttriRenderStrategyVector::render(
    AttributeOperator op,
    const std::string& attr_name,
    std::map<std::string, std::any> args)
{
    this->cancelActiveAttribute(op);
    attribute_.clear();
    // 提取glyphScale参数
    double glyph_scale = op.getMeshScale() * 0.5;
    auto it = args.find("glyph_scale");
    if (it != args.end()) {
        if (it->second.type() == typeid(double)) {
            glyph_scale = std::any_cast<double>(it->second);
        } else if (it->second.type() == typeid(float)) {
            glyph_scale = static_cast<double>(std::any_cast<float>(it->second));
        } else if (it->second.type() == typeid(int)) {
            glyph_scale = static_cast<double>(std::any_cast<int>(it->second));
        } else {
            spdlog::error("glyph_scale类型不匹配，实际为: {}", it->second.type().name());
        }
    }
    // 判断是否是顶点属性
    vtkDataArray* array = op.getFacePointData()->GetArray(attr_name.c_str());
    if (array) {
        if (!isValidVectorArray(array, attr_name))
            return;
        attribute_ = attr_name;
        domain_ = ElementType::VERTEX;
        createGlyph3D(op, { 1.0, 0.0, 0.0 }, glyph_scale);
        return;
    }
    // 判断是否是边属性
    array = op.getEdgeCellData()->GetArray(attr_name.c_str());
    if (array) {
        if (!isValidVectorArray(array, attr_name))
            return;
        attribute_ = attr_name;
        domain_ = ElementType::EDGE;
        createGlyph3D(op, { 1.0, 0.6, 0.0 }, glyph_scale);
        return;
    }
    // 判断是否是面属性
    array = op.getFaceCellData()->GetArray(attr_name.c_str());
    if (array) {
        if (!isValidVectorArray(array, attr_name))
            return;
        attribute_ = attr_name;
        domain_ = ElementType::FACE;
        createGlyph3D(op, { 0.0, 0.0, 1.0 }, glyph_scale);
        return;
    }
    // 判断是否是体属性
    array = op.getSolidCellData()->GetArray(attr_name.c_str());
    if (array) {
        if (!isValidVectorArray(array, attr_name))
            return;
        attribute_ = attr_name;
        domain_ = ElementType::SOLID;
        createGlyph3D(op, { 0.0, 0.6, 0.0 }, glyph_scale);
        return;
    }

    spdlog::error("Attribute {} not found in point, edge, face or solid data.", attr_name);
}

void AttriRenderStrategyVector::refreshInput(AttributeOperator op)
{
    auto* connection = op.getGlyph3DMapper()->GetInputConnection(0, 0);
    auto* glyph = connection ? vtkGlyph3D::SafeDownCast(connection->GetProducer()) : nullptr;
    if (!glyph || attribute_.empty())
        return;

    // 保留既有箭头设置，只替换当前域的单元输入。
    vtkSmartPointer<vtkPolyData> input;
    switch (domain_) {
    case ElementType::VERTEX: input = op.getPointGlyphInput(attribute_); break;
    case ElementType::EDGE: input = op.getEdgeGlyphInput(attribute_); break;
    case ElementType::FACE: input = op.getFaceGlyphInput(attribute_); break;
    case ElementType::SOLID: input = op.getSolidGlyphInput(attribute_); break;
    }
    if (input && input->GetNumberOfPoints() > 0 && !isValidVectorArray(input->GetPointData()->GetVectors(), attribute_))
        input = nullptr;
    if (!input)
        input = vtkSmartPointer<vtkPolyData>::New();
    glyph->SetInputData(input);
}

void AttriRenderStrategyVector::createGlyph3D(AttributeOperator& op, const std::array<double, 3>& color, double scale)
{
    vtkNew<vtkArrowSource> arrow_source; // 箭头源
    arrow_source->SetTipResolution(16);
    arrow_source->SetTipLength(0.3);
    arrow_source->SetTipRadius(0.1);

    vtkNew<vtkGlyph3D> glyph3D; // 过滤器
    glyph3D->SetSourceConnection(arrow_source->GetOutputPort());
    glyph3D->SetScaleModeToScaleByVector();
    glyph3D->SetScaleFactor(scale);
    glyph3D->OrientOn();

    vtkPolyDataMapper* mapper = op.getGlyph3DMapper();
    mapper->SetInputConnection(glyph3D->GetOutputPort());
    mapper->ScalarVisibilityOff();

    vtkActor* glyph_actor = op.getGlyph3DActor();
    glyph_actor->SetMapper(mapper);
    glyph_actor->GetProperty()->SetColor(const_cast<double*>(color.data()));
    glyph_actor->SetVisibility(op.isMeshVisible());
    refreshInput(op);
}
