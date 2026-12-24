#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

#include "slic3r/Utils/SnapmakerHeads.hpp"

using namespace Slic3r;

namespace {

// A Snapmaker U1's print_task_config, as Moonraker answers the heads query: PETG in head 1, red PLA in head 2, an
// empty head 3 and black PLA in head 4, and the identity map a print leaves behind.
const char* heads_reply = R"({"result":{"eventtime":1.0,"status":{"print_task_config":{
    "filament_exist":[true,true,false,true],
    "filament_type":["PETG","PLA","NONE","PLA"],
    "filament_sub_type":["NONE","Matte","NONE","NONE"],
    "filament_color_rgba":["FFFFFFFF","D02020FF","00000000","101010FF"],
    "filament_vendor":["Generic","Snapmaker","NONE","Generic"],
    "extruder_map_table":[0,1,2,3,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0]}}}})";

SnapmakerHeadState read(const std::string& reply)
{
    SnapmakerHeadState state;
    std::string        error;
    REQUIRE(parse_snapmaker_heads(reply, state, error));
    CHECK(error.empty());
    return state;
}

} // namespace

TEST_CASE("A U1 reports each head's filament and its extruder map", "[Snapmaker][U1]")
{
    const SnapmakerHeadState state = read(heads_reply);

    REQUIRE(state.heads.size() == 4);
    CHECK(state.heads[0].loaded);
    CHECK(state.heads[0].type == "PETG");
    CHECK(state.heads[0].color == "#FFFFFF");
    CHECK(state.heads[1].type == "PLA MATTE");
    CHECK(state.heads[1].color == "#D02020");
    CHECK_FALSE(state.heads[2].loaded);
    CHECK(state.heads[2].type.empty());
    CHECK(state.heads[3].type == "PLA");
    CHECK(state.extruder_map.size() == 32);
    CHECK(state.extruder_map[3] == 3);

    SECTION("a reply that isn't one says so")
    {
        SnapmakerHeadState none;
        std::string        error;
        CHECK_FALSE(parse_snapmaker_heads(R"({"result":{"status":{}}})", none, error));
        CHECK_FALSE(error.empty());
        error.clear();
        CHECK_FALSE(parse_snapmaker_heads("not json", none, error));
        CHECK_FALSE(error.empty());
    }
}

// A U1 ran a print without its black parts: head 4 was still set to black PCTG, so filament_exist listed it as loaded,
// while its feeder waited for filament (KC-135 plate, 2026-12-23). The replies are that printer's.
TEST_CASE("A U1 head whose feeder is empty or failed is still offered, with a warning", "[Snapmaker][U1]")
{
    const std::string head_config = R"("print_task_config":{
        "filament_exist":[true,true,true,true],
        "filament_type":["PCTG","PCTG","PCTG","PCTG"],
        "filament_color_rgba":["8C9099FF","FFFFFFFF","F8F81CFF","000000FF"],
        "extruder_map_table":[0,1,2,3]})";
    const std::string fed = R"({"module_exist":true,"filament_detected":true,"channel_state":"load_finish","channel_error":"ok"})";
    auto reply = [&](const std::string& head_4) {
        return R"({"result":{"eventtime":1.0,"status":{)" + head_config + R"(,"filament_feed left":{"extruder0":)" + fed +
               R"(,"extruder1":)" + fed + R"(},"filament_feed right":{"extruder2":)" + fed + R"(,"extruder3":)" + head_4 + "}}}}";
    };

    SECTION("the feeder detects no filament")
    {
        const SnapmakerHeadState state = read(
            reply(R"({"module_exist":true,"filament_detected":false,"channel_state":"wait_insert","channel_error":"ok"})"));
        REQUIRE(state.heads.size() == 4);
        CHECK_FALSE(state.heads[0].feeder_empty);
        CHECK_FALSE(state.heads[1].feeder_empty);
        CHECK_FALSE(state.heads[2].feeder_empty);
        CHECK(state.heads[3].feeder_empty);
        CHECK(state.heads[3].loaded);
        // The filament keeps its own head: another head of its material would print the wrong colour.
        CHECK(default_snapmaker_heads(state, {{3, "PCTG", "#000000"}}) == std::vector<int>{3});
    }
    // The same head with a new spool in, while a piece of the old filament was still in the toolhead.
    SECTION("the feeder has filament but couldn't load it")
    {
        const SnapmakerHeadState state = read(reply(
            R"({"module_exist":true,"filament_detected":true,"channel_state":"preload_fail","channel_error":"residual_filament"})"));
        CHECK_FALSE(state.heads[2].feeder_error);
        CHECK(state.heads[3].feeder_error);
        CHECK_FALSE(state.heads[3].feeder_empty);
        CHECK(default_snapmaker_heads(state, {{3, "PCTG", "#000000"}}) == std::vector<int>{3});
    }
    SECTION("an empty feeder is only empty, whatever failed before")
    {
        const SnapmakerHead head = read(reply(R"({"module_exist":true,"filament_detected":false,"channel_error":"no_filament"})")).heads[3];
        CHECK(head.feeder_empty);
        CHECK_FALSE(head.feeder_error);
    }
    SECTION("no warning when every feeder is loaded or ready to load, or the head has no feeder")
    {
        for (const std::string& head_4 :
             {fed, std::string(R"({"module_exist":true,"filament_detected":true,"channel_state":"preload_finish","channel_error":"ok"})"),
              std::string(R"({"module_exist":true,"filament_detected":true})"),
              std::string(R"({"module_exist":false,"filament_detected":false,"channel_error":"general"})")}) {
            CAPTURE(head_4);
            const SnapmakerHead head = read(reply(head_4)).heads[3];
            CHECK_FALSE(head.feeder_empty);
            CHECK_FALSE(head.feeder_error);
        }
    }
    SECTION("no warning when the printer doesn't report its feeders")
    {
        for (const SnapmakerHead& head : read(R"({"result":{"status":{)" + head_config + R"(,"filament_feed left":{}}}})").heads)
            CHECK_FALSE(head.feeder_empty);
        for (const SnapmakerHead& head : read(heads_reply).heads)
            CHECK_FALSE(head.feeder_empty);
    }
    SECTION("the query asks for the feeders")
    {
        CHECK(snapmaker_heads_query_path() == "printer/objects/query?print_task_config&filament_feed%20left&filament_feed%20right");
    }
}

