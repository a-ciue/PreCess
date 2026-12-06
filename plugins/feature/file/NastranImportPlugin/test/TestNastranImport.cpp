#include "MeshData.h"
#include "NastranReader.h"
#include "TempFile.h"

#ifdef PRECESS_NASTRAN_TEST_PLUGIN
#include "ComponentData.h"
#include "FeatureSystem.h"
#include "Session.h"
#include "SystemPluginManager.h"
#include "UndoStack.h"
#include "test/OwnerQueue.h"

#include <QCoreApplication>

#include <any>
#include <atomic>
#include <set>
#include <utility>
#endif

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
using namespace systems::io;

namespace {

const systems::job::ProgressFn no_progress = [](double, const std::string&) { };

constexpr std::string_view triangle_deck = "CTRIA3,700,2,10,20,30\n"
                                           "GRID,10,,0,0,0\n"
                                           "GRID,20,,1,0,0\n"
                                           "GRID,30,,0,1,0\n";

fs::path writeDeck(std::string_view contents, const fs::path& extension = ".nas")
{
    auto path = core::TempFile::instance().path();
    path.replace_extension(extension);
    std::ofstream output(path, std::ios::binary);
    REQUIRE(output);
    output << contents;
    REQUIRE(output);
    return path;
}

std::string fixedLine(std::string_view keyword, std::size_t width,
    std::initializer_list<std::string_view> fields, std::string_view next = {})
{
    std::string line(keyword);
    line.resize(8, ' ');
    for (const auto field : fields) {
        REQUIRE(field.size() <= width);
        line.append(width - field.size(), ' ');
        line.append(field);
    }
    if (!next.empty()) {
        REQUIRE(line.size() <= 72);
        line.resize(72, ' ');
        line.append(next);
    }
    return line + "\r\n";
}

std::string readError(const fs::path& path)
{
    try {
        readNastranMesh(path, no_progress);
    } catch (const std::runtime_error& error) {
        return error.what();
    }
    FAIL("Expected the Nastran reader to reject the deck");
    return {};
}

void checkErrorLocation(const std::string& error, const fs::path& path, std::size_t line,
    std::string_view card)
{
    CHECK(error.find(path.filename().string() + ":" + std::to_string(line)) != std::string::npos);
    CHECK(error.find(card) != std::string::npos);
}

}

TEST_CASE("Nastran imports shell and solid elements with shared local nodes", "[NastranImport]")
{
    const auto path = writeDeck(
        "APP DISP\r\n"
        "SOL 101\r\n"
        "CEND\r\n"
        "TITLE = mixed elements\r\n"
        "BEGIN BULK\r\n"
        "CTRIA3,71,4,90,21,41\r\n"
        "CTETRA,73,899,64,11,42,98\r\n"
        "CQUAD4,72,5,90,21,11,64\r\n"
        "CPENTA,74,900,90,21,41,64,11,42\r\n"
        "GRID,90,,0,0,0,99\r\n"
        "GRID,21,,1.0D+0,0,0\r\n"
        "GRID,41,,0,1.+0,0\r\n"
        "GRID,64,,0,0,10.-1\r\n"
        "GRID,11,,1,0,1\r\n"
        "GRID,42,,0,1,1\r\n"
        "GRID,98,,0,0,2 $ unused solver properties are optional\r\n"
        "ENDDATA\r\n");
    const auto mesh = readNastranMesh(path, no_progress);
    REQUIRE(mesh);
    CHECK(mesh->vertex_count_ == 7);
    CHECK(mesh->vertex_positions_ == std::vector<std::array<double, 3>> { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1, 0, 1 }, { 0, 1, 1 }, { 0, 0, 2 } });
    CHECK(mesh->face_vertices_offset_ == std::vector<Index> { 0, 3, 7 });
    CHECK(mesh->face_vertices_ == std::vector<Index> { 0, 1, 2, 0, 1, 4, 3 });
    REQUIRE(mesh->face_attributes_.contains("f_nastran_pid_1"));
    CHECK(mesh->face_attributes_.at("f_nastran_pid_1") == std::vector<double> { 4.0, 5.0 });
    CHECK(mesh->solid_types_ == std::vector<unsigned char> { 10, 13 }); // VTK_TETRA、VTK_WEDGE
    CHECK(mesh->solid_vertices_offset_ == std::vector<Index> { 0, 4, 10 });
    CHECK(mesh->solid_vertices_ == std::vector<Index> { 3, 4, 5, 6, 0, 1, 2, 3, 4, 5 });
    REQUIRE(mesh->solid_attributes_.contains("s_nastran_pid_1"));
    CHECK(mesh->solid_attributes_.at("s_nastran_pid_1") == std::vector<double> { 899.0, 900.0 });
}

