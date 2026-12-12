#include <catch2/catch_all.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "test_helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <map>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/CoolingBuffer.hpp"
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

struct LongLayerExport
{
    std::string gcode;
    // The text of the long-layer warning, or empty.
    std::string warning;
};

LongLayerExport export_long_layers(TriangleMesh &&object, const DynamicPrintConfig &config)
{
    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{ std::move(object) }, print, model, config);
    LongLayerExport out{ gcode(print), {} };
    for (const PrintStateBase::Warning &warning : print.step_state_with_warnings(psGCodeExport).warnings)
        if (warning.message_id == PrintStateBase::SlicingLongLayerWarning) {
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

// Layers of the given times, 0.2 mm high from Z 0.2, with no boosted fan.
std::vector<CoolingBuffer::LayerTime> layer_times(const std::vector<float> &seconds)
{
    std::vector<CoolingBuffer::LayerTime> layers;
    for (size_t i = 0; i < seconds.size(); ++ i)
        layers.push_back({ i, 0.2 * double(i + 1), seconds[i], 0.f, 0, 0 });
    return layers;
}

std::vector<size_t> long_layer_indices(const std::vector<CoolingBuffer::LayerTime> &layers)
{
    std::vector<size_t> indices;
    for (const CoolingBuffer::LongLayer &long_layer : CoolingBuffer::find_long_layers(layers))
        indices.push_back(long_layer.index);
    return indices;
}

} // namespace

// Tinman: a layer is long if it takes 2 minutes or more, and 3 times or more the median of up to 5 layers below
// it and 5 above.
TEST_CASE("Long layers are found against the median of the layers around them", "[Cooling]")
{
    std::vector<float> seconds(30, 20.f);
    SECTION("A 320 s layer among 20 s layers, as in the 2026-12-07 VAL01 print") {
        seconds[20] = 320.f;
        const std::vector<CoolingBuffer::LongLayer> long_layers = CoolingBuffer::find_long_layers(layer_times(seconds));
        REQUIRE(long_layers.size() == 1);
        CHECK(long_layers.front().index == 20);
        CHECK(long_layers.front().neighbours_median_seconds == 20.f);
        CHECK(long_layers.front().neighbours == 10);
    }
    SECTION("3 times the median is long, 2.8 times is not") {
        std::fill(seconds.begin(), seconds.end(), 50.f);
        seconds[10] = 150.f;
        seconds[20] = 140.f;
        CHECK(long_layer_indices(layer_times(seconds)) == std::vector<size_t>{ 10 });
    }
    SECTION("A layer under 2 minutes is not long, whatever the ratio") {
        seconds[20] = 100.f;
        CHECK(long_layer_indices(layer_times(seconds)).empty());
    }
    SECTION("The first layer is not reported") {
        seconds[0] = 300.f;
        CHECK(long_layer_indices(layer_times(seconds)).empty());
    }
    SECTION("Two long layers next to each other are both reported") {
        seconds[20] = seconds[21] = 320.f;
        CHECK(long_layer_indices(layer_times(seconds)) == std::vector<size_t>{ 20, 21 });
    }
    SECTION("A step up to long layers is not a long layer") {
        std::fill(seconds.begin() + 15, seconds.end(), 200.f);
        CHECK(long_layer_indices(layer_times(seconds)).empty());
    }
    SECTION("The last layer is compared with the layers below it") {
        seconds.back() = 320.f;
        const std::vector<CoolingBuffer::LongLayer> long_layers = CoolingBuffer::find_long_layers(layer_times(seconds));
        REQUIRE(long_layers.size() == 1);
        CHECK(long_layers.front().index == 29);
        CHECK(long_layers.front().neighbours == 5);
    }
    SECTION("Each object of a print by object starts over") {
        // Two objects of 15 layers; the second object's first layer is slow, as first layers are.
        std::vector<CoolingBuffer::LayerTime> layers = layer_times(std::vector<float>(seconds.begin(), seconds.begin() + 15));
        std::vector<CoolingBuffer::LayerTime> second = layers;
        second.front().seconds = 300.f;
        layers.insert(layers.end(), second.begin(), second.end());
        CHECK(long_layer_indices(layers).empty());
    }
}

