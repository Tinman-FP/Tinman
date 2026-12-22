#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "libslic3r/AdaptivePaTest.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/AdaptivePAProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/calib.hpp"
#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

// The speeds, in mm/s, the adaptive pressure advance comments report for the extrusions above the first layer.
static std::vector<double> adaptive_pa_speeds_above_first_layer(const std::string &gcode)
{
    const std::string token = "; APA Speed Used: ";
    std::vector<double> speeds;
    int layer = 0;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line.rfind(";LAYER_CHANGE", 0) == 0)
            ++layer;
        else if (layer > 1 && line.rfind(token, 0) == 0)
            speeds.push_back(std::stod(line.substr(token.size())));
    }
    return speeds;
}

// The cooling buffer drops a G1 F that repeats the feedrate the preceding travel set, so the wall
// extrusion then inherits the travel feedrate without a G1 F line of its own.
TEST_CASE("Adaptive pressure advance reads the speed of an extrusion that inherits the travel feedrate", "[AdaptivePressureAdvance]")
{
    const int travel_speed = GENERATE(120, 150);
    DYNAMIC_SECTION("travel speed " << travel_speed) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({
            { "gcode_flavor",                      "marlin2" },
            { "gcode_comments",                    1 },
            { "enable_pressure_advance",           "1" },
            { "adaptive_pressure_advance",         "1" },
            { "adaptive_pressure_advance_model",   "0.08,1,4000\n0.04,20,4000\n0.08,1,100000\n0.04,20,100000" },
            { "pressure_advance",                  "0.08" },
            { "wall_loops",                        1 },
            { "sparse_infill_density",             0 },
            { "top_shell_layers",                  0 },
            { "bottom_shell_layers",               0 },
            { "skirt_loops",                       0 },
            { "brim_type",                         "no_brim" },
            { "initial_layer_speed",               30 },
            // the wall speed must not be capped by the volumetric limit
            { "filament_max_volumetric_speed",     "200" },
            { "outer_wall_speed",                  150 },
            { "inner_wall_speed",                  150 },
            { "travel_speed",                      travel_speed },
            { "initial_layer_travel_speed",        travel_speed },
            { "slow_down_for_layer_cooling",       "0" },
            { "slow_down_layer_time",              "0" },
            { "enable_overhang_speed",             "0" },
            { "wipe",                              "0" },
            { "retraction_length",                 "0" },
        });
        const std::string gcode = slice({ cube(20) }, config);

        const std::vector<double> speeds = adaptive_pa_speeds_above_first_layer(gcode);
        REQUIRE(!speeds.empty());
        // every wall above the first layer prints at the wall speed, whatever the travel speed
        for (const double speed : speeds)
            CHECK_THAT(speed, Catch::Matchers::WithinAbs(150.0, 0.01));
    }
}

TEST_CASE("The adaptive pressure advance model validator ignores whitespace around the values", "[AdaptivePressureAdvance]")
{
    CHECK(AdaptivePAProcessor::validate_adaptive_pa_model("0.027, 8.1416, 2000.0\n0.017,\t20.354, 10000.0").empty());
    CHECK(AdaptivePAProcessor::validate_adaptive_pa_model("0.027,8.1416,2000.0\n0.017,20.354,10000.0").empty());
    // the values themselves are still checked, and whitespace inside a number is not a number
    CHECK_FALSE(AdaptivePAProcessor::validate_adaptive_pa_model("0.027, 0, 2000.0").empty());
    CHECK_FALSE(AdaptivePAProcessor::validate_adaptive_pa_model("0.0 27, 8.1416, 2000.0").empty());
    CHECK_FALSE(AdaptivePAProcessor::validate_adaptive_pa_model("0.027, 8.1416, x").empty());
}

TEST_CASE("The default adaptive pressure advance model holds no measurements", "[AdaptivePressureAdvance]")
{
    const std::string default_model = DynamicPrintConfig::full_print_config().opt_string("adaptive_pressure_advance_model", 0u);
    CHECK_FALSE(AdaptivePAProcessor::adaptive_pa_model_has_measurements(default_model));
    CHECK_FALSE(AdaptivePAProcessor::adaptive_pa_model_has_measurements(""));
    CHECK(AdaptivePAProcessor::adaptive_pa_model_has_measurements("0.04,3.96,3000"));
}

// The warnings Print::validate raises about the adaptive pressure advance model.
static std::vector<std::string> adaptive_pa_model_warnings(const std::string &model)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_pressure_advance",   "1" },
        { "adaptive_pressure_advance", "1" },
        // the default config fails validation on relative extrusion without a G92 E0 at each layer
        { "use_relative_e_distances",  "0" },
    });
    // set as a value so that an empty model stays one filament column, as a preset holds it
    config.option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values = { model };
    Print print;
    Model model_instance;
    init_print({ cube(20) }, print, model_instance, config);
    std::vector<StringObjectException> warnings;
    const StringObjectException error = print.validate(&warnings);
    INFO(error.string);
    REQUIRE(error.string.empty());
    std::vector<std::string> texts;
    for (const StringObjectException &warning : warnings)
        if (warning.opt_key == "adaptive_pressure_advance_model")
            texts.push_back(warning.string);
    return texts;
}

