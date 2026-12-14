#include "GeometryActor.h"
#include "GeometryActorSelectOp.h"
#include "GeometryRegistry.h"
#include "GeometrySubshapeIndex.h"

#include <GeometryDataVtk.h>

#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Builder.hxx>
#include <IVtkOCC_Shape.hxx>
#include <TopExp_Explorer.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shape.hxx>

#include <vtkRenderer.h>

#include <catch2/catch_all.hpp>

namespace {

struct TwoSolidEnv {
    vtkNew<vtkRenderer> renderer;
    GeometryRegistry registry;
    GeometrySubshapeIndex index;
    TopoDS_Shape root;
    std::shared_ptr<GeometryActor> actor;
    std::optional<GeometryActorSelectOp> op;

    TwoSolidEnv()
    {
        // 同一组件里两个并排、都可见的实体（评审的最小样本）
        BRep_Builder builder;
        TopoDS_Compound compound;
        builder.MakeCompound(compound);
        TopoDS_Shape box0 = BRepPrimAPI_MakeBox(10.0, 10.0, 10.0).Shape();
        TopoDS_Shape box1 = BRepPrimAPI_MakeBox(10.0, 10.0, 10.0).Shape();
        builder.Add(compound, box0);
        builder.Add(compound, box1);
        root = compound;

        index.build(root, registry);

        actor = std::make_shared<GeometryActor>(renderer.Get());
        GeometryDataVtk data { root, 1, &index };
        actor->loadShape(data);
        op.emplace(actor);
    }

    // 收集所有实体的面 subId（用 IVtk 的 subshape 编号，与生产路径一致）
    std::vector<std::vector<IVtk_IdType>> solidFaceSubIds() const
    {
        IVtkOCC_Shape occ(root);
        std::vector<std::vector<IVtk_IdType>> result;
        for (TopExp_Explorer exp(root, TopAbs_SOLID); exp.More(); exp.Next()) {
            std::vector<IVtk_IdType> face_ids;
            for (TopExp_Explorer f(exp.Current(), TopAbs_FACE); f.More(); f.Next()) {
                IVtk_IdType id = occ.GetSubShapeId(f.Current());
                if (id >= 0)
                    face_ids.push_back(id);
            }
            result.push_back(std::move(face_ids));
        }
        return result;
    }
};

} // namespace

TEST_CASE("Penetrating solid area pick: dedupe multiple solids in one component")
{
    TwoSolidEnv env;

    auto solids = env.solidFaceSubIds();
    REQUIRE(solids.size() == 2);
    REQUIRE_FALSE(solids[0].empty());
    REQUIRE_FALSE(solids[1].empty());

    SECTION("two entities hit: two distinct solid ids")
    {
        std::set<IVtk_IdType> sub_ids;
        for (IVtk_IdType id : solids[0])
            sub_ids.insert(id);
        for (IVtk_IdType id : solids[1])
            sub_ids.insert(id);

        auto resolved = env.op->resolveSolidIdsOfSubshapes(sub_ids);
        REQUIRE(resolved.size() == 2);
        REQUIRE(resolved.begin()->first != resolved.rbegin()->first);
    }

    SECTION("one entity multiple faces: single solid id")
    {
        std::set<IVtk_IdType> sub_ids;
        for (IVtk_IdType id : solids[0])
            sub_ids.insert(id);

        auto resolved = env.op->resolveSolidIdsOfSubshapes(sub_ids);
        REQUIRE(resolved.size() == 1);
    }

    SECTION("duplicate subId deduped: still two solids")
    {
        std::set<IVtk_IdType> sub_ids { solids[0].front(), solids[1].front(), solids[0].front() };
        auto resolved = env.op->resolveSolidIdsOfSubshapes(sub_ids);
        REQUIRE(resolved.size() == 2);
    }
}