TEST_CASE("Nastran keeps explicit PIDs aligned with cells when values are unavailable", "[NastranImport]")
{
    const auto path = writeDeck(
        "CTRIA3,71,,10,20,30\n"
        "CTRIA3,72,17,10,20,30\n"
        "CTRIA3,73,0,10,20,30\n"
        "CTRIA3,74,-3,10,20,30\n"
        "CTRIA3,75,bad,10,20,30\n"
        "CTRIA3,76,9007199254740992,10,20,30\n"
        "CTRIA3,77,9007199254740993,10,20,30\n"
        "CTRIA3,78,9223372036854775808,10,20,30\n"
        "CTETRA,80,,10,20,30,40\n"
        "GRID,10,,0,0,0\n"
        "GRID,20,,1,0,0\n"
        "GRID,30,,0,1,0\n"
        "GRID,40,,0,0,1\n");
    const auto mesh = readNastranMesh(path, no_progress);
    REQUIRE(mesh);
    CHECK(mesh->face_vertices_offset_.size() == 9);
    CHECK(mesh->solid_types_.size() == 1);
    REQUIRE(mesh->face_attributes_.contains("f_nastran_pid_1"));
    const auto& pids = mesh->face_attributes_.at("f_nastran_pid_1");
    REQUIRE(pids.size() == 8);
    CHECK(std::isnan(pids[0]));
    CHECK(pids[1] == 17.0);
    CHECK(std::isnan(pids[2]));
    CHECK(std::isnan(pids[3]));
    CHECK(std::isnan(pids[4]));
    CHECK(pids[5] == 9007199254740992.0);
    CHECK(std::isnan(pids[6]));
    CHECK(std::isnan(pids[7]));
    CHECK_FALSE(mesh->solid_attributes_.contains("s_nastran_pid_1"));
}

TEST_CASE("Nastran imports linear hexahedra and pyramids with their corner order", "[NastranImport]")
{
    for (const auto* pyramid_card : { "CPYRAM", "CPYRA" }) {
        CAPTURE(pyramid_card);
        const auto deck = fixedLine("CHEXA", 8, { "71", "22", "90", "21", "41", "64", "11", "42" }, "+HEX8")
            + fixedLine("+HEX8", 8, { "98", "17", "0" })
            + fixedLine(std::string(pyramid_card) + "*", 16, { "73", "33", "11", "42" }, "*PYRAM")
            + fixedLine("*PYRAM", 16, { "98", "17", "25", "0" })
            + "GRID,90,,0,0,0\n"
              "GRID,98,,1,1,1\n"
              "GRID,21,,1,0,0\n"
              "GRID,41,,1,1,0\n"
              "GRID,64,,0,1,0\n"
              "GRID,11,,0,0,1\n"
              "GRID,42,,1,0,1\n"
              "GRID,17,,0,1,1\n"
              "GRID,25,,0.5,0.5,2\n";
        const auto mesh = readNastranMesh(writeDeck(deck), no_progress);
        REQUIRE(mesh);
        CHECK(mesh->vertex_count_ == 9);
        CHECK(mesh->solid_types_ == std::vector<unsigned char> { 12, 14 }); // VTK_HEXAHEDRON、VTK_PYRAMID
        CHECK(mesh->solid_vertices_offset_ == std::vector<Index> { 0, 8, 13 });
        CHECK(mesh->solid_vertices_ == std::vector<Index> { 0, 2, 3, 4, 5, 6, 1, 7, 5, 6, 1, 7, 8 });
        CHECK(mesh->solid_attributes_.at("s_nastran_pid_1") == std::vector<double> { 22, 33 });
    }
}

