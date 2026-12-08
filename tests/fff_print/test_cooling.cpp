#include <catch2/catch_all.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "test_helpers.hpp"

#include <algorithm>
#include <cstddef>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

// The fan is held off for the first close_fan_the_first_x_layers layers, so an explicit
// fan-off command is emitted.
TEST_CASE("Fan is held off for the initial layers", "[Cooling]")
{
    const std::string gcode = slice({ cube(20) }, {
        { "cooling",                      true },
        { "close_fan_the_first_x_layers", 5 },
    });
    CHECK(gcode.find("M106 S0") != std::string::npos);
}

// The cooling pass resolves and strips its internal speed placeholders; none leak into
// the final G-code.
TEST_CASE("Cooling consumes its internal speed markers", "[Cooling]")
{
    const std::string gcode = slice({ cube(20) }, { { "layer_height", 0.2 } });
    CHECK(gcode.find(";_EXTRUDE_SET_SPEED") == std::string::npos);
}

TEST_CASE("Arc fitting remains active with overhang fan control", "[Cooling][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_arc_fitting",             "enabled" },
        { "enable_overhang_bridge_fan",     true },
        { "enable_overhang_speed",          true },
        { "initial_layer_print_height",     0.2 },
        { "layer_height",                   0.2 },
        { "slow_down_for_layer_cooling",    false },
    });
    config.set_key_value("fan_max_speed", new ConfigOptionFloats{20.0});
    config.set_key_value("fan_min_speed", new ConfigOptionFloats{20.0});
    config.set_key_value("overhang_fan_speed", new ConfigOptionInts{100});
    config.set_key_value("overhang_fan_threshold", new ConfigOptionEnumsGeneric{Overhang_threshold_2_4});
    config.set_key_value("layer_change_gcode", new ConfigOptionString{";TEST_LAYER=[layer_num]"});

    const auto has_arc_after_first_layer = [](const std::string &gcode) {
        std::istringstream input(gcode);
        std::string line;
        size_t layers_seen = 0;
        while (std::getline(input, line)) {
            if (line.rfind(";TEST_LAYER=", 0) == 0)
                ++layers_seen;
            else if (layers_seen > 1 && (line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0))
                return true;
        }
        return false;
    };
    const auto has_arc_with_overhang_fan = [](const std::string &gcode) {
        std::istringstream input(gcode);
        std::string line;
        bool overhang_fan_active = false;
        bool outer_wall = false;
        while (std::getline(input, line)) {
            if (line.rfind("M106 S255", 0) == 0)
                overhang_fan_active = true;
            else if (line.rfind("M106 S0", 0) == 0 || line.rfind("M107", 0) == 0)
                overhang_fan_active = false;
            else if (line.rfind(";TYPE:", 0) == 0)
                outer_wall = line == ";TYPE:Outer wall";
            else if (overhang_fan_active && outer_wall && (line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0))
                return true;
        }
        return false;
    };

    const std::string with_overhang_speed = slice({ make_cylinder(25.0, 10.0, 2.0 * PI / 72.0) }, config);
    CHECK(has_arc_after_first_layer(with_overhang_speed));

    config.set_deserialize_strict({ { "enable_overhang_speed", false } });
    const std::string without_overhang_speed = slice({ make_cylinder(25.0, 10.0, 2.0 * PI / 72.0) }, config);
    CHECK(has_arc_after_first_layer(without_overhang_speed));

    const std::string uniform_overhang_gcode = slice({ make_sphere(50.0, 2.0 * PI / 72.0) }, config);
    CHECK(has_arc_with_overhang_fan(uniform_overhang_gcode));
}

