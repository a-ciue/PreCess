/**
 * @file TestIgesModelHandler.cpp
 * @brief IGES 模型文件处理器单元测试
 * @author PreCess Team
 */
#include "IgesModelHandler.h"
#include "ComponentData.h"
#include "GeometryData.h"
#include "MeshData.h"
#include "ModelLayer.h"
#include "TempFile.h"

#include <BRepGProp.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopoDS_Shape.hxx>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static ComponentDatas makeGeometryModel(
    const TopoDS_Shape& shape,
    const std::string& componentName)
{
    ComponentDatas comps;
    auto component = std::make_unique<ComponentData>();
    component->id = -1;
    component->name = componentName;

    auto geometry = std::make_unique<GeometryData>();
    geometry->rootShape = std::make_unique<TopoDS_Shape>(shape);
    component->geometry = std::move(geometry);

    comps.push_back(std::move(component));
    return comps;
}

static std::vector<Index> addModelAndGetComponentIds(
    ModelLayer& layer,
    ComponentDatas comps)
{
    const Index modelId = layer.addModel("model", std::move(comps));
    REQUIRE(modelId >= 0);

    std::vector<Index> componentIds = layer.modelById(modelId)->componentIds();
    REQUIRE(!componentIds.empty());

    return componentIds;
}

static void requireReadableGeometryModel(const ComponentDatas& read_components)
{
    REQUIRE(!read_components.empty());

    bool hasValidGeometry = false;
    for (const auto& component : read_components) {
        if (component
            && component->geometry
            && component->geometry->rootShape
            && !component->geometry->rootShape->IsNull()) {
            REQUIRE(component->geometry->rootShape->ShapeType() == TopAbs_COMPOUND);
            for (TopoDS_Iterator it(*component->geometry->rootShape); it.More(); it.Next())
                REQUIRE(it.Value().ShapeType() != TopAbs_COMPOUND);
            hasValidGeometry = true;
            break;
        }
    }

    REQUIRE(hasValidGeometry);
}

/**
 * @brief 创建测试：英文路径下立方体读写回环测试
 */
TEST_CASE("IgesModelHandler::writeComponents()/readComponents() - English path")
{
    systems::io::IgesModelHandler io;
    ModelLayer layer;
    fs::path out = core::TempFile::instance().path().string() + ".igs";

    // 步骤1: 使用 OpenCASCADE 创建立方体
    TopoDS_Shape box = BRepPrimAPI_MakeBox(10.0, 20.0, 30.0);
    REQUIRE(!box.IsNull());

    // 步骤2: 包装为组件化 GeometryData
    std::vector<Index> componentIds = addModelAndGetComponentIds(
        layer,
        makeGeometryModel(box, "Box"));

    // 步骤3: 写入 IGES 文件
    REQUIRE_NOTHROW(io.writeComponents(layer, componentIds, out));
    REQUIRE(fs::exists(out));

    // 步骤4: 读取 IGES 文件
    std::optional<ComponentDatas> read_components;
    REQUIRE_NOTHROW(read_components = io.readComponents(out));
    REQUIRE(read_components.has_value());

    // 步骤5: 验证读取到有效的组件化 Geometry 几何
    requireReadableGeometryModel(*read_components);
}

/**
 * @brief 创建测试：中文文件名（仅文件名含中文）
 */
TEST_CASE("IgesModelHandler::writeComponents()/readComponents() - Chinese filename")
{
    systems::io::IgesModelHandler io;
    ModelLayer layer;

    // 创建中文文件名
    fs::path out = core::TempFile::instance().path();
    out.replace_filename("测试_立方体_" + out.stem().string() + ".igs");

    // 步骤1: 使用 OpenCASCADE 创建立方体
    TopoDS_Shape box = BRepPrimAPI_MakeBox(15.0, 25.0, 35.0);
    REQUIRE(!box.IsNull());

    // 步骤2: 包装为组件化 GeometryData
    std::vector<Index> componentIds = addModelAndGetComponentIds(
        layer,
        makeGeometryModel(box, "中文立方体"));

    // 步骤3: 写入 IGES 文件
    REQUIRE_NOTHROW(io.writeComponents(layer, componentIds, out));
    REQUIRE(fs::exists(out));

    // 步骤4: 读取 IGES 文件
    std::optional<ComponentDatas> read_components;
    REQUIRE_NOTHROW(read_components = io.readComponents(out));
    REQUIRE(read_components.has_value());

    // 步骤5: 验证读取到有效的组件化 Geometry 几何
    requireReadableGeometryModel(*read_components);
}

/**
 * @brief 创建测试：中文完整路径（目录+文件名均含中文）
 */