TEST_CASE("Nastran ignores commas in fixed-field sequence suffixes", "[NastranImport]")
{
    std::string deck = "BEGIN BULK\r\n";
    deck += fixedLine("GRID*", 16, { "9876543210", "", "1.25D+1", "-.75" }, "*P1");
    deck += fixedLine("*P1", 16, { "-25.-1" }, "X,Y");
    deck += fixedLine("GRID", 8, { "20", "", "1", "0", "0" }, "X,Y");
    deck += "GRID,30,,0,1,3.25\r\n";
    deck += "CTRIA3,30,1,9876543210,20,30\r\n";
    deck += "ENDDATA\r\n";

    const auto mesh = readNastranMesh(writeDeck(deck, ".bdf"), no_progress);
    REQUIRE(mesh);
    CHECK(mesh->vertex_positions_ == std::vector<std::array<double, 3>> { { 12.5, -0.75, -2.5 }, { 1, 0, 0 }, { 0, 1, 3.25 } });
    CHECK(mesh->face_vertices_ == std::vector<Index> { 0, 1, 2 });
}

TEST_CASE("Nastran joins unlabeled fixed continuation rows past sequence suffixes", "[NastranImport]")
{
    for (const char* suffix : { "00000012", "X,Y" }) {
        CAPTURE(suffix);
        std::string deck = fixedLine("GRID*", 16, { "10", "", "1.25", "-2.5" }, suffix);
        deck += fixedLine("*", 16, { "3.75" });
        deck += "GRID,20,,1,0,0\n"
                "GRID,30,,0,1,0\n"
                "CTRIA3,700,2,10,20,30\n";

        const auto mesh = readNastranMesh(writeDeck(deck), no_progress);
        REQUIRE(mesh);
        CHECK(mesh->vertex_positions_ == std::vector<std::array<double, 3>> { { 1.25, -2.5, 3.75 }, { 1, 0, 0 }, { 0, 1, 0 } });
        CHECK(mesh->face_vertices_ == std::vector<Index> { 0, 1, 2 });
    }
}

TEST_CASE("Nastran links nonadjacent named fixed continuation rows in either order", "[NastranImport]")
{
    const auto parent = fixedLine("CQUAD4*", 16, { "700", "2", "10", "20" }, "+P1");
    const auto first = fixedLine("*P1", 16, { "30", "40", "0.0", "0.0" }, "AP2");
    const auto second = fixedLine("*P2", 16, { "", "0", "1.0", "1.0" }, "BP3");
    const auto third = fixedLine("*P3", 16, { "1.0", "1.0" });
    constexpr auto first_grid = "GRID,10,,0,0,0\n";
    constexpr auto second_grid = "GRID,20,,1,0,0\n";

    std::string deck = "BEGIN BULK\n";
    SECTION("The named rows follow their parent")
    {
        deck += parent + first_grid + first + second_grid + second + third;
    }
    SECTION("The named rows precede their parent and appear out of link order")
    {
        deck += second + first_grid + first + second_grid + third + parent;
    }
    deck += "GRID,30,,1,1,0\n"
            "GRID,40,,0,1,0\n"
            "ENDDATA\n";

    const auto mesh = readNastranMesh(writeDeck(deck), no_progress);
    REQUIRE(mesh);
    CHECK(mesh->vertex_count_ == 4);
    CHECK(mesh->face_vertices_offset_ == std::vector<Index> { 0, 4 });
    CHECK(mesh->face_vertices_ == std::vector<Index> { 0, 1, 2, 3 });
}

