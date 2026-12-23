#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCode/WipeTowerEstimate.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

// One print with nozzles of different sizes: every tool of a tool changer has a nozzle of its own.

namespace {

using Items = std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem>;

// A tool changer with one filament per tool, and line widths in mm made for a 0.4 mm nozzle.
DynamicPrintConfig tool_changer_config(const std::vector<double> &nozzles, Items extra = {})
{
    std::string diameters, ids, variants, heights;
    for (size_t i = 0; i < nozzles.size(); ++i) {
        const std::string comma = i == 0 ? "" : ",";
        std::ostringstream diameter;
        diameter << nozzles[i];
        diameters += comma + diameter.str();
        ids += comma + std::to_string(i + 1);
        variants += comma + "Direct Drive Standard";
        heights += comma + "0";
    }
    DynamicPrintConfig config = multifilament_config((unsigned int) nozzles.size());
    config.set_num_extruders((unsigned int) nozzles.size());
    config.set_deserialize_strict({
        { "single_extruder_multi_material",   false },
        { "nozzle_diameter",                  diameters },
        { "printer_extruder_id",              ids },
        { "printer_extruder_variant",         variants },
        { "extruder_printable_height",        heights },
        { "filament_map_mode",                "Manual" },
        { "filament_map",                     ids },
        { "layer_height",                     0.2 },
        { "initial_layer_print_height",       0.2 },
        { "line_width",                       0.42 },
        { "initial_layer_line_width",         0.5 },
        { "outer_wall_line_width",            0.42 },
        { "inner_wall_line_width",            0.45 },
        { "top_surface_line_width",           0.42 },
        { "sparse_infill_line_width",         0.45 },
        { "internal_solid_infill_line_width", 0.42 },
        { "support_line_width",               0.42 },
        { "wall_generator",                   "classic" },
        { "sparse_infill_pattern",            "grid" },
        { "sparse_infill_density",            "20%" },
        { "wipe_tower_x",                     50 },
        { "wipe_tower_y",                     50 },
        { "layer_change_gcode",               "G92 E0" }, // validate() asks for it with relative extrusion
    });
    size_flush_to_nozzles(config);
    if (extra.size() > 0)
        config.set_deserialize_strict(extra);
    return config;
}

// The same widths in percent, which follow the nozzle by themselves.
const Items percent_widths {
    { "line_width",               "105%" }, { "initial_layer_line_width", "120%" }, { "outer_wall_line_width",            "105%" },
    { "inner_wall_line_width",    "110%" }, { "top_surface_line_width",   "105%" }, { "internal_solid_infill_line_width", "105%" },
    { "sparse_infill_line_width", "110%" }, { "support_line_width",       "105%" },
};

// Per tool and feature, how much of the path is printed at each width (rounded to 0.01 mm).
using Widths = std::map<std::pair<int, ExtrusionRole>, std::map<double, double>>;

struct Sliced
{
    std::string          gcode;
    GCodeProcessorResult result;

    Widths widths() const
    {
        Widths out;
        for (size_t i = 1; i < result.moves.size(); ++i)
            if (const auto &move = result.moves[i]; move.type == EMoveType::Extrude)
                out[{ int(move.extruder_id), move.extrusion_role }][std::round(100. * move.width) / 100.] +=
                    (move.position - result.moves[i - 1].position).head<2>().norm();
        return out;
    }

    // The width most of the feature is printed at by the tool; 0 when it does not print it.
    double width(int tool, ExtrusionRole role) const
    {
        const Widths all = this->widths();
        const auto   it  = all.find({ tool, role });
        if (it == all.end())
            return 0.;
        return std::max_element(it->second.begin(), it->second.end(), [](const auto &a, const auto &b) { return a.second < b.second; })->first;
    }