TEST_CASE("IgesModelHandler::writeComponents()/readComponents() - Chinese full path")
{
    systems::io::IgesModelHandler io;
    ModelLayer layer;

    // 创建中文目录 + 中文文件名的完整路径
    fs::path out = core::TempFile::instance().path();
    out = out.parent_path() / "测试数据目录" / "子目录_模型" / ("测试_立方体_" + out.stem().string() + ".igs");
    fs::create_directories(out.parent_path());

    // 步骤1: 使用 OpenCASCADE 创建立方体
    TopoDS_Shape box = BRepPrimAPI_MakeBox(12.0, 22.0, 32.0);
    REQUIRE(!box.IsNull());

    // 步骤2: 包装为组件化 GeometryData
    std::vector<Index> componentIds = addModelAndGetComponentIds(
        layer,
        makeGeometryModel(box, "完整路径立方体"));

    // 步骤3: 写入 IGES 文件
    REQUIRE_NOTHROW(io.writeComponents(layer, componentIds, out));
    REQUIRE(fs::exists(out));

    // 步骤4: 读取 IGES 文件
    std::optional<ComponentDatas> read_components;
    REQUIRE_NOTHROW(read_components = io.readComponents(out));
    REQUIRE(read_components.has_value());

    // 步骤5: 验证读取到有效的组件化 Geometry 几何
    requireReadableGeometryModel(*read_components);
}

/**
 * @brief 创建测试：球体读写回环测试
 */
TEST_CASE("IgesModelHandler::writeComponents()/readComponents() - Sphere test")
{
    systems::io::IgesModelHandler io;
    ModelLayer layer;
    fs::path out = core::TempFile::instance().path().string() + "_sphere.igs";

    // 步骤1: 使用 OpenCASCADE 创建球体
    TopoDS_Shape sphere = BRepPrimAPI_MakeSphere(50.0);
    REQUIRE(!sphere.IsNull());
    GProp_GProps expected;
    BRepGProp::VolumeProperties(sphere, expected);
    BRepMesh_IncrementalMesh mesh(sphere, 0.5);
    const auto face = TopoDS::Face(TopExp_Explorer(sphere, TopAbs_FACE).Current());
    TopLoc_Location location;
    const auto triangulation = BRep_Tool::Triangulation(face, location);
    REQUIRE_FALSE(triangulation.IsNull());

    // 步骤2: 包装为组件化 GeometryData
    std::vector<Index> componentIds = addModelAndGetComponentIds(
        layer,
        makeGeometryModel(sphere, "Sphere"));

    // 步骤3: 写入 IGES 文件
    REQUIRE_NOTHROW(io.writeComponents(layer, componentIds, out));
    REQUIRE(fs::exists(out));
    CHECK(BRep_Tool::Triangulation(face, location) == triangulation);
    GProp_GProps source_after;
    BRepGProp::VolumeProperties(sphere, source_after);
    CHECK(source_after.Mass() == Catch::Approx(expected.Mass()).epsilon(1e-12));

    // 步骤4: 读取 IGES 文件
    std::optional<ComponentDatas> read_components;
    REQUIRE_NOTHROW(read_components = io.readComponents(out));
    REQUIRE(read_components.has_value());

    // 步骤5: 验证读取到有效的组件化 Geometry 几何
    requireReadableGeometryModel(*read_components);
    double volume = 0.0;
    for (const auto& component : *read_components) {
        GProp_GProps actual;
        BRepGProp::VolumeProperties(*component->geometry->rootShape, actual);
        volume += actual.Mass();
    }
    CHECK(volume == Catch::Approx(expected.Mass()).epsilon(1e-6));
}

/**
 * @brief 测试：非 Geometry 模型写入（错误处理测试）
 */
TEST_CASE("IgesModelHandler::writeComponents() - Non-Geometry component handling")
{
    systems::io::IgesModelHandler io;
    ModelLayer layer;
    fs::path out = core::TempFile::instance().path().string() + "_non_geometry.igs";

    if (fs::exists(out)) {
        fs::remove(out);
    }

    // 创建一个非 Geometry 组件模型（只有 MeshData，没有 GeometryData）
    auto meshData = std::make_unique<MeshData>();
    ComponentDatas comps;
    auto comp = std::make_unique<ComponentData>();
    comp->id = -1;
    comp->mesh = std::move(meshData);
    comps.push_back(std::move(comp));
    std::vector<Index> componentIds = addModelAndGetComponentIds(layer, std::move(comps));

    // 应该不会抛出异常，但会记录错误日志，不写入文件
    REQUIRE_NOTHROW(io.writeComponents(layer, componentIds, out));
    REQUIRE_FALSE(fs::exists(out));
}