TEST_CASE("Nastran ignores a sequence number that matches another card's continuation", "[NastranImport]")
{
    std::string deck = fixedLine("GRID", 8, { "20", "", "1", "0", "0" }, "00000012");
    deck += fixedLine("GRID*", 16, { "10", "", "1.25", "-2.5" }, "*0000012");
    deck += fixedLine("*0000012", 16, { "3.75" });
    deck += "GRID,30,,0,1,0\n"
            "CTRIA3,700,2,10,20,30\n";

    const auto mesh = readNastranMesh(writeDeck(deck), no_progress);
    REQUIRE(mesh);
    CHECK(mesh->vertex_positions_ == std::vector<std::array<double, 3>> { { 1, 0, 0 }, { 1.25, -2.5, 3.75 }, { 0, 1, 0 } });
    CHECK(mesh->face_vertices_ == std::vector<Index> { 1, 0, 2 });
}

TEST_CASE("Nastran rejects conflicting owners of a named continuation", "[NastranImport]")
{
    const auto short_grid = fixedLine("GRID", 8, { "10", "", "1", "2", "0" });
    const auto marked_grid = fixedLine("GRID", 8, { "10", "", "1", "2", "0" }, "+N7");
    const auto long_grid = fixedLine("GRID*", 16, { "20", "", "4", "5" }, "BN7");
    const auto child = fixedLine("*N7", 16, { "8" });
    const std::string remainder = "GRID,30,,0,1,0\n"
                                  "CTRIA3,700,2,10,20,30\n";

    const auto check_conflict = [&](const std::string& deck, std::string_view label) {
        const auto path = writeDeck(deck, ".bdf");
        const auto error = readError(path);
        CHECK(error.find("ambiguous continuation identifier " + std::string(label)) != std::string::npos);
        for (const char* line : { "1", "2" }) {
            CAPTURE(line);
            CHECK((error.find(path.filename().string() + ":" + line) != std::string::npos
                || error.find(std::string("line ") + line) != std::string::npos));
        }
    };

    SECTION("A unique owner receives the coordinate from the continuation")
    {
        const auto mesh = readNastranMesh(writeDeck(short_grid + long_grid + child + remainder), no_progress);
        REQUIRE(mesh);
        CHECK(mesh->vertex_positions_ == std::vector<std::array<double, 3>> { { 1, 2, 0 }, { 4, 5, 8 }, { 0, 1, 0 } });
    }
    SECTION("Marked and unmarked claims conflict in either order")
    {
        check_conflict(marked_grid + long_grid + child + remainder, "N7");
        check_conflict(long_grid + marked_grid + child + remainder, "N7");
    }
    SECTION("A numeric tail on a long GRID can be a continuation reference")
    {
        const auto competing_grid = fixedLine("GRID", 8, { "10", "", "1", "2", "0" }, "+0000012");
        const auto numeric_grid = fixedLine("GRID*", 16, { "20", "", "4", "5" }, "00000012");
        const auto numeric_child = fixedLine("*0000012", 16, { "8" });
        check_conflict(competing_grid + numeric_grid + numeric_child + remainder, "0000012");
    }
    SECTION("An adjacent long continuation conflicts with a remote marked claim")
    {
        const auto unmarked_grid = fixedLine("GRID*", 16, { "20", "", "4", "5" });
        check_conflict(marked_grid + unmarked_grid + child + remainder, "N7");
    }
}

TEST_CASE("Nastran rejects malformed named fixed continuation links", "[NastranImport]")
{
    const auto parent = fixedLine("GRID*", 16, { "10", "", "1", "2" }, "+P1");
    const auto child = fixedLine("*P1", 16, { "3" });
    const std::string rest = "GRID,20,,0,0,0\n"
                             "GRID,30,,0,1,0\n"
                             "CTRIA3,700,2,10,20,30\n";

    SECTION("Duplicate named row")
    {
        const auto path = writeDeck(parent + rest + child + child);
        checkErrorLocation(readError(path), path, 6, "P1");
    }
    SECTION("Named row without a parent")
    {
        const auto path = writeDeck(std::string(triangle_deck) + child);
        checkErrorLocation(readError(path), path, 5, "P1");
    }
    SECTION("Continuation links back to itself")
    {
        const auto path = writeDeck(parent + rest + fixedLine("*P1", 16, { "3" }, "AP1"));
        checkErrorLocation(readError(path), path, 5, "P1");
    }
}