TEST_CASE("The long-layer warning names five layers and counts the rest", "[Cooling]")
{
    // Long layers 7 layers apart, so that no window holds two of them.
    std::vector<float> seconds(60, 20.f);
    for (size_t i = 5; i < seconds.size(); i += 7)
        seconds[i] = 320.f;
    std::vector<CoolingBuffer::LayerTime> layers = layer_times(seconds);
    layers[5].boosted_fan_seconds  = 300.f;
    layers[5].min_boosted_fan_percent = layers[5].max_boosted_fan_percent = 90;
    layers[12].boosted_fan_seconds = 200.f;
    layers[12].min_boosted_fan_percent = 60;
    layers[12].max_boosted_fan_percent = 90;
    // Under half the layer: not named.
    layers[19].boosted_fan_seconds = 100.f;
    layers[19].min_boosted_fan_percent = layers[19].max_boosted_fan_percent = 90;
    const std::string around = "; the layers around it take about 20s (median of 10).";
    SECTION("Eight long layers") {
        CHECK(long_layer_warning(layers) ==
              "Layer 6 (Z 1.20 mm) takes about 5m 20s" + around + " The overhang/bridge fan runs at 90 % for 5m 0s of it.\n"
              "Layer 13 (Z 2.60 mm) takes about 5m 20s" + around + " The overhang/bridge fan runs at 60-90 % for 3m 20s of it.\n"
              "Layer 20 (Z 4.00 mm) takes about 5m 20s" + around + "\n"
              "Layer 27 (Z 5.40 mm) takes about 5m 20s" + around + "\n"
              "Layer 34 (Z 6.80 mm) takes about 5m 20s" + around + "\n"
              "3 more layers take 2m 0s or longer, and 3 times or more the median of the layers around them.");
    }
    SECTION("Six long layers are all named") {
        layers.resize(47);
        const std::string warning = long_layer_warning(layers);
        INFO(warning);
        CHECK(std::count(warning.begin(), warning.end(), '\n') == 5);
        CHECK(warning.find("\nLayer 41 (Z 8.20 mm) takes about 5m 20s" + around) != std::string::npos);
        CHECK(warning.find("more layers") == std::string::npos);
    }
    SECTION("Layers under a second") {
        std::vector<float> short_seconds(10, 0.5f);
        short_seconds[5] = 130.f;
        CHECK(long_layer_warning(layer_times(short_seconds)) ==
              "Layer 6 (Z 1.20 mm) takes about 2m 10s; the layers around it take about <1s (median of 9).");
    }
    SECTION("No long layer, no warning") {
        CHECK(long_layer_warning(layer_times(std::vector<float>(60, 20.f))).empty());
    }
}

// Tinman: the export warns about a layer that takes far longer than the layers around it, and names the
// overhang/bridge fan when it runs boosted for half the layer or more. The cooling pass only measures.
TEST_CASE("A long bridge layer is reported", "[Cooling][Regression]")
{
    DynamicPrintConfig config = bridge_fan_config();
    // TestMesh::bridge spans 40 mm between two legs with a deck from Z 5 to 8; layer 26 (Z 5.20) bridges it. The
    // deck's internal bridge stays fast.
    config.set_deserialize_strict({ { "internal_bridge_speed", "50" } });
    SECTION("The bridge at 2 mm/s, under the 90 % fan") {
        config.set_deserialize_strict({ { "bridge_speed", "2" } });
        const LongLayerExport out = export_long_layers(mesh(TestMesh::bridge), config);
        INFO(out.warning);
        CHECK(out.gcode.find("\nM106 S229") != std::string::npos);
        CHECK(out.warning.rfind("Layer 26 (Z 5.20 mm) takes about ", 0) == 0);
        CHECK(out.warning.find(". The overhang/bridge fan runs at 90 % for ") != std::string::npos);
        CHECK(out.warning.find('\n') == std::string::npos);
    }
    SECTION("The same bridge with the layer fan at 90 %: no fan detail") {
        config.set_deserialize_strict({ { "bridge_speed", "2" }, { "fan_min_speed", "90" }, { "fan_max_speed", "90" } });
        const std::string warning = export_long_layers(mesh(TestMesh::bridge), config).warning;
        INFO(warning);
        CHECK(warning.rfind("Layer 26 (Z 5.20 mm) takes about ", 0) == 0);
        CHECK(warning.find("fan") == std::string::npos);
    }
    SECTION("The bridge at 25 mm/s is not a long layer") {
        config.set_deserialize_strict({ { "bridge_speed", "25" } });
        const LongLayerExport out = export_long_layers(mesh(TestMesh::bridge), config);
        INFO(out.warning);
        CHECK(out.gcode.find("\nM106 S229") != std::string::npos);
        CHECK(out.warning.empty());
    }
}

namespace {

// Tinman: the graded overhang fan (PrusaSlicer's dynamic fan speeds) at 100, 80, 60 and 40 % for 0, 25, 50 and 75 %
// overlap, over a layer fan of 10 %.
DynamicPrintConfig graded_fan_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",                   "0.2" },
        { "initial_layer_print_height",     "0.2" },
        { "outer_wall_line_width",          "0.45" },
        { "enable_dynamic_fan_speeds",      "1" },
        { "overhang_fan_speed_0",           "100" },
        { "overhang_fan_speed_1",           "80" },
        { "overhang_fan_speed_2",           "60" },
        { "overhang_fan_speed_3",           "40" },
        { "enable_overhang_bridge_fan",     "0" },
        { "fan_min_speed",                  "10" },
        { "fan_max_speed",                  "10" },
        { "reduce_fan_stop_start_freq",     "1" },
        { "close_fan_the_first_x_layers",   "1" },
        { "full_fan_speed_layer",           "0" },
        { "slow_down_for_layer_cooling",    "0" },
        { "slowdown_for_curled_perimeters", "0" },
        { "layer_change_gcode",             ";TEST_LAYER=[layer_num]" },
    });
    return config;
}

