#include <catch2/catch_all.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "test_helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/CoolingBuffer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"
#include <boost/algorithm/string/replace.hpp>
#include <cmath>
#include <set>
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
    SECTION("A layer the max layer time step slowed down is not long") {
        // A 320 s layer with steps of 2 around it: the 160 s layers next to it took 20 s before the step.
        seconds[20] = 320.f;
        std::vector<CoolingBuffer::LayerTime> layers = layer_times(seconds);
        for (size_t i : { 19, 21 }) {
            layers[i].seconds         = 160.f;
            layers[i].stepped_seconds = 140.f;
        }
        for (size_t i : { 18, 22 }) {
            layers[i].seconds         = 80.f;
            layers[i].stepped_seconds = 60.f;
        }
        const std::vector<CoolingBuffer::LongLayer> long_layers = CoolingBuffer::find_long_layers(layers);
        REQUIRE(long_layers.size() == 1);
        CHECK(long_layers.front().index == 20);
        // The median of the layers around it as they are now.
        CHECK(long_layers.front().neighbours_median_seconds == 20.f);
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

// Tinman: the warning gave the object's own layer number, so on a part with tree supports "Layer 15 (Z 4.12 mm)" was
// layer 29 in the preview and the G-code (2026-12-30).
TEST_CASE("The long-layer warning numbers layers as the G-code does with supports between them", "[Cooling][Regression]")
{
    // With the time step the cooling buffer holds layers back and writes them later.
    const std::string time_step = GENERATE("0", "10");
    CAPTURE(time_step);
    DynamicPrintConfig config = bridge_fan_config();
    config.set_deserialize_strict({
        { "bottom_shell_layers",              "3" },
        { "cooling_layer_time_step",          time_step },
        { "enable_support",                   "1" },
        { "independent_support_layer_height", "1" },
        { "internal_solid_infill_speed",      "2" }, // makes layers 2 and 3 of the object long
        { "layer_height",                     "0.28" },
        { "support_style",                    "tree_slim" },
        { "support_type",                     "tree(auto)" },
    });
    const LongLayerExport out = export_long_layers(mesh(TestMesh::overhang), config);
    INFO(out.warning);

    std::vector<double> zs; // of the G-code's layers
    std::istringstream  lines(out.gcode);
    for (std::string line; std::getline(lines, line); )
        if (line.rfind(";Z:", 0) == 0)
            zs.push_back(std::stod(line.substr(3)));
    size_t             named = 0, renumbered = 0;
    std::istringstream warnings(out.warning);
    for (std::string line; std::getline(warnings, line); ) {
        size_t number = 0;
        double z      = 0.;
        if (std::sscanf(line.c_str(), "Layer %zu (Z %lf mm)", &number, &z) != 2)
            continue;
        ++ named;
        REQUIRE(number >= 1);
        REQUIRE(number <= zs.size());
        CHECK(std::abs(zs[number - 1] - z) < 0.0051); // the warning rounds to 0.01 mm
        if (number != size_t(std::lround((z - 0.2) / 0.28)) + 1)
            ++ renumbered;
    }
    CHECK(named > 0);
    CHECK(renumbered > 0); // supports print between the layers it names
}

namespace {

// Tinman: one layer of hand-written G-code through the CoolingBuffer of a single-filament printer.
std::string cool_layer(const DynamicPrintConfig &config, const std::string &layer)
{
    PrintConfig print_config;
    print_config.apply(config, true);
    GCode gcodegen;
    gcodegen.apply_print_config(print_config);
    gcodegen.writer().set_extruders({ 0 });
    CoolingBuffer cooling(gcodegen);
    return cooling.process_layer(std::string(layer), 1, true, 0.2);
}

struct CooledMove
{
    // mm/min
    double feedrate;
    double length;
    Vec2d  end;
    // Of an arc.
    Vec2d  center;
    double e;
};

// The extruding G1 / G2 / G3 moves of cooled G-code that starts at X0 Y0.
std::vector<CooledMove> cooled_moves(const std::string &gcode)
{
    std::vector<CooledMove> moves;
    std::istringstream      input(gcode);
    std::string             line;
    double                  feedrate = 0.;
    Vec2d                   pos      = Vec2d::Zero();
    while (std::getline(input, line)) {
        if (line.size() < 3 || line[0] != 'G' || line[1] < '1' || line[1] > '3' || line[2] != ' ')
            continue;
        std::istringstream words(line.substr(3));
        std::string        word;
        Vec2d              end      = pos;
        Vec2d              ij       = Vec2d::Zero();
        double             e        = 0.;
        while (words >> word && word[0] != ';') {
            const double value = std::stod(word.substr(1));
            switch (word[0]) {
            case 'X': end.x() = value; break;
            case 'Y': end.y() = value; break;
            case 'I': ij.x() = value; break;
            case 'J': ij.y() = value; break;
            case 'E': e = value; break;
            case 'F': feedrate = value; break;
            default: break;
            }
        }
        if (e > 0.) {
            CooledMove move{ feedrate, (end - pos).norm(), end, Vec2d(pos + ij), e };
            if (line[1] != '1') {
                const double from  = std::atan2(pos.y() - move.center.y(), pos.x() - move.center.x());
                const double to    = std::atan2(end.y() - move.center.y(), end.x() - move.center.x());
                double       angle = line[1] == '3' ? to - from : from - to;
                if (angle <= 0.)
                    angle += 2. * PI;
                move.length = ij.norm() * angle;
            }
            moves.push_back(move);
        }
        pos = end;
    }
    return moves;
}

double layer_seconds(const std::vector<CooledMove> &moves)
{
    double seconds = 0.;
    for (const CooledMove &move : moves)
        seconds += move.length / (move.feedrate / 60.);
    return seconds;
}

// The feedrates of moves [begin, end), if they are all the same, else -1.
double common_feedrate(const std::vector<CooledMove> &moves, size_t begin, size_t end)
{
    for (size_t i = begin + 1; i < end; ++ i)
        if (moves[i].feedrate != moves[begin].feedrate)
            return -1.;
    return moves[begin].feedrate;
}

// An outer wall and a first inner wall, 40 mm each at 50 mm/s, then infill at 100 mm/s: three 20 mm lines and the
// last move. With the 20 mm line to X0 Y0, the layer takes 2.4 s. Absolute E: with relative E, the CoolingBuffer
// counts the E of the move before a speed line as a move of the speed line.
std::string surface_walls_layer(const std::string &last_infill_move = "G1 X0 Y0 E8\n")
{
    return "G1 F3000 ;_EXTRUDE_SET_SPEED;_EXTERNAL_PERIMETER\n"
           "G1 X20 Y0 E1\n"
           "G1 X20 Y20 E2\n"
           ";_EXTRUDE_END\n"
           "G1 F3000 ;_EXTRUDE_SET_SPEED;_SURFACE_PERIMETER\n"
           "G1 X0 Y20 E3\n"
           "G1 X0 Y0 E4\n"
           ";_EXTRUDE_END\n"
           "G1 F6000 ;_EXTRUDE_SET_SPEED\n"
           "G1 X20 Y0 E5\n"
           "G1 X20 Y20 E6\n"
           "G1 X0 Y20 E7\n" +
           last_infill_move +
           ";_EXTRUDE_END\n";
}

DynamicPrintConfig slowdown_config(const std::string &logic, double layer_time, double min_speed)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "use_relative_e_distances",    "0" },
        { "slow_down_for_layer_cooling", "1" },
        { "slow_down_layer_time",        std::to_string(layer_time) },
        { "slow_down_min_speed",         std::to_string(min_speed) },
        { "cooling_slowdown_logic",      logic },
    });
    return config;
}