    std::set<int> tools(ExtrusionRole role) const
    {
        std::set<int> out;
        for (const auto &[key, lengths] : this->widths())
            if (key.second == role)
                out.insert(key.first);
        return out;
    }
};

// A second apply lets the prime tower see all filaments, see slice_with_prime_tower() in test_wipe_tower.cpp.
void slice_twice_applied(const DynamicPrintConfig &config, TriangleMesh mesh, Sliced &out)
{
    Print print;
    Model model;
    init_print({ std::move(mesh) }, print, model, config);
    print.apply(model, config);
    out.gcode = gcode(print, &out.result);
}

const PrintRegionConfig &first_region(const Print &print) { return print.objects().front()->all_regions().front().get().config(); }

// The first command that differs between two G-codes, comments aside; empty when none does.
std::string first_difference(const std::string &first, const std::string &second)
{
    std::istringstream a(first), b(second);
    const auto next = [](std::istringstream &in) {
        for (std::string line; std::getline(in, line);)
            if (line = line.substr(0, line.find(';')); ! line.empty())
                return line;
        return std::string("end of file");
    };
    for (size_t i = 1; ; ++i) {
        const std::string line_a = next(a), line_b = next(b);
        if (line_a != line_b)
            return "command " + std::to_string(i) + ": " + line_a + " | " + line_b;
        if (line_a == "end of file")
            return "";
    }
}

bool warns(const Print &print, const std::string &opt_key)
{
    std::vector<StringObjectException> warnings;
    const StringObjectException        error = print.validate(&warnings);
    CHECK(error.string == "");
    return std::any_of(warnings.begin(), warnings.end(), [&opt_key](const StringObjectException &warning) { return warning.opt_key == opt_key; });
}

} // namespace

TEST_CASE("Line widths in mm turn into percents of the nozzle they were made for", "[MixedNozzles]")
{
    DynamicPrintConfig config = tool_changer_config({ 0.4, 0.8 }, { { "top_surface_line_width", "110%" }, { "support_line_width", 0 } });
    CHECK(line_width_reference_nozzle(config) == 0.);
    config.set_deserialize_strict({ { "line_width_nozzle_diameter", 0.4 } });
    CHECK(line_width_reference_nozzle(config) == 0.4);

    line_widths_to_nozzle_percent(config, 0.4);
    line_widths_to_nozzle_percent(config, 0.4); // percents are not converted again
    CHECK(config.option<ConfigOptionFloatOrPercent>("outer_wall_line_width")->percent);
    CHECK_THAT(config.get_abs_value("outer_wall_line_width", 0.4), Catch::Matchers::WithinAbs(0.42, 1e-9));
    CHECK_THAT(config.get_abs_value("outer_wall_line_width", 0.8), Catch::Matchers::WithinAbs(0.84, 1e-9));
    CHECK(config.opt_serialize("top_surface_line_width") == "110%");
    CHECK(config.get_abs_value("support_line_width", 0.8) == 0.); // automatic

    // Matching nozzles need no scaling.
    config.set_deserialize_strict({ { "nozzle_diameter", "0.8,0.8" } });
    CHECK(line_width_reference_nozzle(config) == 0.);
}

TEST_CASE("With nozzles of different sizes each feature is as wide as its nozzle calls for", "[MixedNozzles]")
{
    const bool scale = GENERATE(false, true);
    CAPTURE(scale);
    const DynamicPrintConfig config = tool_changer_config({ 0.4, 0.4, 0.8, 0.4 }, {
        { "line_width_nozzle_diameter", scale ? 0.4 : 0. },
        { "sparse_infill_filament_id",  3 },
    });
    Sliced sliced;
    slice_twice_applied(config, cube(20), sliced);

    CHECK(sliced.width(0, erExternalPerimeter) == 0.42);
    CHECK(sliced.width(0, erPerimeter) == 0.45);
    CHECK(sliced.tools(erInternalInfill) == std::set<int>{ 2 });
    CHECK(sliced.width(2, erInternalInfill) == (scale ? 0.9 : 0.45));
    // The file keeps the widths as they were set.
    CHECK_THAT(sliced.gcode, Catch::Matchers::ContainsSubstring("; sparse_infill_line_width = 0.45\n"));
    CHECK_THAT(sliced.gcode, Catch::Matchers::ContainsSubstring("; outer_wall_line_width = 0.42\n"));
}

TEST_CASE("A feature with a filament of its own is sized for that filament's nozzle", "[MixedNozzles]")
{
    // 0.8 mm lines are twice as wide as the 0.42, 0.45 and, on the first layer, 0.5 mm set for 0.4 mm.
    const auto [key, role, width] = GENERATE(table<std::string, ExtrusionRole, double>({
        { "outer_wall_filament_id",     erExternalPerimeter, 0.84 },
        { "inner_wall_filament_id",     erPerimeter,         0.9 },
        { "sparse_infill_filament_id",  erInternalInfill,    0.9 },
        { "internal_solid_filament_id", erSolidInfill,       0.84 },
        { "top_surface_filament_id",    erTopSolidInfill,    0.84 },
        { "bottom_surface_filament_id", erBottomSurface,     1. },
    }));
    CAPTURE(key);
    DynamicPrintConfig config = tool_changer_config({ 0.4, 0.8 }, { { "line_width_nozzle_diameter", 0.4 } });
    config.set_deserialize_strict(key, "2");
    Sliced sliced;
    slice_twice_applied(config, cube(20), sliced);
    CHECK(sliced.tools(role) == std::set<int>{ 1 });
    // Solid surfaces stretch their lines a little to fill the area.
    CHECK_THAT(sliced.width(1, role), Catch::Matchers::WithinAbs(width, 0.05));
}