// A frustum standing on its narrow end, so that the outer wall of each layer overhangs the layer below by `overhang`
// of its 0.45 mm line width.
TriangleMesh overhanging_frustum(double overhang)
{
    constexpr double radius = 10.;
    // its_make_frustum() narrows from `radius` at its base to half of it at its top.
    const double height = 0.5 * radius * 0.2 / (overhang * 0.45);
    TriangleMesh mesh(its_make_frustum(radius, height, 2. * PI / 180.));
    mesh.rotate_x(float(PI));
    mesh.translate(0.f, 0.f, float(height));
    return mesh;
}

bool is_outer_wall_type(const std::string &line) { return line == ";TYPE:Outer wall" || line == ";TYPE:Overhang wall"; }

// The part cooling fan (%) of each outer wall extrusion, with its layer.
std::vector<std::pair<int, int>> outer_wall_fans(const std::string &gcode)
{
    std::vector<std::pair<int, int>> fans;
    std::istringstream input(gcode);
    std::string line;
    int  layer = -1;
    int  fan   = 0;
    bool wall  = false;
    while (std::getline(input, line)) {
        if (line.rfind(";TEST_LAYER=", 0) == 0)
            layer = std::stoi(line.substr(12));
        else if (line.rfind("M106 S", 0) == 0)
            fan = int(std::stoi(line.substr(6)) * 100. / 255. + 0.5);
        else if (line.rfind("M107", 0) == 0)
            fan = 0;
        else if (line.rfind(";TYPE:", 0) == 0)
            wall = is_outer_wall_type(line);
        else if (wall && line.rfind("G1 ", 0) == 0 && line.find(" E") != std::string::npos)
            fans.emplace_back(layer, fan);
    }
    return fans;
}

// The lowest and highest outer wall fan of the layers from `first_layer` up.
std::pair<int, int> outer_wall_fan_range(const std::string &gcode, int first_layer = 2, int last_layer = std::numeric_limits<int>::max())
{
    std::pair<int, int> range{ 101, -1 };
    for (const auto &[layer, fan] : outer_wall_fans(gcode))
        if (layer >= first_layer && layer <= last_layer) {
            range.first  = std::min(range.first, fan);
            range.second = std::max(range.second, fan);
        }
    return range;
}

// The fan most outer wall extrusions of the layers from the third up run at.
int most_common_outer_wall_fan(const std::string &gcode)
{
    std::map<int, int> moves;
    for (const auto &[layer, fan] : outer_wall_fans(gcode))
        if (layer >= 2)
            ++ moves[fan];
    return std::max_element(moves.begin(), moves.end(), [](const auto &l, const auto &r) { return l.second < r.second; })->first;
}

// Fan commands of the layers from the third up that the next fan command replaces before anything is extruded.
int superseded_fan_commands(const std::string &gcode)
{
    std::istringstream input(gcode);
    std::string line;
    int  layer = -1, superseded = 0;
    bool fan_set = false;
    while (std::getline(input, line)) {
        if (line.rfind(";TEST_LAYER=", 0) == 0) {
            layer = std::stoi(line.substr(12));
        } else if (line.rfind("M106 S", 0) == 0 || line.rfind("M107", 0) == 0) {
            superseded += fan_set && layer >= 2 ? 1 : 0;
            fan_set = true;
        } else if (line.rfind("G1 ", 0) == 0 && line.find(" E") != std::string::npos) {
            fan_set = false;
        }
    }
    return superseded;
}

// The G-code without its comments, such as the configuration block.
std::string gcode_commands(const std::string &gcode)
{
    std::istringstream input(gcode);
    std::string line, out;
    while (std::getline(input, line))
        if (!line.empty() && line.front() != ';')
            out += line + "\n";
    return out;
}

} // namespace