TEST_CASE("Overhang fan transitions do not depend on overhang speed", "[Cooling][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "bridge_speed",                   2.0 },
        { "enable_arc_fitting",             "disabled" },
        { "enable_overhang_bridge_fan",     true },
        { "enable_overhang_speed",          false },
        { "initial_layer_print_height",     0.3 },
        { "inner_wall_speed",              30.0 },
        { "layer_height",                   0.3 },
        { "outer_wall_speed",              30.0 },
        { "overhang_1_4_speed",            "30" },
        { "overhang_2_4_speed",            "29" },
        { "overhang_3_4_speed",             "6" },
        { "overhang_4_4_speed",             "3" },
        { "slow_down_for_layer_cooling",    false },
        { "slowdown_for_curled_perimeters", false },
    });
    config.set_key_value("fan_max_speed", new ConfigOptionFloats{20.0});
    config.set_key_value("fan_min_speed", new ConfigOptionFloats{20.0});
    config.set_key_value("overhang_fan_speed", new ConfigOptionInts{100});
    config.set_key_value("overhang_fan_threshold", new ConfigOptionEnumsGeneric{Overhang_threshold_2_4});
    config.set_key_value("layer_change_gcode", new ConfigOptionString{";TEST_LAYER_Z=[layer_z]"});

    const auto fan_commands = [](const std::string &gcode) {
        std::vector<std::pair<std::string, std::string>> commands;
        std::istringstream input(gcode);
        std::string layer;
        std::string line;
        while (std::getline(input, line)) {
            if (line.rfind(";TEST_LAYER_Z=", 0) == 0)
                layer = line;
            else if (!layer.empty() && (line.rfind("M106", 0) == 0 || line.rfind("M107", 0) == 0))
                commands.emplace_back(layer, line);
        }
        return commands;
    };
    const auto feedrates = [](const std::string &gcode) {
        std::vector<std::string> values;
        std::istringstream input(gcode);
        std::string word;
        while (input >> word)
            if (!word.empty() && word.front() == 'F')
                values.push_back(word);
        return values;
    };

    constexpr double sphere_radius = 50.0; // 100 mm diameter.
    const std::string without_speed_gcode = slice({make_sphere(sphere_radius, PI / 24.0)}, config);
    config.set_deserialize_strict({{"enable_overhang_speed", true}});
    const std::string with_speed_gcode = slice({make_sphere(sphere_radius, PI / 24.0)}, config);

    const auto without_speed_fan = fan_commands(without_speed_gcode);
    const auto with_speed_fan = fan_commands(with_speed_gcode);
    const auto without_speed_feedrates = feedrates(without_speed_gcode);
    const auto with_speed_feedrates = feedrates(with_speed_gcode);

    REQUIRE_FALSE(without_speed_fan.empty());
    REQUIRE(std::any_of(without_speed_fan.begin(), without_speed_fan.end(),
                        [](const auto &command) { return command.second.find("S255") != std::string::npos; }));
    REQUIRE(with_speed_feedrates != without_speed_feedrates);
    CHECK(with_speed_fan == without_speed_fan);
}

TEST_CASE("Part cooling stays a plain M106 on a printer without fibre", "[Cooling][Regression]")
{
    // The FibreSeek fan indices apply only with fibre on. Set or not, an ordinary printer keeps M106 S,
    // off on the first layer and 40% after it.
    const bool fibreseek_fans_set = GENERATE(false, true);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.2" },
        { "close_fan_the_first_x_layers", "1" },
        { "reduce_fan_stop_start_freq", "1" },
        { "fan_min_speed", "40" },
        { "fan_max_speed", "40" },
    });
    if (fibreseek_fans_set)
        config.set_deserialize_strict({
            { "fiber_plastic_extruder_has_fan", "1" },
            { "fiber_composite_extruder_has_fan", "1" },
            { "fiber_plastic_extruder_fan_index", "1" },
            { "fiber_composite_extruder_fan_index", "2" },
        });
    const std::string gcode = slice({ cube(20) }, config);

    const std::string cooling_pwm = std::to_string(int(255.5 * 40 / 100.));
    CHECK(gcode.find("\nM106 S" + cooling_pwm) != std::string::npos);
    CHECK(gcode.find("\nM106 S0") != std::string::npos);
    CHECK(gcode.find("\nM106 P") == std::string::npos);
}

namespace {

struct BridgeFanExport
{
    std::string gcode;
    // The text of the long bridge fan warning, or empty.
    std::string warning;
};

BridgeFanExport export_bridge_fan(TriangleMesh &&object, const DynamicPrintConfig &config)
{
    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{ std::move(object) }, print, model, config);
    BridgeFanExport out{ gcode(print), {} };
    for (const PrintStateBase::Warning &warning : print.step_state_with_warnings(psGCodeExport).warnings)
        if (warning.message_id == PrintStateBase::SlicingLongBridgeFanWarning) {
            CHECK(warning.level == PrintStateBase::WarningLevel::NON_CRITICAL);
            out.warning = warning.message;
        }
    return out;
}