TEST_CASE("Widths set on an object, a part or a height range follow the nozzle too", "[MixedNozzles]")
{
    const DynamicPrintConfig config = tool_changer_config({ 0.4, 0.8 }, { { "line_width_nozzle_diameter", 0.4 } });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    ModelObject *object = model.objects.front();
    object->config.set_key_value("line_width", new ConfigOptionFloatOrPercent(0.44, false));
    object->config.set_key_value("support_line_width", new ConfigOptionFloatOrPercent(0.36, false));
    object->volumes.front()->config.set_key_value("outer_wall_line_width", new ConfigOptionFloatOrPercent(0.4, false));
    DynamicPrintConfig range;
    range.set_deserialize_strict({ { "layer_height", 0.2 }, { "inner_wall_line_width", 0.5 } });
    object->layer_config_ranges[{ 5., 10. }].assign_config(std::move(range));
    print.apply(model, config);

    const PrintObject &printed = *print.objects().front();
    CHECK_THAT(printed.config().line_width.get_abs_value(0.8), Catch::Matchers::WithinAbs(0.88, 1e-9));
    CHECK_THAT(printed.config().support_line_width.get_abs_value(0.8), Catch::Matchers::WithinAbs(0.72, 1e-9));
    REQUIRE(printed.num_printing_regions() == 2);
    std::set<double> inner_walls;
    for (const PrintRegion &region : printed.all_regions()) {
        CHECK_THAT(region.config().outer_wall_line_width.get_abs_value(0.8), Catch::Matchers::WithinAbs(0.8, 1e-9));
        inner_walls.insert(std::round(100. * region.config().inner_wall_line_width.get_abs_value(0.8)) / 100.);
    }
    CHECK(inner_walls == std::set<double>{ 0.9, 1. });
    // Slicing again with the same settings has nothing to redo.
    CHECK(print.apply(model, config) == PrintBase::APPLY_STATUS_UNCHANGED);
}

TEST_CASE("A nozzle of another size that prints nothing leaves the print as it is", "[MixedNozzles]")
{
    const std::string pattern   = GENERATE("grid", "concentric", "adaptivecubic", "lightning");
    const std::string generator = GENERATE("classic", "arachne");
    CAPTURE(pattern, generator);
    const auto slice_with = [&](double second_nozzle) {
        DynamicPrintConfig config = tool_changer_config({ 0.4, second_nozzle }, percent_widths);
        config.set_deserialize_strict({ { "sparse_infill_pattern", pattern }, { "wall_generator", generator } });
        return Test::slice({ cube(20) }, config);
    };
    const std::string matching = slice_with(0.4);
    CHECK(first_difference(matching, slice_with(0.8)) == "");
    CHECK(first_difference(matching, slice_with(0.2)) == "");
}

