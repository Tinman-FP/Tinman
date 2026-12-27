#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/AdaptivePaTest.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/AdaptivePAProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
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

// Tinman: the towers of the adaptive PA test share a plate. Each prints at its own speed and acceleration, and all of them
// at the PA of their height.
TEST_CASE("Adaptive pressure advance towers print side by side, each at its own speed and acceleration", "[AdaptivePressureAdvance][Calib]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "gcode_flavor",                      "klipper" },
        { "printable_area",                    "0x0,300x0,300x300,0x300" },
        { "machine_max_acceleration_extruding", "10000" },
        { "machine_max_acceleration_x",        "10000" },
        { "machine_max_acceleration_y",        "10000" },
        { "enable_pressure_advance",           "1" },
        { "pressure_advance",                  "0.05" },
        // Measurements the filament already has must not get into the test.
        { "adaptive_pressure_advance",         "1" },
        { "adaptive_pressure_advance_model",   "0.04,2,1000\n0.02,20,1000\n0.04,2,10000\n0.02,20,10000" },
        { "layer_height",                      0.2 },
        { "initial_layer_print_height",        0.2 },
        { "wall_loops",                        2 },
        { "top_shell_layers",                  0 },
        { "bottom_shell_layers",               0 },
        { "sparse_infill_density",             0 },
        { "outer_wall_speed",                  300 },
        { "inner_wall_speed",                  300 },
        { "default_acceleration",              "9000" },
        { "outer_wall_acceleration",           "7000" },
        { "inner_wall_acceleration",           "7000" },
        { "initial_layer_acceleration",        "500" },
        { "filament_max_volumetric_speed",     "50" },
        { "slow_down_for_layer_cooling",       "0" },
        { "small_perimeter_speed",             "100%" },
        { "skirt_loops",                       0 },
        { "brim_type",                         "no_brim" },
        { "seam_position",                     "back" },
        { "print_sequence",                    "by layer" },
        { "reduce_crossing_wall",              GENERATE(0, 1) },
    });
    const std::vector<double> speeds{ 40., 60., 80. };
    const std::vector<double> accelerations = GENERATE(std::vector<double>{ 800. }, std::vector<double>{ 800., 2500. });
    CAPTURE(accelerations.size(), config.opt_bool("reduce_crossing_wall"));
    AdaptivePaPlan plan;
    plan.start = 0.01;
    plan.end   = 0.03;
    plan.step  = 0.002;
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Tower;
    params.start = plan.start;
    params.end   = plan.end;
    params.step  = plan.step;
    const int height = calibration_step_count(params.start, params.end, params.step);
    REQUIRE(height == 11);

    // A row for each acceleration.
    const double       width  = 40.;
    std::vector<Vec2d> places = adaptive_pa_tower_block(speeds.size() * accelerations.size(), accelerations.size(), 60.).places;
    Model              model;
    for (size_t i = 0; i < places.size(); ++i) {
        places[i] += Vec2d(150., 150.);
        add_adaptive_pa_tower(model, speeds[i % speeds.size()], accelerations[i / speeds.size()], width, height, 0.4)
            .instances.front()->set_offset(Vec3d(places[i].x(), places[i].y(), 0.));
    }
    Print print;
    for (ModelObject *object : model.objects)
        print.auto_assign_extruders(object);
    print.apply(model, config);
    REQUIRE(print.validate().string.empty());
    print.set_calib_params(params);
    std::istringstream lines(Test::gcode(print));
    for (const PrintObject *object : print.objects())
        CHECK(object->step_state_with_warnings(posSupportMaterial).warnings.empty());

    struct Walls { std::set<double> speeds, accelerations; double length{ 0. }; int seams{ 0 }, seams_on_ridge{ 0 }; };
    std::map<size_t, Walls>              towers;
    std::map<double, std::set<double>>   pa_by_layer;
    double pa = -1., z = 0., speed = 0., acceleration = 0., x = 0., y = 0.;
    bool   wall = false, outer = false, travelled = false;
    // How close the nozzle comes to a front corner, where the PA is read, on its way to a tower.
    double     closest_travel = 1000.;
    const auto distance       = [](const Vec2d &point, const Vec2d &a, const Vec2d &b) {
        const Vec2d ab = b - a;
        return (a + ab * std::clamp((point - a).dot(ab) / ab.squaredNorm(), 0., 1.) - point).norm();
    };
    for (std::string line; std::getline(lines, line);) {
        double value = 0.;
        if (std::sscanf(line.c_str(), ";Z:%lf", &value) == 1)
            z = value;
        else if (line.rfind("SET_PRESSURE_ADVANCE ADVANCE=", 0) == 0)
            pa = std::stod(line.substr(std::string("SET_PRESSURE_ADVANCE ADVANCE=").size()));
        else if (std::sscanf(line.c_str(), "SET_VELOCITY_LIMIT ACCEL=%lf", &value) == 1 || std::sscanf(line.c_str(), "M204 S%lf", &value) == 1)
            acceleration = value;
        else if (line.rfind(";TYPE:", 0) == 0) {
            outer = line == ";TYPE:Outer wall";
            wall  = outer || line == ";TYPE:Inner wall";
        }
        else if (line.rfind("G1 ", 0) == 0) {
            const double from_x = x, from_y = y;
            if (const size_t at = line.find(" X"); at != std::string::npos)
                x = std::stod(line.substr(at + 2));
            if (const size_t at = line.find(" Y"); at != std::string::npos)
                y = std::stod(line.substr(at + 2));
            if (const size_t at = line.find(" F"); at != std::string::npos)
                speed = std::stod(line.substr(at + 2)) / 60.;
            const double length   = std::hypot(x - from_x, y - from_y);
            const bool   extrudes = line.find(" E") != std::string::npos && line.find(" E-") == std::string::npos && length > 0.;
            if (wall && extrudes && z > 0.3) {
                const Vec2d here(x, y);
                const size_t at = std::min_element(places.begin(), places.end(), [&here](const Vec2d &a, const Vec2d &b) {
                    return (a - here).squaredNorm() < (b - here).squaredNorm(); }) - places.begin();
                Walls &tower = towers[at];
                tower.length += length;
                if (outer && travelled) {
                    ++tower.seams;
                    if (std::abs(from_x - places[at].x()) < 0.5 && from_y - places[at].y() > 0.5 * width)
                        ++tower.seams_on_ridge;
                }
                // The undersides of the marks are overhangs, which may slow down.
                if (length > 5.) {
                    tower.speeds.insert(std::round(speed));
                    tower.accelerations.insert(acceleration);
                }
                pa_by_layer[z].insert(pa);
            }
            if (length > 0.) {
                travelled = !extrudes;
                if (travelled && z > 0.3)
                    for (const Vec2d &place : places)
                        closest_travel = std::min(closest_travel, distance(place - Vec2d(0., 0.5 * width), Vec2d(from_x, from_y), Vec2d(x, y)));
            }
        }
    }
    REQUIRE(towers.size() == speeds.size() * accelerations.size());
    for (const auto &[place, walls] : towers) {
        CAPTURE(place);
        CHECK(walls.speeds == std::set<double>{ speeds[place % speeds.size()] });
        CHECK(walls.accelerations == std::set<double>{ accelerations[place / speeds.size()] });
        // The seam keeps to the ridge at the back, off the numbers and the corners.
        CHECK(walls.seams == 54);
        CHECK(walls.seams_on_ridge == walls.seams);
        // Two loops of about 135 mm on each of 54 layers.
        CHECK(walls.length > 54. * 2. * 125.);
    }
    // It leaves strands on the walls it crosses. In the FibreSeek print of 2026-12-26 it passed 1.7 mm from a front corner.
    CHECK(closest_travel > 10.);
    REQUIRE(pa_by_layer.size() == 54);
    for (const auto &[top, values] : pa_by_layer) {
        CAPTURE(top);
        REQUIRE(values.size() == 1);
        CHECK_THAT(*values.begin(), Catch::Matchers::WithinAbs(adaptive_pa_tower_value(plan, top - 0.1), 1e-5));
    }
}