TEST_CASE("Slicing warns when adaptive pressure advance is enabled without a model", "[AdaptivePressureAdvance]")
{
    const std::string default_model = DynamicPrintConfig::full_print_config().opt_string("adaptive_pressure_advance_model", 0u);
    const std::string model = GENERATE_COPY(default_model, std::string());
    const std::vector<std::string> warnings = adaptive_pa_model_warnings(model);
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().find("no measurements") != std::string::npos);
}

TEST_CASE("Slicing accepts an adaptive pressure advance model typed with spaces after the commas", "[AdaptivePressureAdvance]")
{
    CHECK(adaptive_pa_model_warnings("0.027, 8.1416, 2000.0\n0.027, 20.354, 2000.0\n0.017, 8.1416, 10000.0\n0.017, 20.354, 10000.0").empty());
}

// Tinman: PA (s), flow (mm3/s) and acceleration (mm/s2) are different units, so each is checked against its
// own range and not against the others; a model whose values are out of range stops the slice instead
// (test_calib.cpp, "Invalid enabled Adaptive PA blocks print validation").
TEST_CASE("Slicing accepts an adaptive pressure advance model whose flow is below its pressure advance", "[AdaptivePressureAdvance]")
{
    CHECK(adaptive_pa_model_warnings("0.5,0.2,2000\n0.4,0.1,10000").empty());
}

// Tinman: the check tower prints the same walls with fixed and adaptive PA in turn, and its upper half at half speed.
TEST_CASE("The adaptive pressure advance check tower switches between fixed and adaptive bands", "[AdaptivePressureAdvance][Calib]")
{
    TriangleMesh tower;
    REQUIRE(tower.ReadSTLFile((std::string(PROFILES_DIR) + "/../calib/pressure_advance/adaptive_pa_check.stl").c_str()));
    CHECK_THAT(tower.bounding_box().size().z(), Catch::Matchers::WithinAbs(adaptive_pa_check_bands * adaptive_pa_check_band_height, 1e-3));

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "gcode_flavor",                      "klipper" },
        { "enable_pressure_advance",           "1" },
        { "pressure_advance",                  "0.05" },
        { "adaptive_pressure_advance",         "1" },
        // Adaptive PA never lands on the fixed 0.05: 0.04 at 2 mm3/s down to 0.02 at 20 mm3/s.
        { "adaptive_pressure_advance_model",   "0.04,2,1000\n0.02,20,1000\n0.04,2,10000\n0.02,20,10000" },
        { "layer_height",                      0.2 },
        { "initial_layer_print_height",        0.2 },
        { "wall_loops",                        2 },
        { "top_shell_layers",                  0 },
        { "bottom_shell_layers",               0 },
        { "sparse_infill_density",             15 },
        { "outer_wall_speed",                  100 },
        { "inner_wall_speed",                  160 },
        { "filament_max_volumetric_speed",     "50" },
        { "slow_down_for_layer_cooling",       "0" },
        { "enable_overhang_speed",             "0" },
        { "small_perimeter_speed",             "100%" },
        { "skirt_loops",                       0 },
        { "brim_type",                         "no_brim" },
        { "use_relative_e_distances",          "0" },
    });
    Print print;
    Model model;
    init_print({ tower }, print, model, config);
    Calib_Params params;
    params.mode = CalibMode::Calib_Adaptive_PA_Check;
    params.step = adaptive_pa_check_band_height;
    print.set_calib_params(params);
    std::istringstream lines(Test::gcode(print));
    // Its grooves and labels must not raise the "floating cantilever" warning.
    CHECK(print.objects().front()->step_state_with_warnings(posSupportMaterial).warnings.empty());

    // The PA in force and the speeds of the outer walls, by layer top.
    std::map<double, std::set<double>> pa_by_layer, speed_by_layer;
    double pa = -1., z = 0., speed = 0.;
    bool   outer_wall = false;
    for (std::string line; std::getline(lines, line);) {
        double value = 0.;
        if (std::sscanf(line.c_str(), ";Z:%lf", &value) == 1)
            z = value;
        else if (const size_t at = line.find("SET_PRESSURE_ADVANCE ADVANCE="); at == 0)
            pa = std::stod(line.substr(std::string("SET_PRESSURE_ADVANCE ADVANCE=").size()));
        else if (line.rfind(";TYPE:", 0) == 0)
            outer_wall = line == ";TYPE:Outer wall";
        else if (line.rfind("G1 ", 0) == 0) {
            if (const size_t f = line.find(" F"); f != std::string::npos)
                speed = std::stod(line.substr(f + 2)) / 60.;
            const bool extrudes = line.find(" E") != std::string::npos && line.find(" E-") == std::string::npos && line.find(" X") != std::string::npos;
            if (outer_wall && extrudes && z > 0.3) {
                pa_by_layer[z].insert(pa);
                speed_by_layer[z].insert(speed);
            }
        }
    }
    REQUIRE(pa_by_layer.size() > 150);
    for (const auto &[top, values] : pa_by_layer) {
        CAPTURE(top);
        const double mid = top - 0.1;
        for (const double value : values) {
            if (adaptive_pa_check_band_is_fixed(mid, adaptive_pa_check_band_height))
                CHECK_THAT(value, Catch::Matchers::WithinAbs(0.05, 1e-6));
            else {
                CHECK(value < 0.0401);
                CHECK(value > 0.0199);
            }
        }
        for (const double value : speed_by_layer[top])
            CHECK_THAT(value, Catch::Matchers::WithinAbs(adaptive_pa_check_band_is_slow(mid, adaptive_pa_check_band_height) ? 50. : 100., 0.5));
    }
}