TEST_CASE("Nastran preserves a blank fourth slot on a large free-field row", "[NastranImport]")
{
    for (const char* header : { "GRID*,10,,1.\n", "GRID*,10,,1.,\n", "GRID*,10,,1.,,\n" }) {
        CAPTURE(header);
        std::string deck = header;
        deck += "*,2.\n"
                "GRID,20,,1,0,0\n"
                "GRID,30,,0,1,0\n"
                "CTRIA3,700,2,10,20,30\n";

        const auto mesh = readNastranMesh(writeDeck(deck), no_progress);
        REQUIRE(mesh);
        REQUIRE(mesh->vertex_positions_.size() == 3);
        CHECK(mesh->vertex_positions_.front() == std::array<double, 3> { 1, 0, 2 });
    }
}

TEST_CASE("Nastran does not move a continuation value into an earlier short free-field slot", "[NastranImport]")
{
    const auto path = writeDeck(
        "CTRIA3,700,2,10,20,\n"
        "+,30\n"
        "GRID,10,,0,0,0\n"
        "GRID,20,,1,0,0\n"
        "GRID,30,,0,1,0\n");
    const auto error = readError(path);
    checkErrorLocation(error, path, 1, "CTRIA3");
    CHECK(error.find("700") != std::string::npos);
}

TEST_CASE("Nastran rejects a mismatched fixed continuation label", "[NastranImport]")
{
    std::string deck = "BEGIN BULK\r\n";
    deck += fixedLine("GRID*", 16, { "10", "", "1", "0" }, "*P1");
    deck += fixedLine("*P2", 16, { "0" });
    const auto path = writeDeck(deck);
    const auto error = readError(path);
    checkErrorLocation(error, path, 3, "GRID");
    CHECK(error.find("line 2") != std::string::npos);
}

TEST_CASE("Nastran accepts an omitted empty large fixed-field half without a continuation marker", "[NastranImport]")
{
    const std::string remaining_cards = "GRID,20,,0,0,0\n"
                                        "GRID,30,,0,1,0\n"
                                        "CTRIA3,700,2,10,20,30\n";

    SECTION("The empty last half is optional")
    {
        const auto path = writeDeck(fixedLine("GRID*", 16, { "10", "", "1", "2" }) + remaining_cards);
        const auto mesh = readNastranMesh(path, no_progress);
        REQUIRE(mesh);
        REQUIRE(mesh->vertex_positions_.size() == 3);
        CHECK(mesh->vertex_positions_.front() == std::array<double, 3> { 1, 2, 0 });
    }

    SECTION("A declared continuation must be present")
    {
        const auto path = writeDeck(fixedLine("GRID*", 16, { "10", "", "1", "2" }, "*P1") + remaining_cards);
        checkErrorLocation(readError(path), path, 1, "GRID");
    }
}