TEST_CASE("Support on the default filament is printed with the nozzle its lines are sized for", "[MixedNozzles][SupportMaterial]")
{
    const std::string type = GENERATE("normal(auto)", "tree(auto)");
    CAPTURE(type);
    // The walls and all solid infill are printed with the second filament's 0.8 mm nozzle, sparse infill with the first's.
    DynamicPrintConfig config = tool_changer_config({ 0.4, 0.8 }, {
        { "line_width_nozzle_diameter", 0.4 },
        { "enable_support",             true },
        { "support_type",               type },
        { "support_style",              type == "tree(auto)" ? "organic" : "default" },
        { "tree_support_tip_diameter",  0.8 },
        { "outer_wall_filament_id",     2 },
        { "inner_wall_filament_id",     2 },
        { "internal_solid_filament_id", 2 },
        { "top_surface_filament_id",    2 },
        { "bottom_surface_filament_id", 2 },
        { "sparse_infill_filament_id",  1 },
    });
    Print print;
    Model model;
    init_print({ mesh(TestMesh::overhang) }, print, model, config);
    CHECK(print.objects().front()->config().support_filament == 2);
    CHECK(print.objects().front()->config().support_interface_filament == 2);
    // The first apply does not know all filaments of the plate yet, the third has nothing to change.
    print.apply(model, config);
    CHECK(print.apply(model, config) == PrintBase::APPLY_STATUS_UNCHANGED);

    // Organic tips of 0.8 mm are too thin for lines of 0.84 mm, which validate() refuses: they grow with the lines.
    CHECK(print.objects().front()->config().tree_support_tip_diameter.value == Catch::Approx(0.84));
    CHECK(print.validate().string == "");

    Sliced sliced;
    sliced.gcode = gcode(print, &sliced.result);
    CHECK(sliced.tools(erSupportMaterial) == std::set<int>{ 1 });
    // 0.42 mm made for 0.4 mm, on a nozzle twice as big; 0.5 mm on the first layer.
    std::map<double, double> support_widths = sliced.widths()[{ 1, erSupportMaterial }];
    CHECK(support_widths.count(0.84) == 1);
    support_widths.erase(0.84);
    support_widths.erase(1.);
    CHECK(support_widths.empty());

    // It follows the part's own filament, also when only that changes, and a chosen support filament stays.
    model.objects.front()->volumes.front()->config.set_key_value("outer_wall_filament_id", new ConfigOptionInt(1));
    print.apply(model, config);
    CHECK(first_region(print).outer_wall_filament_id == 1);
    CHECK(print.objects().front()->config().support_filament == 1);
    config.set_deserialize_strict({ { "support_filament", 2 } });
    print.apply(model, config);
    CHECK(print.objects().front()->config().support_filament == 2);
    CHECK(print.objects().front()->config().support_interface_filament == 1);

    // Without scaling, or with matching nozzles, "default" stays the current filament.
    config.set_deserialize_strict({ { "support_filament", 0 }, { "line_width_nozzle_diameter", 0 } });
    print.apply(model, config);
    CHECK(print.objects().front()->config().support_filament == 0);
    CHECK(print.objects().front()->config().support_interface_filament == 0);
    CHECK(print.objects().front()->config().tree_support_tip_diameter == 0.8);
    CHECK_FALSE(first_region(print).outer_wall_line_width.percent);
}

TEST_CASE("The prime tower has one line width, whichever tool comes last", "[MixedNozzles][WipeTower]")
{
    const std::string tower_type = GENERATE("type1", "type2");
    const bool        big_first  = GENERATE(false, true);
    CAPTURE(tower_type, big_first);
    // The third nozzle prints nothing and must not matter.
    const DynamicPrintConfig config = tool_changer_config({ big_first ? 0.8 : 0.4, big_first ? 0.4 : 0.8, 0.2 }, {
        { "line_width_nozzle_diameter", 0.4 },
        { "enable_prime_tower",         true },
        { "wipe_tower_type",            tower_type },
        { "sparse_infill_filament_id",  2 },
        { "layer_height",               0.16 },
    });
    CHECK_THAT(wipe_tower_nozzle_diameter(config, { 0, 1 }), Catch::Matchers::WithinAbs(std::sqrt(0.4 * 0.8), 1e-9));
    CHECK(wipe_tower_nozzle_diameter(config, { 0 }) == (big_first ? 0.8 : 0.4));

    Sliced sliced;
    slice_twice_applied(config, cube(20), sliced);
    // The tower announces its width in the line after its feature.
    std::istringstream lines(sliced.gcode);
    std::set<double>   widths;
    for (std::string line; std::getline(lines, line);)
        if (line.find("Prime tower") != std::string::npos && std::getline(lines, line))
            widths.insert(std::round(1000. * std::stod(line.substr(line.find(':', 1) + 1))) / 1000.);
    // 1.25 times the geometric mean of 0.4 and 0.8. The type 1 tower rams with lines twice as wide.
    CHECK(widths == (tower_type == "type1" ? std::set<double>{ 0.707, 1.414 } : std::set<double>{ 0.707 }));
}

