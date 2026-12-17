#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/MaterialType.hpp"
#include "slic3r/Utils/QidiBox.hpp"

using namespace Slic3r;

namespace {

// An excerpt of a QIDI Plus 4's config/officiall_filas_list.cfg, with a material the owner added (fila69).
const char* filament_list = R"([fila1]
filament                       = PLA
type                           = PLA

[fila2]
filament                       = PLA Matte
type                           = PLA

[fila11]
filament                       = ABS
type                           = ABS

[fila41]
filament                       = PETG
type                           = PETG

[fila69]
filament                       = Nylon Kevlar
type                           = PAKV

[colordict]
1                              = #FAFAFA
2                              = #060606
5                              = #63E492
)";

// A Moonraker reply to qidi_box_query_path() for one Box: slot 0 holds black PAKV, slot 1 is empty, slot 2 holds
// green ABS, slot 3 holds white PLA Matte. Tool 0 loads slot 0 and tool 3 slot 3, as QIDI ships them.
std::string box_reply(const std::string& enable_box = "1")
{
    return R"({"result":{"status":{"save_variables":{"variables":{
        "box_count": 1, "enable_box": )" + enable_box + R"(,
        "filament_slot0": 69, "color_slot0": 2, "vendor_slot0": 0,
        "filament_slot1": 1,  "color_slot1": 1, "vendor_slot1": 0,
        "filament_slot2": 11, "color_slot2": 5, "vendor_slot2": 0,
        "filament_slot3": 2,  "color_slot3": 1, "vendor_slot3": 1,
        "value_t0": "slot0", "value_t1": "slot1", "value_t2": "slot2", "value_t3": "slot3",
        "value_t4": "slot-1", "value_t5": "", "value_t6": "slot9"}},
        "box_stepper slot0": {"runout_button": 0},
        "box_stepper slot1": {"runout_button": 1},
        "box_stepper slot2": {"runout_button": 0},
        "box_stepper slot3": {"runout_button": 0}}}})";
}

QidiBoxState read_box(const std::string& reply)
{
    QidiBoxState state;
    std::string  error;
    REQUIRE(parse_qidi_box_status(reply, parse_qidi_filament_list(filament_list), state, error));
    return state;
}

std::vector<int> tools_of(const std::string& gcode)
{
    std::istringstream stream(gcode);
    return read_qidi_gcode_tools(stream);
}

QidiGcodeStart start_of(const std::string& gcode)
{
    std::istringstream stream(gcode);
    return read_qidi_gcode_start(stream);
}

// A reply from the owner's Plus 4 once it matches by material (2026-12-17): two Boxes, the first holding black
// PAKV (slot 0), PLA saved as loaded but out of the sensor's reach (slot 1), PAKV again (slot 2) and PETG whose
// saved state says empty (slot 3). The second Box's slot 4 holds ABS. It last loaded slot 2.
std::string material_match_reply()
{
    return R"({"result":{"status":{"save_variables":{"variables":{
        "box_count": 2, "enable_box": 1, "last_load_slot": "slot2",
        "filament_slot0": 69, "color_slot0": 2, "slot0": 1,
        "filament_slot1": 1,  "color_slot1": 1, "slot1": 2,
        "filament_slot2": 69, "color_slot2": 5, "slot2": 1,
        "filament_slot3": 41, "color_slot3": 1, "slot3": 0,
        "filament_slot4": 11, "color_slot4": 1, "slot4": 1,
        "value_t0": "slot2"}},
        "gcode_macro _CODEX_BOX_MATERIALS": {"types": {"1": "PLA", "11": "ABS", "41": "PETG", "69": "PAKV"}},
        "box_stepper slot0": {"runout_button": 0},
        "box_stepper slot1": {"runout_button": 1},
        "box_stepper slot2": {"runout_button": 0},
        "box_stepper slot3": {"runout_button": 0},
        "box_stepper slot4": {"runout_button": 0}}}})";
}

} // namespace

TEST_CASE("QIDI's filament list gives each material's name and type, and each colour", "[QidiBox]")
{
    const QidiFilamentList list = parse_qidi_filament_list(filament_list);
    CHECK(list.names.at(2) == "PLA Matte");
    CHECK(list.types.at(2) == "PLA");
    CHECK(list.types.at(69) == "PAKV");
    CHECK(list.colors.at(5) == "#63E492");
    CHECK(list.colors.size() == 3);
}