TEST_CASE("Nastran reports the card and source line on a bad mesh deck", "[NastranImport]")
{
    struct BadDeck {
        std::string_view content;
        std::size_t line;
        std::string_view card;
        std::string_view id;
    };
    const BadDeck fixtures[] {
        { "CTRIA3,700,2,10,20,30\nGRID,10,,0,0,0\nGRID,10,,1,0,0\nGRID,20,,1,0,0\nGRID,30,,0,1,0\n", 3, "GRID", "10" },
        { "CTRIA3,700,2,10,20,30\nCQUAD4,700,2,10,20,30,40\nGRID,10,,0,0,0\nGRID,20,,1,0,0\nGRID,30,,1,1,0\nGRID,40,,0,1,0\n", 2, "CQUAD4", "700" },
        { "CTRIA3,700,2,10,20,931\nGRID,10,,0,0,0\nGRID,20,,1,0,0\n", 1, "CTRIA3", "931" },
        { "CTRIA3,700,2,10,20,20\nGRID,10,,0,0,0\nGRID,20,,1,0,0\n", 1, "CTRIA3", "700" },
        { "GRID,371,,1.0oops,0,0\n", 1, "GRID", "371" },
        { "GRID,371,,1.D+999,0,0\n", 1, "GRID", "371" },
        { "CTRIA3,700,2,371,20,30\nGRID,371,17,0,0,0\nGRID,20,,1,0,0\nGRID,30,,0,1,0\n", 2, "GRID", "371" },
        { "CTRIA6,700,2,10,20,30,40,50,60\n", 1, "CTRIA6", "700" },
        { "CTETRA,700,2,10,20,30,40,50\n", 1, "CTETRA", "700" },
        { "CHEXA,701,2,1,2,3,4,5,6,7,8,9\n", 1, "CHEXA", "higher-order or invalid node for EID 701" },
        { "CPYRAM,702,2,1,2,3,4,5,6\n", 1, "CPYRAM", "higher-order or invalid node for EID 702" },
        { "BEGIN BULK\nINCLUDE 'mesh-2.nas'\nENDDATA\n", 2, "INCLUDE", {} },
        { "APP DISP\nINCLUDE 'controls.nas'\nSOL 101\nCEND\nBEGIN BULK\nENDDATA\n", 2, "INCLUDE", {} },
    };
    for (const auto& fixture : fixtures) {
        CAPTURE(std::string(fixture.content));
        const auto path = writeDeck(fixture.content);
        const auto error = readError(path);
        checkErrorLocation(error, path, fixture.line, fixture.card);
        if (!fixture.id.empty()) {
            CHECK(error.find(fixture.id) != std::string::npos);
        }
    }
}

TEST_CASE("Nastran rejects superelement sections instead of importing them as ordinary bulk data", "[NastranImport]")
{
    for (const char* section : { "BEGIN BULK SUPER = 11\n", "BEGIN SUPER = 11\n" }) {
        CAPTURE(section);
        const auto path = writeDeck(std::string("SOL 101\nCEND\n") + section + std::string(triangle_deck) + "ENDDATA\n");
        checkErrorLocation(readError(path), path, 3, "BEGIN");
    }
}

TEST_CASE("Nastran applies GRDSET only to a blank GRID input coordinate system", "[NastranImport]")
{
    SECTION("An explicit basic coordinate system overrides a later default")
    {
        const auto path = writeDeck(
            "CTRIA3,700,2,10,20,30\n"
            "GRID,10,0,0,0,0,19\n"
            "GRID,20,0,1,0,0\n"
            "GRID,30,0,0,1,0\n"
            "GRDSET,,17\n");
        const auto mesh = readNastranMesh(path, no_progress);
        REQUIRE(mesh);
        CHECK(mesh->face_vertices_ == std::vector<Index> { 0, 1, 2 });
    }

    SECTION("A later non-basic default applies to a blank input coordinate system")
    {
        const auto path = writeDeck(std::string(triangle_deck) + "GRDSET,,17\n");
        const auto error = readError(path);
        checkErrorLocation(error, path, 2, "GRID");
        CHECK(error.find("17") != std::string::npos);
    }
}