TEST_CASE("The graded overhang fan follows how much the outer wall overhangs", "[Cooling][GradedFan]")
{
    const auto [overhang, expected] = GENERATE(table<double, int>({ { 0.25, 40 }, { 0.5, 60 }, { 0.75, 80 } }));
    CAPTURE(overhang);
    const std::string gcode = slice({ overhanging_frustum(overhang) }, graded_fan_config());

    CHECK(std::abs(most_common_outer_wall_fan(gcode) - expected) <= 3);
    // Where the simplified wall cuts inside the circle, as beside the seam, it overhangs a little less.
    const auto [lowest, highest] = outer_wall_fan_range(gcode);
    CHECK(lowest >= expected - 10);
    CHECK(highest <= expected + 5);
    CHECK(gcode.find(";_GRADED_FAN") == std::string::npos);

    // Off, the outer walls keep the layer fan.
    DynamicPrintConfig config = graded_fan_config();
    config.set_deserialize_strict({ { "enable_dynamic_fan_speeds", "0" } });
    CHECK(outer_wall_fan_range(slice({ overhanging_frustum(overhang) }, config)) == std::make_pair(10, 10));
}

TEST_CASE("The graded overhang fan sends no fan command along a wall of one overhang", "[Cooling][GradedFan]")
{
    const std::string gcode = slice({ overhanging_frustum(0.5) }, graded_fan_config());

    // Each outer wall gets its fan before its first extrusion, and keeps it.
    std::istringstream input(gcode);
    std::string line;
    bool wall = false, extruded = false;
    int  layer = -1, walls = 0, commands_along_walls = 0;
    while (std::getline(input, line)) {
        if (line.rfind(";TEST_LAYER=", 0) == 0) {
            layer = std::stoi(line.substr(12));
        } else if (line.rfind(";TYPE:", 0) == 0) {
            wall     = layer >= 2 && is_outer_wall_type(line);
            extruded = false;
        } else if (wall && line.rfind("G1 ", 0) == 0 && line.find(" E") != std::string::npos) {
            walls += extruded ? 0 : 1;
            extruded = true;
        } else if (wall && extruded && line.rfind("M106", 0) == 0) {
            ++ commands_along_walls;
        }
    }
    CHECK(walls > 10);
    CHECK(commands_along_walls == 0);
}

TEST_CASE("The graded overhang fan changes nothing when it is off", "[Cooling][GradedFan]")
{
    DynamicPrintConfig defaults = graded_fan_config();
    for (const char *key : { "enable_dynamic_fan_speeds", "overhang_fan_speed_0", "overhang_fan_speed_1", "overhang_fan_speed_2", "overhang_fan_speed_3" })
        defaults.set_deserialize_strict({ { key, "0" } });
    DynamicPrintConfig off = graded_fan_config();
    off.set_deserialize_strict({ { "enable_dynamic_fan_speeds", "0" } });

    const std::string with_defaults = slice({ overhanging_frustum(0.5) }, defaults);
    CHECK(gcode_commands(slice({ overhanging_frustum(0.5) }, off)) == gcode_commands(with_defaults));
    CHECK(with_defaults.find(";_GRADED_FAN") == std::string::npos);
}

TEST_CASE("The graded overhang fan follows the fan settings of the first layers", "[Cooling][GradedFan]")
{
    DynamicPrintConfig config = graded_fan_config();

    SECTION("No cooling for the first 4 layers") {
        config.set_deserialize_strict({ { "close_fan_the_first_x_layers", "4" } });
        const std::string gcode = slice({ overhanging_frustum(0.5) }, config);
        CHECK(outer_wall_fan_range(gcode, 0, 3) == std::make_pair(0, 0));
        CHECK(outer_wall_fan_range(gcode, 4).first >= 55);
    }
    SECTION("The fan ramp scales it as it scales the overhang fan") {
        // Ramping from layer 1 to full speed at layer 4, layer 2 runs the fans at 2/3 of their speed: 60 % becomes 40 %.
        config.set_deserialize_strict({ { "full_fan_speed_layer", "4" } });
        const auto [lowest, highest] = outer_wall_fan_range(slice({ overhanging_frustum(0.5) }, config), 2, 2);
        CHECK(lowest >= 37);
        CHECK(highest <= 43);
    }
}

TEST_CASE("With the overhang fan on too, the higher of the two fan speeds is used", "[Cooling][GradedFan]")
{
    // The overhang fan runs at 50 % from a 10 % overhang, so on both walls; the graded fan asks for 40 % on one and
    // 60 % on the other.
    DynamicPrintConfig config = graded_fan_config();
    config.set_deserialize_strict({
        { "enable_overhang_bridge_fan", "1" },
        { "overhang_fan_speed",         "50" },
        { "overhang_fan_threshold",     "10%" },
    });
    const auto [overhang, expected] = GENERATE(table<double, int>({ { 0.25, 50 }, { 0.5, 60 } }));
    CAPTURE(overhang);
    const std::string gcode = slice({ overhanging_frustum(overhang) }, config);
    const auto [lowest, highest] = outer_wall_fan_range(gcode);
    CHECK(lowest >= expected - 5);
    CHECK(highest <= expected + 5);
    // Both fans change at the start of each outer wall, with one fan command.
    CHECK(superseded_fan_commands(gcode) == 0);
}