TEST_CASE("A big infill nozzle combines as many layers as its lines are wide", "[MixedNozzles]")
{
    // Infill lines of 0.45 mm made for 0.4 mm are 0.9 mm wide with the 0.8 mm nozzle, or stay at 0.45 mm.
    const bool scaled = GENERATE(true, false);
    CAPTURE(scaled);
    const DynamicPrintConfig config = tool_changer_config({ 0.4, 0.8 }, {
        { "line_width_nozzle_diameter",          scaled ? 0.4 : 0. },
        { "sparse_infill_line_width",            0.45 },
        { "sparse_infill_filament_id",           2 },
        { "infill_combination",                  true },
        { "infill_combination_max_layer_height", scaled ? "75%" : "100%" },
    });
    Sliced sliced;
    slice_twice_applied(config, cube(20), sliced);
    float highest = 0.f;
    for (const auto &move : sliced.result.moves)
        if (move.type == EMoveType::Extrude && move.extrusion_role == erInternalInfill) {
            CHECK(move.extruder_id == 1);
            highest = std::max(highest, move.height);
        }
    CHECK_THAT(highest, Catch::Matchers::WithinAbs(scaled ? 0.6 : 0.4, 1e-3)); // layers of 0.2 mm
}

TEST_CASE("Infill is not used for purging when the nozzles differ in size", "[MixedNozzles][WipeTower]")
{
    const double second_nozzle = GENERATE(0.4, 0.8);
    CAPTURE(second_nozzle);
    const DynamicPrintConfig config = tool_changer_config({ 0.4, second_nozzle }, {
        { "line_width_nozzle_diameter", 0.4 },
        { "enable_prime_tower",         true },
        { "flush_into_infill",          true },
        { "sparse_infill_filament_id",  2 },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    print.apply(model, config);
    CHECK(warns(print, "flush_into_infill") == (second_nozzle != 0.4));
    Sliced sliced;
    sliced.gcode = gcode(print, &sliced.result);
    if (second_nozzle != 0.4) {
        CHECK(sliced.tools(erInternalInfill) == std::set<int>{ 1 });
        CHECK(sliced.width(1, erInternalInfill) == 0.9);
    }
}

TEST_CASE("Validation says what does not suit nozzles of different sizes", "[MixedNozzles]")
{
    const auto check = [](Items extra, const std::string &opt_key) {
        const DynamicPrintConfig config = tool_changer_config({ 0.4, 0.8 }, extra);
        Print print;
        Model model;
        init_print({ mesh(TestMesh::overhang) }, print, model, config);
        return warns(print, opt_key);
    };
    // Widths in mm that every nozzle would print alike.
    CHECK(check({ { "sparse_infill_filament_id", 2 } }, "line_width_nozzle_diameter"));
    CHECK_FALSE(check({ { "sparse_infill_filament_id", 2 }, { "line_width_nozzle_diameter", 0.4 } }, "line_width_nozzle_diameter"));
    CHECK_FALSE(check({}, "line_width_nozzle_diameter")); // only one nozzle prints
    // Widths in percent need no scaling, but support on any tool does not fit them all.
    {
        DynamicPrintConfig config = tool_changer_config({ 0.4, 0.8 }, percent_widths);
        config.set_deserialize_strict({ { "sparse_infill_filament_id", 2 } });
        Print print;
        Model model;
        init_print({ mesh(TestMesh::overhang) }, print, model, config);
        CHECK_FALSE(warns(print, "line_width_nozzle_diameter"));
        config.set_deserialize_strict({ { "enable_support", true } });
        print.apply(model, config);
        CHECK(warns(print, "line_width_nozzle_diameter"));
        config.set_deserialize_strict({ { "line_width_nozzle_diameter", 0.4 } });
        print.apply(model, config);
        CHECK_FALSE(warns(print, "line_width_nozzle_diameter"));
    }
    // The layer height has to suit every nozzle in use.
    CHECK(check({ { "sparse_infill_filament_id", 2 }, { "min_layer_height", "0.08,0.25" }, { "max_layer_height", "0.3,0.6" } }, "layer_height"));
    CHECK_FALSE(check({ { "sparse_infill_filament_id", 2 }, { "min_layer_height", "0.08,0.15" }, { "max_layer_height", "0.3,0.6" } }, "layer_height"));
    CHECK_FALSE(check({ { "min_layer_height", "0.08,0.25" }, { "max_layer_height", "0.3,0.6" } }, "layer_height"));
}

TEST_CASE("Only a nozzle smaller than the widths were made for rams no faster than its volumetric limit", "[MixedNozzles][WipeTower]")
{
    // The Prusa INDX figures of 2026-12-23: a profile that rams at 30 mm3/s, with its limit lowered to 8 for a 0.25 nozzle.
    const auto [second_nozzle, made_for, second_flow] = GENERATE(table<double, double, double>({
        { 0.25, 0.4, 8. },
        { 0.25, 0., 30. },  // the widths are not scaled
        { 0.4, 0.4, 30. },  // all nozzles are the same size
        { 0.6, 0.4, 30. },
    }));
    CAPTURE(second_nozzle, made_for);
    Sliced sliced;
    slice_twice_applied(tool_changer_config({ 0.4, second_nozzle }, {
        { "line_width_nozzle_diameter",        made_for },
        { "layer_height",                      0.15 },
        { "enable_prime_tower",                true },
        { "sparse_infill_filament_id",         2 },
        { "filament_multitool_ramming",        "1,1" },
        { "filament_multitool_ramming_volume", "18,18" },
        { "filament_multitool_ramming_flow",   "30,30" },
        { "filament_max_volumetric_speed",     "8,8" },
    }), cube(20), sliced);

    // The fastest that each tool extrudes on the tower: its ramming.
    std::map<int, double> fastest;
    for (const auto &move : sliced.result.moves)
        if (move.type == EMoveType::Extrude && move.extrusion_role == erWipeTower)
            fastest[int(move.extruder_id)] = std::max(fastest[int(move.extruder_id)], double(move.volumetric_rate()));
    REQUIRE(fastest.size() == 2);
    CHECK_THAT(fastest[0], Catch::Matchers::WithinRel(30., 0.03));
    CHECK_THAT(fastest[1], Catch::Matchers::WithinRel(second_flow, 0.03));
}

TEST_CASE("The layer height warning names the nozzle's size in full", "[MixedNozzles]")
{
    const DynamicPrintConfig config = tool_changer_config({ 0.4, 0.25 }, {
        { "line_width_nozzle_diameter", 0.4 },
        { "sparse_infill_filament_id",  2 },
        { "min_layer_height",           "0.08,0.05" },
        { "max_layer_height",           "0.3,0.15" },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    std::vector<StringObjectException> warnings;
    CHECK(print.validate(&warnings).string == "");
    const auto it = std::find_if(warnings.begin(), warnings.end(), [](const StringObjectException &warning) { return warning.opt_key == "layer_height"; });
    REQUIRE(it != warnings.end());
    CHECK_THAT(it->string, Catch::Matchers::ContainsSubstring("0.20 mm is outside the range of the 0.25 mm nozzle (0.05 to 0.15 mm)"));
}

TEST_CASE("With layers of varying height, the warning is about the layers a nozzle really prints", "[MixedNozzles]")
{
    // The lower half has layers of 0.12 mm and the upper half has the process' 0.2 mm. The 0.25 nozzle prints the walls of one.
    const bool upper = GENERATE(false, true);
    CAPTURE(upper);
    const DynamicPrintConfig config = tool_changer_config({ 0.4, 0.25 }, {
        { "line_width_nozzle_diameter", 0.4 },
        { "min_layer_height",           "0.08,0.05" },
        { "max_layer_height",           "0.3,0.15" },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    ModelObject *object = model.objects.front();
    object->name = "Figure";
    DynamicPrintConfig thin, thick;
    thin.set_deserialize_strict({ { "layer_height", 0.12 }, { "outer_wall_filament_id", upper ? 1 : 2 } });
    thick.set_deserialize_strict({ { "layer_height", 0.2 }, { "outer_wall_filament_id", upper ? 2 : 1 } });
    object->layer_config_ranges[{ 0., 10. }].assign_config(std::move(thin));
    object->layer_config_ranges[{ 10., 20. }].assign_config(std::move(thick));
    print.apply(model, config);
    CHECK_FALSE(warns(print, "layer_height"));

    Sliced sliced;
    sliced.gcode = gcode(print, &sliced.result);
    CHECK(sliced.tools(erExternalPerimeter) == std::set<int>{ 0, 1 });
    std::string warning;
    for (const PrintStateBase::Warning &w : print.step_state_with_warnings(psGCodeExport).warnings)
        if (w.message_id == PrintStateBase::SlicingNozzleLayerHeightWarning)
            warning = w.message;
    if (upper) {
        CHECK_THAT(warning, Catch::Matchers::StartsWith("Figure: the 0.25 mm nozzle prints layers outside its range (0.05 to 0.15 mm), the first at Z 10."));
        CHECK_THAT(warning, Catch::Matchers::ContainsSubstring("(0.20 mm high)"));
        CHECK(std::count(warning.begin(), warning.end(), '\n') == 0);
    } else
        CHECK(warning == "");
}