#ifdef PRECESS_NASTRAN_TEST_PLUGIN
TEST_CASE("Nastran plugin imports through Feature jobs", "[NastranImport][plugins][file]")
{
    using systems::feature::FileDirection;
    using systems::job::Job;
    using systems::job::JobState;

    int argc = 0;
    QCoreApplication app(argc, nullptr);
    const fs::path plugin_path(PRECESS_NASTRAN_TEST_PLUGIN);
    const auto nas = writeDeck(triangle_deck);
    const auto bdf = writeDeck(triangle_deck, fs::path(u8".三角网格.BDF"));
    std::atomic_bool cancelled_during_read = false;
    OwnerQueue queue;
    session::Session session(nullptr, queue.dispatcher());
    REQUIRE(session.pluginManager().registerPlugin(plugin_path));
    auto& features = session.featureSystem();
    const std::string feature = "Import.Nastran";

    const auto imports = features.getFileTypes(FileDirection::Import);
    REQUIRE(imports.size() == 1);
    CHECK(imports.front().feature == feature);
    CHECK(imports.front().display_name == "Nastran 网格文件");
    CHECK(imports.front().extensions == std::vector<std::string> { "nas", "bdf" });
    CHECK(features.getFileTypes(FileDirection::Export).empty());

    const auto start_import = [&](std::vector<fs::path> paths) {
        REQUIRE(features.setParameter(feature, 0, core::ArgObject::create<ArgTypeEnum::Paths>(std::move(paths))));
        const auto job = std::any_cast<std::shared_ptr<Job>>(features.invoke(feature));
        REQUIRE(job);
        CHECK(job->owner() == feature);
        CHECK(session.model().writesPending());
        CHECK(session.query().listModels().empty());
        return job;
    };

    SECTION("NAS and UTF-8 BDF inputs commit and undo together")
    {
        const auto job = start_import({ nas, bdf });
        queue.take()();
        REQUIRE(job->state() == JobState::Done);
        CHECK_FALSE(session.model().writesPending());

        const auto models = session.query().listModels();
        REQUIRE(models.size() == 2);
        std::set<std::string> names;
        for (const auto& model : models) {
            names.insert(model.name);
            const auto component_ids = session.query().componentIds(model.model_id);
            REQUIRE(component_ids.size() == 1);
            const auto* component = session.model().findComponent(component_ids.front());
            REQUIRE(component);
            REQUIRE(component->mesh);
            CHECK(component->mesh->vertex_count_ == 3);
            CHECK(component->mesh->face_vertices_ == std::vector<Index> { 0, 1, 2 });
            const auto attributes = session.query().componentAttributeInfos(component_ids.front());
            REQUIRE(attributes.size() == 1);
            CHECK(attributes.front().name == "f_nastran_pid_1");
            CHECK(attributes.front().display_name == "nastran_pid");
            CHECK(attributes.front().type == ElementEnum::Face);
            CHECK(attributes.front().component_count == 1);
        }
        CHECK(names == std::set<std::string> { core::pathUtf8(nas.filename()), core::pathUtf8(bdf.filename()) });
        REQUIRE(session.undoStack().undo());
        CHECK(session.query().listModels().empty());
        CHECK_FALSE(session.undoStack().canUndo());
    }

    SECTION("A parser error leaves the entire batch uncommitted")
    {
        const auto bad = writeDeck("GRID,371,,1.0oops,0,0\n", ".bdf");
        const auto job = start_import({ nas, bad });
        queue.take()();
        REQUIRE(job->state() == JobState::Failed);
        checkErrorLocation(job->error(), bad, 1, "GRID");
        CHECK(job->error().find("invalid coordinate for GRID 371: 1.0oops") != std::string::npos);
        CHECK_FALSE(session.model().writesPending());
        CHECK(session.query().listModels().empty());
        CHECK_FALSE(session.undoStack().canUndo());
    }

    SECTION("Cancellation from within a file leaves the batch uncommitted")
    {
        session.setTaskCallbacks({}, [&](Job& job, double progress, const std::string& label) {
            // 第二个文件的节点校验发生在批进度的后半段，且早于文件读完。
            if (progress > 0.5 && progress < 1.0 && label == "校验 Nastran 节点") {
                cancelled_during_read = true;
                job.cancel();
            }
        });
        const auto job = start_import({ nas, bdf });
        queue.take()();
        CHECK(cancelled_during_read.load());
        CHECK(job->state() == JobState::Cancelled);
        CHECK(job->error().empty());
        CHECK_FALSE(session.model().writesPending());
        CHECK(session.query().listModels().empty());
        CHECK_FALSE(session.undoStack().canUndo());
    }
}
#endif