// The lines that move or set a fan or a tool, without the comments of the G-code.
std::string motion_lines(const std::string &gcode)
{
    std::istringstream input(gcode);
    std::string        line;
    std::string        out;
    while (std::getline(input, line))
        if (! line.empty() && (line[0] == 'G' || line[0] == 'M' || line[0] == 'T'))
            out += line.substr(0, line.find(';')) + "\n";
    return out;
}

} // namespace

TEST_CASE("Uniform cooling slows the walls with the infill", "[Cooling]")
{
    const DynamicPrintConfig      config = slowdown_config("uniform_cooling", 4., 10.);
    const std::string             gcode  = cool_layer(config, surface_walls_layer());
    const std::vector<CooledMove> moves  = cooled_moves(gcode);
    INFO(gcode);
    REQUIRE(moves.size() == 8);
    // Everything at 40 mm/s makes 4 s, and the CoolingBuffer aims 0.1 % above the layer time.
    CHECK(common_feedrate(moves, 0, 8) == Catch::Approx(2398.).margin(1.));
    CHECK(layer_seconds(moves) == Catch::Approx(4.).epsilon(0.005));
    CHECK(gcode.find(";_") == std::string::npos);

    SECTION("The surface wall marker and the transition distance change nothing") {
        std::string untagged = surface_walls_layer();
        boost::replace_all(untagged, ";_SURFACE_PERIMETER", "");
        CHECK(cool_layer(config, untagged) == gcode);
        DynamicPrintConfig with_distance = config;
        with_distance.set_deserialize_strict({ { "cooling_perimeter_transition_distance", "10" } });
        CHECK(cool_layer(with_distance, surface_walls_layer()) == gcode);
    }
}