// The fans of the 2026-12-07 PC-PBT VAL01 print: 15 % for the layers, 90 % for overhangs and external bridges,
// 25 % for internal bridges.
DynamicPrintConfig bridge_fan_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",                 "0.2" },
        { "initial_layer_print_height",   "0.2" },
        { "enable_overhang_bridge_fan",   "1" },
        { "overhang_fan_speed",           "90" },
        { "internal_bridge_fan_speed",    "25" },
        { "fan_min_speed",                "15" },
        { "fan_max_speed",                "15" },
        { "reduce_fan_stop_start_freq",   "1" },
        { "close_fan_the_first_x_layers", "1" },
        { "full_fan_speed_layer",         "0" },
        { "slow_down_for_layer_cooling",  "0" },
    });
    return config;
}

} // namespace

// Tinman: a layer that keeps the overhang/bridge fan above the layer's own fan speed, at 50 % or more, for
// 2 minutes or longer gets a non-critical export warning naming it. The cooling pass only measures it.
TEST_CASE("A long bridge fan layer is reported", "[Cooling][Regression]")
{
    DynamicPrintConfig config = bridge_fan_config();
    // TestMesh::bridge spans 40 mm between two legs with a deck from Z 5 to 8; layer 26 (Z 5.20) bridges it, and a
    // layer higher up bridges the deck's sparse infill.
    const auto layers_named = [](const std::string &warning) {
        return std::count(warning.begin(), warning.end(), '\n');
    };
    SECTION("The bridge at 2 mm/s keeps the 90 % fan on for minutes") {
        config.set_deserialize_strict({ { "bridge_speed", "2" } });
        const BridgeFanExport out = export_bridge_fan(mesh(TestMesh::bridge), config);
        INFO(out.warning);
        CHECK(out.gcode.find("\nM106 S229") != std::string::npos);
        CHECK(out.warning.rfind("Layer 26 (Z 5.20 mm) runs the overhang/bridge fan at 90 % for ", 0) == 0);
        CHECK(out.warning.find("\nOne part-cooling fan cools every object on the plate.") != std::string::npos);
        // The internal bridge's 25 % fan is under the fan threshold.
        CHECK(layers_named(out.warning) == 1);
    }
    SECTION("An internal bridge on the overhang fan is reported too") {
        config.set_deserialize_strict({ { "bridge_speed", "2" }, { "internal_bridge_fan_speed", "-1" } });
        const std::string warning = export_bridge_fan(mesh(TestMesh::bridge), config).warning;
        INFO(warning);
        CHECK(warning.rfind("Layer 26 (Z 5.20 mm) runs the overhang/bridge fan at 90 % for ", 0) == 0);
        CHECK(layers_named(warning) == 2);
    }
    SECTION("The bridge at 25 mm/s stays under the time threshold") {
        config.set_deserialize_strict({ { "bridge_speed", "25" } });
        const BridgeFanExport out = export_bridge_fan(mesh(TestMesh::bridge), config);
        CHECK(out.gcode.find("\nM106 S229") != std::string::npos);
        CHECK(out.warning.empty());
    }
    SECTION("A 40 % bridge fan stays under the fan threshold") {
        config.set_deserialize_strict({ { "bridge_speed", "2" }, { "overhang_fan_speed", "40" } });
        CHECK(export_bridge_fan(mesh(TestMesh::bridge), config).warning.empty());
    }
    SECTION("A bridge fan no higher than the layer fan is not reported") {
        config.set_deserialize_strict({ { "bridge_speed", "2" }, { "fan_min_speed", "90" }, { "fan_max_speed", "90" } });
        CHECK(export_bridge_fan(mesh(TestMesh::bridge), config).warning.empty());
    }
}

TEST_CASE("Many long bridge fan layers are counted after the first five", "[Cooling][Regression]")
{
    // With the 0 % threshold every outer wall runs the overhang fan: 160 mm at 1 mm/s on each layer above the first,
    // whose fan is off.
    DynamicPrintConfig config = bridge_fan_config();
    config.set_deserialize_strict({ { "overhang_fan_threshold", "0%" }, { "outer_wall_speed", "1" } });
    const std::string warning = export_bridge_fan(make_cube(40, 40, 2), config).warning;
    INFO(warning);
    CHECK(warning.rfind("Layer 2 (Z 0.40 mm) runs the overhang/bridge fan at 90 % for ", 0) == 0);
    CHECK(warning.find("\nLayer 6 (Z 1.20 mm) runs ") != std::string::npos);
    CHECK(warning.find("\nLayer 7 ") == std::string::npos);
    CHECK(warning.find("\n4 more layers run it at 50 % or more for 2m 0s or longer.\n") != std::string::npos);
}