TEST_CASE("A Box reply gives each slot's material, colour and spool, and the slot each tool loads", "[QidiBox]")
{
    const QidiBoxState box = read_box(box_reply());
    CHECK(box.reported);
    CHECK(box.box_count == 1);
    CHECK(box.enable_box);
    REQUIRE(box.slots.size() == 4);

    CHECK(box.slots[0].has_filament);
    CHECK(box.slots[0].name == "Nylon Kevlar");
    CHECK(box.slots[0].type == "PAKV");
    CHECK(box.slots[0].color == "#060606");
    CHECK_FALSE(box.slots[1].has_filament);
    CHECK(box.slots[2].type == "ABS");
    CHECK(box.slots[3].name == "PLA Matte");
    CHECK(box.slots[3].type == "PLA");
    CHECK(box.slots[3].vendor == 1);

    // 'slot-1' and an empty value name no slot, and slot9 isn't one of this Box's.
    CHECK(box.tool_slots == std::map<int, int>{{0, 0}, {1, 1}, {2, 2}, {3, 3}});
}

TEST_CASE("A slot newer firmware rewrote names its material and colour itself", "[QidiBox]")
{
    const std::string reply = R"({"result":{"status":{
        "save_variables":{"variables":{"box_count":1,"filament_slot0":"QD_0_1_41","color_slot0":["0A7F3C"],"slot0":1}},
        "multi_color_controller":{"box":{"box0_filament_info_0_filament_type":"PETG"}}}}})";
    const QidiBoxState box = read_box(reply);
    REQUIRE(box.slots.size() == 4);
    // Without runout sensors in the reply, the saved slot state says whether a slot holds filament.
    CHECK(box.slots[0].has_filament);
    CHECK(box.slots[0].type == "PETG");
    CHECK(box.slots[0].color == "0A7F3C");
    CHECK(qidi_display_color(box.slots[0].color) == "#0A7F3C");
    CHECK_FALSE(box.slots[1].has_filament);
}

TEST_CASE("A printer without Box variables, or with the Box switched off, says so", "[QidiBox]")
{
    const QidiBoxState no_box = read_box(R"({"result":{"status":{"save_variables":{"variables":{}}}}})");
    CHECK_FALSE(no_box.reported);

    const QidiBoxState off = read_box(box_reply("0"));
    CHECK(off.reported);
    CHECK_FALSE(off.enable_box);
}

TEST_CASE("A reply that isn't a Box reply is refused", "[QidiBox]")
{
    const std::string reply = GENERATE(as<std::string>{}, "", "not json", R"({"result":{}})",
                                       R"({"result":{"status":{"save_variables":{"variables":[]}}}})",
                                       R"({"result":{"status":{"save_variables":{"variables":{"box_count":"one"}}}}})");
    CAPTURE(reply);
    QidiBoxState state;
    std::string  error;
    CHECK_FALSE(parse_qidi_box_status(reply, {}, state, error));
    CHECK_FALSE(error.empty());
    CHECK(state.slots.empty());
}

TEST_CASE("Box slots are named as on the printer's screen", "[QidiBox]")
{
    CHECK(qidi_slot_label(0) == "1A");
    CHECK(qidi_slot_label(5) == "2B");
    CHECK(qidi_slot_label(15) == "4D");
    CHECK(qidi_slot_label(16).empty());
    CHECK(qidi_slot_label(-1).empty());
}

TEST_CASE("QIDI's materials are grouped into families, keeping reinforced ones apart", "[QidiBox]")
{
    // Until 2026-12-17 the Qidi family took any name containing PA as PA, so a Nylon Kevlar slot synced to a
    // PA preset (filament sync plan).
    CHECK(MaterialType::family("PAKV") == "PAKV");
    CHECK(MaterialType::family("pa12_cf") == "PA-CF");
    CHECK(MaterialType::family("PLA Matte") == "PLA");
    CHECK(MaterialType::family("PET-CG") == "PET-CF");
    CHECK(MaterialType::family("PETG") == "PETG");
    CHECK(MaterialType::family("PCTG") == "PCTG");
}