TEST_CASE("Consistent surface cooling keeps the surface walls at their speed", "[Cooling]")
{
    SECTION("The infill makes up the time alone") {
        const std::string             gcode = cool_layer(slowdown_config("consistent_surface", 4., 10.), surface_walls_layer());
        const std::vector<CooledMove> moves = cooled_moves(gcode);
        INFO(gcode);
        REQUIRE(moves.size() == 8);
        CHECK(common_feedrate(moves, 0, 4) == 3000.);
        // 33.3 mm/s
        CHECK(common_feedrate(moves, 4, 8) == Catch::Approx(1997.).margin(1.));
        CHECK(layer_seconds(moves) == Catch::Approx(4.).epsilon(0.005));
        CHECK(gcode.find(";_") == std::string::npos);
    }
    SECTION("The surface walls slow down by what the infill cannot make up at the minimum speed") {
        const std::string             gcode = cool_layer(slowdown_config("consistent_surface", 5., 30.), surface_walls_layer());
        const std::vector<CooledMove> moves = cooled_moves(gcode);
        INFO(gcode);
        REQUIRE(moves.size() == 8);
        // The infill at the 30 mm/s minimum, the walls at 34.2 mm/s, where uniform cooling runs everything at 32 mm/s.
        CHECK(common_feedrate(moves, 4, 8) == 1800.);
        CHECK(common_feedrate(moves, 0, 4) == Catch::Approx(2053.).margin(1.));
        CHECK(layer_seconds(moves) == Catch::Approx(5.).epsilon(0.005));
    }
    SECTION("Don't slow down outer walls still holds the outer wall") {
        DynamicPrintConfig config = slowdown_config("consistent_surface", 4.5, 30.);
        config.set_deserialize_strict({ { "dont_slow_down_outer_wall", "1" } });
        const std::string             gcode = cool_layer(config, surface_walls_layer());
        const std::vector<CooledMove> moves = cooled_moves(gcode);
        INFO(gcode);
        REQUIRE(moves.size() == 8);
        CHECK(common_feedrate(moves, 0, 2) == 3000.);
        // The first inner wall at 38.5 mm/s takes what the infill at 30 mm/s cannot.
        CHECK(common_feedrate(moves, 2, 4) == Catch::Approx(2313.).margin(1.));
        CHECK(common_feedrate(moves, 4, 8) == 1800.);
        CHECK(layer_seconds(moves) == Catch::Approx(4.5).epsilon(0.005));
    }
}