// Filament sync plan (2026-12-17): the slicer chooses the U1's heads. A tool takes a loaded head of its material,
// its own first, else the closest colour, then one of its family, and never a head of another material.
TEST_CASE("Each tool defaults to a loaded head of its material", "[Snapmaker][U1]")
{
    const SnapmakerHeadState state = read(heads_reply);

    SECTION("its own head when that holds the material")
    {
        CHECK(default_snapmaker_heads(state, {{0, "PETG", "#FFFFFF"}, {3, "PLA", "#000000"}}) == std::vector<int>{0, 3});
    }
    SECTION("else the head of its material, then of its family, with the closest colour")
    {
        CHECK(default_snapmaker_heads(state, {{0, "pla", "#000000"}}) == std::vector<int>{3});
        CHECK(default_snapmaker_heads(state, {{2, "PLA", "#FF0000"}}) == std::vector<int>{3});
        CHECK(default_snapmaker_heads(state, {{2, "PLA Matte", "#000000"}}) == std::vector<int>{1});
        // The material comes before the colour: a second PLA shares the PLA head rather than take the matte one.
        CHECK(default_snapmaker_heads(state, {{3, "PLA", "#000000"}, {2, "PLA", "#FF0000"}}) == std::vector<int>{3, 3});
        CHECK(default_snapmaker_heads(state, {{1, "PETG HF", "#000000"}}) == std::vector<int>{0});
    }
    SECTION("a head no earlier tool took first")
    {
        CHECK(default_snapmaker_heads(state, {{3, "PLA", "#000000"}, {0, "PLA", "#000000"}}) == std::vector<int>{3, 3});
        CHECK(default_snapmaker_heads(state, {{0, "PETG", "#FFFFFF"}, {1, "PETG", "#FFFFFF"}}) == std::vector<int>{0, 0});
    }
    SECTION("no head when none holds the material, never another material or an empty head")
    {
        CHECK(default_snapmaker_heads(state, {{2, "ABS", "#000000"}}) == std::vector<int>{-1});
        CHECK(default_snapmaker_heads(state, {{0, "PCTG", "#FFFFFF"}}) == std::vector<int>{-1});
        CHECK(default_snapmaker_heads(state, {{1, "PLA-CF", "#000000"}}) == std::vector<int>{-1});
        CHECK(default_snapmaker_heads(state, {{2, "", "#000000"}}) == std::vector<int>{-1});
    }
}

// A U1 checks, loads and purges only the heads marked used, and a plain print start marks none (KC-135 plate, 2026-12-23).
TEST_CASE("The extruder map is set one tool per line, its heads marked used, and read back", "[Snapmaker][U1]")
{
    const std::vector<std::pair<int, int>> tool_heads = {{0, 3}, {1, 0}};
    const std::string                      script     = build_snapmaker_extruder_map_script(tool_heads);

    CHECK(script == "SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=0 MAP_EXTRUDER=3\nSET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=1 MAP_EXTRUDER=0\n"
                    "SET_PRINT_USED_EXTRUDERS EXTRUDERS=0,3");
    // Two tools on one head use one head.
    CHECK(build_snapmaker_extruder_map_script({{1, 2}, {3, 2}}) ==
          "SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=1 MAP_EXTRUDER=2\nSET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=3 MAP_EXTRUDER=2\n"
          "SET_PRINT_USED_EXTRUDERS EXTRUDERS=2");
    CHECK(parse_snapmaker_extruder_map_script(script) == tool_heads);
    CHECK(build_snapmaker_extruder_map_script({}).empty());

    CHECK(snapmaker_extruder_map_matches({3, 0, 2, 3}, tool_heads));
    CHECK_FALSE(snapmaker_extruder_map_matches({0, 1, 2, 3}, tool_heads));
    CHECK_FALSE(snapmaker_extruder_map_matches({3}, tool_heads));
    CHECK(snapmaker_extruder_map_matches({}, {}));
}