TEST_CASE("A job's tools are the EXTRUDER of its PRINT_START and its T commands", "[QidiBox]")
{
    // Qidi's start G-code, with the config block's copy of it as a comment at the end.
    CHECK(tools_of("PRINT_START BED=100 HOTEND=250 EXTRUDER=0\nT0\nG1 X1\nT2\nUNLOAD_T2\nT0\nM104 T1 S200\n"
                   "; machine_start_gcode = PRINT_START EXTRUDER=[initial_no_support_extruder]\n") == std::vector<int>{0, 2});
    // A preset that loads a fixed tool for a one-filament job.
    CHECK(tools_of("print_start bed=100 extruder=3 hotend=250\nG28\n") == std::vector<int>{3});
    // A raft printed with filament 1 before filament 3.
    CHECK(tools_of("PRINT_START EXTRUDER=2\nT0\nT2\n") == std::vector<int>{2, 0});
    // Only the first PRINT_START counts; a placeholder or a tool past the firmware's last is no tool.
    CHECK(tools_of("PRINT_START EXTRUDER=1\nPRINT_START EXTRUDER=2\nT16\nT\nTA\n") == std::vector<int>{1});
    CHECK(tools_of("PRINT_START EXTRUDER=[initial_no_support_extruder]\n").empty());
}

TEST_CASE("A job's start can name its material for the printer to match", "[QidiBox]")
{
    // The owner's Plus 4 presets since 2026-12-17; the config block's copy is a comment.
    const QidiGcodeStart matched = start_of("PRINT_START BED=100 HOTEND=280 CHAMBER=50 MATERIAL=PAKV\nG28\nT1\nT0\n"
                                            "; machine_start_gcode = PRINT_START MATERIAL={filament_type[initial_tool]}\n");
    CHECK(matched.material == "PAKV");
    CHECK(matched.tools == std::vector<int>{1, 0});
    CHECK(matched.first_tool == 1);
    // QIDI's own start G-code names a tool and no material.
    const QidiGcodeStart stock = start_of("PRINT_START BED=100 HOTEND=250 EXTRUDER=0\nT0\n");
    CHECK(stock.material.empty());
    CHECK(stock.first_tool == 0);
    // A placeholder left unfilled names no material.
    CHECK(start_of("PRINT_START MATERIAL={filament_type[0]}\n").material.empty());
    CHECK(start_of("PRINT_START MATERIAL=[filament_type]\n").material.empty());
    CHECK(start_of("PRINT_START MATERIAL=\n").material.empty());
}

TEST_CASE("A printer with the material table reports each slot's type in it, and its saved state", "[QidiBox]")
{
    const QidiBoxState box = read_box(material_match_reply());
    CHECK(box.matches_material);
    CHECK(box.last_load_slot == 2);
    REQUIRE(box.slots.size() == 8);
    CHECK(box.slots[0].printer_type == "PAKV");
    CHECK(box.slots[1].printer_type == "PLA");
    CHECK(box.slots[1].saved_state == 2);
    CHECK_FALSE(box.slots[1].has_filament); // The sensor wins for what Tinman shows
    CHECK(box.slots[3].saved_state == 0);
    CHECK(box.slots[5].printer_type.empty()); // The printer saved no filament for it
    // Without the table, the printer doesn't match by material.
    CHECK_FALSE(read_box(box_reply()).matches_material);
    CHECK(read_box(box_reply()).last_load_slot == -1);
}

TEST_CASE("The slot a printer matching by material loads is the one its PRINT_START picks", "[QidiBox]")
{
    const QidiBoxState box = read_box(material_match_reply());
    // Two slots hold PAKV: the one it loaded last wins, whatever the case of the job's material.
    CHECK(qidi_printer_material_slot(box, "PAKV") == 2);
    CHECK(qidi_printer_material_slot(box, "pakv") == 2);
    QidiBoxState other = box;
    other.last_load_slot = 3;
    CHECK(qidi_printer_material_slot(other, "PAKV") == 0);
    // The saved state counts, not the sensor: slot 1 reads empty but is saved as loaded.
    CHECK(qidi_printer_material_slot(box, "PLA") == 1);
    // A slot saved as empty, a slot past the first Box, and an unknown material find nothing.
    CHECK(qidi_printer_material_slot(box, "PETG") == -1);
    CHECK(qidi_printer_material_slot(box, "ABS") == -1);
    CHECK(qidi_printer_material_slot(box, "PC-PBT") == -1);
    CHECK(qidi_printer_material_slot(box, "") == -1);
}