TEST_CASE("The perimeter transition distance restores the speed at the end of the layer", "[Cooling]")
{
    DynamicPrintConfig config = slowdown_config("consistent_surface", 4., 10.);
    config.set_deserialize_strict({ { "cooling_perimeter_transition_distance", "10" } });

    SECTION("Inside a line") {
        const std::string             gcode = cool_layer(config, surface_walls_layer());
        const std::vector<CooledMove> moves = cooled_moves(gcode);
        INFO(gcode);
        REQUIRE(moves.size() == 9);
        // The last 20 mm infill line is cut in two, and its last 10 mm print at 100 mm/s again.
        CHECK(common_feedrate(moves, 0, 4) == 3000.);
        CHECK(common_feedrate(moves, 4, 8) == Catch::Approx(1823.).margin(1.));
        CHECK(moves[8].feedrate == 6000.);
        CHECK(moves[7].length == Catch::Approx(10.));
        CHECK(moves[8].length == Catch::Approx(10.));
        CHECK(moves[8].end.norm() == Catch::Approx(0.).margin(1e-6));
        // The E of the cut line shared out by length.
        CHECK(moves[7].e == Catch::Approx(7.5));
        CHECK(moves[8].e == 8.);
        CHECK(layer_seconds(moves) == Catch::Approx(4.).epsilon(0.005));
        CHECK(gcode.find(";_") == std::string::npos);
    }
    SECTION("Inside an arc") {
        // The last infill move half a circle about X0 Y10, 31.4 mm long.
        const std::string             gcode = cool_layer(config, surface_walls_layer("G3 X0 Y0 I0 J-10 E8.5\n"));
        const std::vector<CooledMove> moves = cooled_moves(gcode);
        INFO(gcode);
        REQUIRE(moves.size() == 9);
        CHECK(moves[7].feedrate < 6000.);
        CHECK(moves[8].feedrate == 6000.);
        CHECK(moves[8].length == Catch::Approx(10.).epsilon(0.001));
        CHECK(moves[7].length + moves[8].length == Catch::Approx(10. * PI).epsilon(0.001));
        // Both parts stay on the circle.
        CHECK((moves[7].end - Vec2d(0., 10.)).norm() == Catch::Approx(10.).margin(0.002));
        CHECK((moves[7].center - Vec2d(0., 10.)).norm() == Catch::Approx(0.).margin(0.001));
        CHECK((moves[8].center - Vec2d(0., 10.)).norm() == Catch::Approx(0.).margin(0.001));
        CHECK(moves[8].end.norm() == Catch::Approx(0.).margin(1e-6));
    }
    SECTION("With relative E") {
        DynamicPrintConfig relative = config;
        relative.set_deserialize_strict({ { "use_relative_e_distances", "1" } });
        const std::string             gcode = cool_layer(relative, "G1 F6000 ;_EXTRUDE_SET_SPEED\nG1 X20 Y0 E1\nG1 X40 Y0 E1\n;_EXTRUDE_END\n");
        const std::vector<CooledMove> moves = cooled_moves(gcode);
        INFO(gcode);
        REQUIRE(moves.size() == 3);
        CHECK(moves[1].feedrate < 6000.);
        CHECK(moves[2].feedrate == 6000.);
        CHECK(moves[1].length == Catch::Approx(10.));
        CHECK(moves[2].length == Catch::Approx(10.));
        CHECK(moves[1].e == Catch::Approx(0.5));
        CHECK(moves[2].e == Catch::Approx(0.5));
    }
    SECTION("A layer that needs no slowing is left as it is") {
        const DynamicPrintConfig fast               = slowdown_config("consistent_surface", 1., 10.);
        DynamicPrintConfig       fast_with_distance = fast;
        fast_with_distance.set_deserialize_strict({ { "cooling_perimeter_transition_distance", "10" } });
        CHECK(cool_layer(fast_with_distance, surface_walls_layer()) == cool_layer(fast, surface_walls_layer()));
    }
}

// Tinman: a sliced cube whose layers all need slowing. Consistent surface cooling keeps its outer wall at the outer wall
// speed on every layer, where uniform cooling slows it.
TEST_CASE("Consistent surface cooling keeps the outer wall speed steady across layers", "[Cooling][Slicing]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",                "0.2" },
        { "initial_layer_print_height",  "0.2" },
        { "wall_loops",                  "3" },
        { "outer_wall_speed",            "40" },
        { "inner_wall_speed",            "60" },
        { "sparse_infill_speed",         "100" },
        { "enable_arc_fitting",          "disabled" },
        { "filament_max_volumetric_speed", "50" },
        { "slow_down_for_layer_cooling", "1" },
        { "slow_down_layer_time",        "20" },
        { "slow_down_min_speed",         "5" },
        { "layer_change_gcode",          ";TEST_LAYER" },
    });
    // The feedrates of a role's extruding moves from the third layer on.
    const auto role_feedrates = [](const std::string &gcode, const std::string &role) {
        std::set<double>   out;
        std::istringstream input(gcode);
        std::string        line;
        std::string        type;
        double             feedrate = 0.;
        int                layer    = 0;
        while (std::getline(input, line)) {
            if (line == ";TEST_LAYER")
                ++ layer;
            else if (line.rfind(";TYPE:", 0) == 0)
                type = line.substr(6);
            else if (line.rfind("G1 ", 0) == 0) {
                if (const size_t f = line.find(" F"); f != std::string::npos)
                    feedrate = std::stod(line.substr(f + 2));
                // Extrusions, not retractions.
                if (layer >= 3 && type == role && (line.find(" X") != std::string::npos || line.find(" Y") != std::string::npos) &&
                    line.find(" E") != std::string::npos && line.find(" E-") == std::string::npos)
                    out.insert(feedrate);
            }
        }
        return out;
    };

    const std::string uniform = slice({ cube(20) }, config);
    config.set_deserialize_strict({ { "cooling_slowdown_logic", "consistent_surface" } });
    const std::string consistent = slice({ cube(20) }, config);
    config.set_deserialize_strict({ { "cooling_perimeter_transition_distance", "5" } });
    const std::string with_transition = slice({ cube(20) }, config);

    // Uniform cooling slows the outer wall on the layers that need it.
    const std::set<double> uniform_outer_wall = role_feedrates(uniform, "Outer wall");
    REQUIRE(! uniform_outer_wall.empty());
    CHECK(*uniform_outer_wall.begin() < 2400.);
    // Consistent surface keeps it at 40 mm/s on every layer, and takes the time from the infill.
    CHECK(role_feedrates(consistent, "Outer wall") == std::set<double>{ 2400. });
    const std::set<double> uniform_infill    = role_feedrates(uniform, "Sparse infill");
    const std::set<double> consistent_infill = role_feedrates(consistent, "Sparse infill");
    REQUIRE((! uniform_infill.empty() && ! consistent_infill.empty()));
    CHECK(*consistent_infill.begin() < *uniform_infill.begin());
    CHECK(role_feedrates(with_transition, "Outer wall") == std::set<double>{ 2400. });
    CHECK(motion_lines(with_transition) != motion_lines(consistent));
    for (const std::string *gcode : { &uniform, &consistent, &with_transition }) {
        CHECK(gcode->find(";_SURFACE_PERIMETER") == std::string::npos);
        CHECK(gcode->find(";_EXTRUDE_SET_SPEED") == std::string::npos);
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

// Tinman: cooling_layer_time_step slows down the layers around a slow layer so that the layer time changes by at most
// the ratio from one layer to the next.
TEST_CASE("The layer time step window and targets", "[Cooling][LayerTimeStep]")
{
    CHECK(CoolingBuffer::layer_time_step_window(0.f) == 0);
    // ceil(ln 32 / ln r) layers, enough for a layer 32 times as long as the others.
    CHECK(CoolingBuffer::layer_time_step_window(2.f) == 5);
    CHECK(CoolingBuffer::layer_time_step_window(1.5f) == 9);
    // Under 1.1 counts as 1.1, and no window is wider than 20 layers.
    CHECK(CoolingBuffer::layer_time_step_window(1.05f) == 20);
    CHECK(CoolingBuffer::layer_time_step_window(1.1f) == 20);

    std::vector<float> seconds(30, 20.f);
    std::vector<bool>  sources(30, true);
    seconds[20] = 320.f;
    const auto target = [&seconds, &sources](size_t index, float ratio) {
        return CoolingBuffer::layer_time_step_target(seconds, sources, index, ratio);
    };
    SECTION("The steps halve away from a 320 s layer at 2") {
        CHECK(target(19, 2.f) == Catch::Approx(160.f));
        CHECK(target(21, 2.f) == Catch::Approx(160.f));
        CHECK(target(18, 2.f) == Catch::Approx(80.f));
        CHECK(target(17, 2.f) == Catch::Approx(40.f));
        // From here the 20 s layers next to it set the target: 20 / 2.
        CHECK(target(16, 2.f) == Catch::Approx(20.f));
        CHECK(target(10, 2.f) == Catch::Approx(10.f));
        // The slow layer itself has no slower layer around it.
        CHECK(target(20, 2.f) == Catch::Approx(10.f));
    }
    SECTION("Off, nothing is raised") {
        CHECK(target(19, 0.f) == 0.f);
    }
    SECTION("A layer that is not a source raises nothing") {
        sources[20] = false;
        CHECK(target(19, 2.f) == Catch::Approx(10.f));
    }
    SECTION("A slow layer beyond the window raises nothing") {
        // 2: a window of 5 layers.
        CHECK(target(14, 2.f) == Catch::Approx(10.f));
        CHECK(target(15, 2.f) == Catch::Approx(10.f));
    }
}

namespace {

// Seconds of extrusion (G1 with E, length / F) per layer, keyed by the ;Z: of the layer.
std::map<std::string, double> extrusion_seconds_by_z(const std::string &gcode)
{
    std::map<std::string, double> seconds;
    std::istringstream            input(gcode);
    std::string                   line;
    std::string                   z;
    double                        feedrate = 0.;
    Vec2d                         pos      = Vec2d::Zero();
    while (std::getline(input, line)) {
        if (line.rfind(";Z:", 0) == 0) {
            z = line.substr(3);
            continue;
        }
        if (line.rfind("G1 ", 0) != 0)
            continue;
        std::istringstream words(line.substr(3));
        std::string        word;
        Vec2d              end = pos;
        double             e   = 0.;
        while (words >> word && word[0] != ';') {
            const double value = std::stod(word.substr(1));
            switch (word[0]) {
            case 'X': end.x() = value; break;
            case 'Y': end.y() = value; break;
            case 'E': e = value; break;
            case 'F': feedrate = value; break;
            default: break;
            }
        }
        if (e > 0. && feedrate > 0. && ! z.empty())
            seconds[z] += (end - pos).norm() / (feedrate / 60.);
        pos = end;
    }
    return seconds;
}

} // namespace

TEST_CASE("The max layer time step changes nothing without a slow layer", "[Cooling][LayerTimeStep]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.2" },
        // Every layer of the cubes, the top and bottom surfaces included, slows down to the same 150 s, so no layer
        // is slower than the others.
        { "slow_down_for_layer_cooling", "1" },
        { "slow_down_layer_time", "150" },
        { "slow_down_min_speed", "1" },
    });
    const bool by_object = GENERATE(false, true);
    if (by_object)
        config.set_deserialize_strict({ { "print_sequence", "by object" } });
    // The layers are held for the layers after them, and written once the last layer of each object is in.
    const std::string off = slice({ cube(20), cube(20) }, config);
    config.set_deserialize_strict({ { "cooling_layer_time_step", "1.5" } });
    const std::string on = slice({ cube(20), cube(20) }, config);
    const std::string off_lines = motion_lines(off);
    const std::string on_lines  = motion_lines(on);
    CHECK(! off_lines.empty());
    // The first line that differs, if any.
    size_t at = 0;
    while (at < std::min(off_lines.size(), on_lines.size()) && off_lines[at] == on_lines[at])
        ++ at;
    const size_t line_start = off_lines.rfind('\n', at == 0 ? 0 : at - 1);
    const size_t from       = line_start == std::string::npos ? 0 : line_start + 1;
    INFO("line " << std::count(off_lines.begin(), off_lines.begin() + from, '\n') + 1 << ": off \"" << off_lines.substr(from, 80)
                 << "\", on \"" << on_lines.substr(from, 80) << "\"");
    // And the layers that take longer.
    const std::map<std::string, double> off_seconds = extrusion_seconds_by_z(off);
    const std::map<std::string, double> on_seconds  = extrusion_seconds_by_z(on);
    std::string                         slower;
    for (const auto &[z, seconds] : on_seconds)
        if (off_seconds.count(z) && seconds > off_seconds.at(z) + 0.5)
            slower += " Z " + z + ": " + std::to_string(off_seconds.at(z)) + " s to " + std::to_string(seconds) + " s;";
    INFO("slower layers:" << slower);
    CHECK(on_lines.size() == off_lines.size());
    CHECK(at == off_lines.size());
}