TEST_CASE("A tool keeps the slot it loads when that slot holds its material", "[QidiBox]")
{
    const QidiBoxState box = read_box(box_reply());
    // Tool 3 loads slot 3, which holds PLA; another PLA slot of a closer colour doesn't move it.
    CHECK(default_qidi_tool_slots(box, {{3, "PLA", "#060606"}}) == std::vector<int>{3});
    // Tool 0 loads slot 0, which holds PAKV: a PAKV filament keeps it.
    CHECK(default_qidi_tool_slots(box, {{0, "pakv", "#000000"}}) == std::vector<int>{0});
    // PAKV is Kevlar-filled nylon, kept apart from plain PA as the other reinforced materials are (filament sync plan,
    // 2026-12-17: PA-family names must not collapse to "PA"), so a PA filament gets no slot here.
    CHECK(default_qidi_tool_slots(box, {{0, "PA", "#000000"}}) == std::vector<int>{-1});
}

// The 2026-12-17 Qidi Plus 4 report: the ABS preset loaded tool 3, which loaded slot 4 (3 in the firmware's count),
// but the ABS was in slot 3.
TEST_CASE("A tool whose slot holds another material, or nothing, gets a slot that holds its own", "[QidiBox]")
{
    const QidiBoxState box = read_box(box_reply());
    CHECK(default_qidi_tool_slots(box, {{3, "ABS", "#00FF00"}}) == std::vector<int>{2});
    CHECK(default_qidi_tool_slots(box, {{1, "ABS", ""}}) == std::vector<int>{2});
}

TEST_CASE("A slot of the same type comes before one of the same family, and the closest colour wins", "[QidiBox]")
{
    QidiBoxState box;
    box.box_count = 1;
    box.slots     = {{0, true, 0, 0, "PETG", "PETG", "#FF0000"},
                     {1, true, 0, 0, "PETG", "PETG", "#00FF00"},
                     {2, true, 0, 0, "PETG-CF", "PETG-CF", "#00FF00"},
                     {3, true, 0, 0, "PA", "PA", "#00FF00"}};
    CHECK(default_qidi_tool_slots(box, {{0, "PETG", "#10E010"}}) == std::vector<int>{1});
    CHECK(default_qidi_tool_slots(box, {{0, "PETG", "#E01010"}}) == std::vector<int>{0});
    CHECK(default_qidi_tool_slots(box, {{0, "PETG-CF", "#FF0000"}}) == std::vector<int>{2});
    // Nylon is PA by another name.
    CHECK(default_qidi_tool_slots(box, {{0, "Nylon", "#FF0000"}}) == std::vector<int>{3});
    // Two green PETG filaments get a slot each, the second taking the other PETG slot.
    CHECK(default_qidi_tool_slots(box, {{0, "PETG", "#00FF00"}, {1, "PETG", "#00FF00"}}) == std::vector<int>{1, 0});
    // With one slot for two filaments, both load it.
    CHECK(default_qidi_tool_slots(box, {{0, "PA", ""}, {1, "PA", ""}}) == std::vector<int>{3, 3});
}

TEST_CASE("A tool gets no slot when no loaded slot holds its material", "[QidiBox]")
{
    const QidiBoxState box = read_box(box_reply());
    CHECK(default_qidi_tool_slots(box, {{1, "TPU", "#FFFFFF"}}) == std::vector<int>{-1});
    // A tool of unknown material keeps a loaded slot, and gets none otherwise.
    CHECK(default_qidi_tool_slots(box, {{2, "", ""}, {1, "", ""}}) == std::vector<int>{2, -1});
}

TEST_CASE("Saving the Box slots turns the Box on, then sets each tool's slot", "[QidiBox]")
{
    CHECK(build_qidi_box_script({{3, 2}}, false) == "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
                                                    "SAVE_VARIABLE VARIABLE=value_t3 VALUE=\"'slot2'\"");
    CHECK(build_qidi_box_script({{0, 0}, {2, 5}}, false) == "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
                                                            "SAVE_VARIABLE VARIABLE=value_t0 VALUE=\"'slot0'\"\n"
                                                            "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot5'\"");
    // The external spool only switches the Box off.
    CHECK(build_qidi_box_script({{0, 0}}, true) == "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
    // Nothing to save when no pair is a tool and slot the firmware has.
    CHECK(build_qidi_box_script({{16, 0}, {0, 16}, {-1, 1}}, false).empty());
    CHECK(build_qidi_box_script({}, false).empty());
}