TEST_CASE("The max layer time step slows down the layers around a long bridge layer", "[Cooling][LayerTimeStep][Regression]")
{
    // The long bridge layer of "A long bridge layer is reported": layer 26, Z 5.20.
    DynamicPrintConfig config = bridge_fan_config();
    config.set_deserialize_strict({
        { "internal_bridge_speed", "50" },
        { "bridge_speed", "2" },
        { "slow_down_for_layer_cooling", "1" },
        { "slow_down_layer_time", "1" },
        { "slow_down_min_speed", "1" },
    });
    const LongLayerExport off = export_long_layers(mesh(TestMesh::bridge), config);
    SECTION("Off") {
        CHECK(off.warning.find("max layer time step") == std::string::npos);
    }
    SECTION("At 2") {
        config.set_deserialize_strict({ { "cooling_layer_time_step", "2" } });
        const LongLayerExport on = export_long_layers(mesh(TestMesh::bridge), config);
        INFO(on.warning);
        const std::map<std::string, double> before = extrusion_seconds_by_z(off.gcode);
        const std::map<std::string, double> after  = extrusion_seconds_by_z(on.gcode);
        REQUIRE(before.count("5.2") == 1);
        REQUIRE(after.count("5.2") == 1);
        const double bridge = after.at("5.2");
        INFO("bridge layer " << bridge << " s, " << before.at("5.2") << " s off");
        CHECK(bridge == Catch::Approx(before.at("5.2")).epsilon(0.01));
        // The deck layer above takes at least half as long, and the layers two away a quarter, within 5 %.
        for (const auto &[z, share] : std::vector<std::pair<std::string, double>>{ { "5.4", 0.5 }, { "4.8", 0.25 }, { "5.6", 0.25 } }) {
            INFO("Z " << z << ": " << before.at(z) << " s off, " << after.at(z) << " s on");
            CHECK(before.at(z) < share * bridge);
            CHECK(after.at(z) >= 0.95 * share * bridge);
        }
        // The legs below the bridge cannot take half as long at the 1 mm/s minimum speed: they slow down as far as
        // it allows, which is longer than the layer below them.
        INFO("Z 5: " << before.at("5") << " s off, " << after.at("5") << " s on");
        CHECK(after.at("5") > 10. * before.at("5"));
        CHECK(after.at("5") >= after.at("4.8"));
        // Far from the bridge the layers keep their time.
        CHECK(after.at("2") == Catch::Approx(before.at("2")).epsilon(0.01));
        // Only the bridge layer is named, not the layers the step slowed down.
        CHECK(on.warning.find("Layer 26 (Z 5.20 mm) takes about ") == 0);
        CHECK(on.warning.find("\nLayer ") == std::string::npos);
        CHECK(on.warning.find("\nThe max layer time step slowed down ") != std::string::npos);
    }
}
