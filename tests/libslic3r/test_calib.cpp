#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include "libslic3r/CustomGCode.hpp"
#include <sstream>
#include <memory>
#include <string>
#include <limits>
#include <map>
#include <optional>
#include <vector>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Model.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/GCode.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/GCode/AdaptivePAProcessor.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"

using namespace Slic3r;

TEST_CASE("Calibration steps stay within the requested range", "[Calib][Regression]")
{
    CHECK(calibration_step_count(20, 200, 10) == 19);
    CHECK(calibration_step_count(25, 106, 20) == 5);
    CHECK(calibration_step_count(270, 230, 5) == 9);
    CHECK(calibration_step_count(0.f, .08f, .002f) == 41);
    CHECK_THROWS(calibration_step_count(0, 1, 0));
    CHECK_THROWS(calibration_step_count(0, 1, -1));
    CHECK_THROWS(calibration_step_count(0, std::numeric_limits<double>::infinity(), 1));
    CHECK_THROWS(calibration_step_count(0, 1, 1e-20));
    for (int layer = 0; layer < 100; ++layer) {
        CHECK(calibration_value_for_layer(25, 106, 20, layer, 100) <= 106);
        CHECK(calibration_value_for_layer(270, 230, 5, layer, 100) >= 230);
    }
    CHECK(calibration_value_for_layer(25, 106, 20, 99, 100) == 105);
    CHECK(calibration_value_for_layer(20, 200, 10, 0, 1) == 20);
    CHECK(calibration_value_for_layer(20, 200, 10, -1, 0) == 20);
    CHECK(calibration_value_for_layer(20, 200, 0, 99, 100) == 200);
}

TEST_CASE("Belt calibration bands stop at the last whole step", "[Calib][Regression]")
{
    // A range that isn't a whole number of steps: the tower holds floor(range / step) + 1 bands.
    CHECK(calibration_value_for_ratio(0.02f, 0.036f, 0.01f, 0.f) == Catch::Approx(0.02f));
    CHECK(calibration_value_for_ratio(0.02f, 0.036f, 0.01f, 1.f) == Catch::Approx(0.03f));
    CHECK(calibration_value_for_ratio(30.f, 46.f, 10.f, 0.99f) == Catch::Approx(40.f));
    CHECK(calibration_value_for_ratio(30.f, 46.f, 10.f, 1.f) == Catch::Approx(40.f));
    for (float ratio = 0.f; ratio <= 1.f; ratio += 0.05f) {
        CHECK(calibration_value_for_ratio(0.02f, 0.036f, 0.01f, ratio) <= 0.036f);
        CHECK(calibration_value_for_ratio(270.f, 230.f, 15.f, ratio) >= 230.f);
    }
    // Whole steps still reach the end value, and step 0 ramps continuously.
    CHECK(calibration_value_for_ratio(0.f, 0.08f, 0.02f, 1.f) == Catch::Approx(0.08f));
    CHECK(calibration_value_for_ratio(20.f, 200.f, 0.f, 0.5f) == Catch::Approx(110.f));
}

TEST_CASE("VFA speed changes align with every 25-layer block", "[Calib][Regression]")
{
    for (int bands : {2, 3, 19, 41}) {
        for (int layer = 0; layer < bands * vfa_layers_per_block; ++layer) {
            CAPTURE(bands, layer);
            CHECK(calibration_value_for_layer(20, 20 + (bands - 1) * 10, 10, layer,
                bands * vfa_layers_per_block) == 20 + (layer / vfa_layers_per_block) * 10);
        }
    }
}

TEST_CASE("VFA flow adjustment respects the nozzle and the requested speed grid", "[Calib][Regression]")
{
    for (double nozzle : {.2, .4, .6, .8, 1.0}) {
        const auto plan = plan_vfa_calibration(nozzle, nozzle * 1.125, nozzle / 2., .06, nozzle * .75,
            200, 25, 205, 20, {});
        CAPTURE(nozzle);
        REQUIRE(plan.reachable);
        CHECK(plan.layer_height == nozzle / 2.);
        CHECK(plan.end_speed == 205);
    }
    SECTION("choose the largest suitable height, regardless of input order") {
        const auto plan = plan_vfa_calibration(.4, .45, .2, .08, .3, 8, 25, 205, 20,
            {.08, .16, .12, .08, .4, -1, std::numeric_limits<double>::quiet_NaN()});
        REQUIRE(plan.reachable);
        CHECK(plan.layer_height == .08);
        CHECK(plan.end_speed == 205);
    }
    SECTION("lower speed from a nonzero-origin grid without exceeding flow") {
        const auto plan = plan_vfa_calibration(.4, .45, .2, .08, .3, 5, 25, 205, 20, {.08, .12});
        REQUIRE(plan.reachable);
        CHECK(plan.end_speed == 125);
        CHECK(plan.end_speed * Flow(.45, plan.layer_height, .4).mm3_per_mm() <= 5);
    }
    SECTION("do not claim success when start plus step is already unreachable") {
        const auto plan = plan_vfa_calibration(.4, .45, .2, .08, .3, 1, 100, 200, 20, {.08});
        CHECK_FALSE(plan.reachable);
    }
    SECTION("missing candidates must not override flow limits") {
        const auto plan = plan_vfa_calibration(.4, .45, .2, .08, .3, 8, 25, 205, 20, {});
        REQUIRE(plan.reachable);
        CHECK(plan.end_speed == 85);
    }
    SECTION("large nozzles can exceed even a high volumetric cap") {
        const auto plan = plan_vfa_calibration(1., 1.125, .5, .06, .75, 100, 25, 205, 20, {});
        REQUIRE(plan.reachable);
        CHECK(plan.end_speed == 185);
        CHECK(plan.end_speed * Flow(1.125, plan.layer_height, 1.).mm3_per_mm() <= 100);
    }
    SECTION("default height also respects printer limits") {
        const auto plan = plan_vfa_calibration(.8, .9, .4, .08, .3, 100, 25, 205, 20, {});
        CHECK(plan.layer_height == .3);
    }
    CHECK_THROWS(plan_vfa_calibration(.4, .45, .2, .3, .1, 8, 25, 205, 20, {}));
    CHECK_THROWS(plan_vfa_calibration(.4, .45, .2, .08, .3, -1, 25, 205, 20, {}));
    CHECK_THROWS(plan_vfa_calibration(.4, .1, .2, .08, .3, 8, 25, 205, 20, {}));
}

TEST_CASE("PA line footprint includes line width and optional labels", "[Calib][Regression]")
{
    GCode generator;
    PrintConfig config;
    generator.apply_print_config(config);
    CalibPressureAdvanceLine lines(&generator);
    const BoundingBoxf bed(Vec2d(0, 0), Vec2d(256, 256));
    lines.draw_numbers() = false;
    const auto plain = lines.print_extents(bed);
    lines.draw_numbers() = true;
    const auto labelled = lines.print_extents(bed);
    CHECK(plain.min.x() < 78.);
    CHECK(plain.max.x() > 158.);
    CHECK(labelled.min.x() == plain.min.x());
    CHECK(labelled.max.x() > plain.max.x() + 24.);
    CHECK(labelled.min.y() == 0.);
    CHECK(labelled.max.y() == 256.);
}

TEST_CASE("PA line preview reports thickness independently of Z offset", "[Calib][Regression]")
{
    GCode generator;
    PrintConfig config;
    config.initial_layer_print_height.value = .2;
    config.z_offset.value = .1;
    generator.apply_print_config(config);
    generator.writer().set_extruders({0});
    generator.writer().set_extruder(0);
    CalibPressureAdvanceLine lines(&generator);
    lines.set_speed(100, 20);
    const auto output = lines.generate_test(0, .002, 3);
    const std::string tag = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height);
    std::istringstream stream(output);
    std::string line;
    int heights = 0;
    while (std::getline(stream, line)) {
        if (line.rfind(tag, 0) == 0) {
            CHECK(std::stod(line.substr(tag.size())) == Catch::Approx(.2));
            ++heights;
        }
    }
    CHECK(heights == 2);
}

TEST_CASE("Adaptive PA accepts complete numeric measurements and rejects malformed values", "[Calib][Regression]")
{
    // Tinman: any complete, finite number, each value within its own range; PA, flow and acceleration
    // are different units and are not compared with each other.
    for (const auto* valid : {"", "\n", "0.02,10,1000", " 0.02, 10, 1000\r\n0.03,20,2000\n", "2e-2,1e1,1e3", "0.1,0.05,0.01"}) {
        CAPTURE(valid);
        CHECK(AdaptivePAProcessor::validate_adaptive_pa_model(valid).empty());
    }
    for (const auto* invalid : {"0.02.3,10,1000", "0.02,10.2.3,1000", "0.02,10,1000x", "nan,10,1000", "0.02,inf,1000",
         "0.02,10,1e999", "-0.02,10,1000", "2,10,1000", "0.02,0,1000", "0.02,10,0", "0.02,10", "0.02,10,", "0.02,10,1000,3",
         "0.02,10,1000,", ",0.02,10,1000", "0.02,-10,1000", "0.02,10,-1000"}) {
        CAPTURE(invalid);
        CHECK_FALSE(AdaptivePAProcessor::validate_adaptive_pa_model(invalid).empty());
    }
    CHECK_THAT(AdaptivePAProcessor::validate_adaptive_pa_model("0.02,10,1000\n0.03,20,2000oops"),
               Catch::Matchers::ContainsSubstring("Line 2"));
}

TEST_CASE("Invalid enabled Adaptive PA blocks print validation without a warning sink", "[Calib][Regression]")
{
    // A malformed model, and well-formed numbers outside their ranges.
    // Malformed text (including text that holds no non-zero number) and numbers outside their ranges.
    const std::string model_str = GENERATE(as<std::string>{}, "0.02,10,1000oops", "-0.02,10,1000", "0.02,0,1000", "0.02,10,1000,",
                                           "garbage", "0,0,", "0,0,0\n0,0");
    CAPTURE(model_str);
    Model model;
    auto* object = model.add_object("cube", "", make_cube(20, 20, 20));
    object->add_instance();
    object->ensure_on_bed();
    auto config = DynamicPrintConfig::full_print_config();
    config.set_key_value("enable_pressure_advance", new ConfigOptionBools{true});
    config.set_key_value("adaptive_pressure_advance", new ConfigOptionBools{true});
    config.set_key_value("adaptive_pressure_advance_model", new ConfigOptionStrings{model_str});
    Print print;
    print.auto_assign_extruders(object);
    print.apply(model, config);
    CHECK_THAT(print.validate().string, Catch::Matchers::ContainsSubstring("Invalid Adaptive Pressure Advance"));
    std::vector<StringObjectException> warnings;
    CHECK_THAT(print.validate(&warnings).string, Catch::Matchers::ContainsSubstring("Invalid Adaptive Pressure Advance"));
}

TEST_CASE("An unfilled Adaptive PA model only warns about missing measurements", "[Calib][Regression]")
{
    // Blank, or the all-zero placeholder the option ships with.
    const std::string default_model = DynamicPrintConfig::full_print_config().opt_string("adaptive_pressure_advance_model", 0u);
    const std::string model_str     = GENERATE_COPY(default_model, std::string(), std::string("\n"), std::string("0, 0, 0"));
    CAPTURE(model_str);
    CHECK(AdaptivePAProcessor::adaptive_pa_model_is_unset(model_str));
    Model model;
    auto* object = model.add_object("cube", "", make_cube(20, 20, 20));
    object->add_instance();
    object->ensure_on_bed();
    auto config = DynamicPrintConfig::full_print_config();
    config.set_key_value("enable_pressure_advance", new ConfigOptionBools{true});
    config.set_key_value("adaptive_pressure_advance", new ConfigOptionBools{true});
    config.set_key_value("adaptive_pressure_advance_model", new ConfigOptionStrings{model_str});
    // The default config fails validation on relative extrusion without a G92 E0 at each layer.
    config.set_key_value("use_relative_e_distances", new ConfigOptionBool(false));
    Print print;
    print.auto_assign_extruders(object);
    print.apply(model, config);
    CHECK_THAT(print.validate().string, !Catch::Matchers::ContainsSubstring("Adaptive Pressure Advance"));
    std::vector<StringObjectException> warnings;
    CHECK_THAT(print.validate(&warnings).string, !Catch::Matchers::ContainsSubstring("Adaptive Pressure Advance"));
    bool warned = false;
    for (const StringObjectException& warning : warnings)
        warned = warned || warning.opt_key == "adaptive_pressure_advance_model";
    CHECK(warned);
}

TEST_CASE("Only a blank or all-zero Adaptive PA model counts as unfilled", "[Calib][Regression]")
{
    for (const auto* filled : {"garbage", "0,0,", "0,0", "0,0,0,0", "0,0,0x", "0.02,10,1000", "0,0,0\n0.02,10,1000"}) {
        CAPTURE(filled);
        CHECK_FALSE(AdaptivePAProcessor::adaptive_pa_model_is_unset(filled));
    }
}

namespace {

// The width-resolution getters are protected; expose them so the resolution can be asserted directly.
struct PaPatternProbe : public CalibPressureAdvancePattern
{
    using CalibPressureAdvancePattern::CalibPressureAdvancePattern;
    using CalibPressureAdvancePattern::line_width;
    using CalibPressureAdvancePattern::line_width_first_layer;
    using CalibPressureAdvancePattern::number_spacing;
};

} // namespace

TEST_CASE("Zero calibration line width resolves to a positive default", "[Calib][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"line_width", "0"},
        {"initial_layer_line_width", "0"},
    });

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Calib_Params params;
    params.mode = CalibMode::Calib_PA_Pattern;

    PaPatternProbe pattern(params, config, /* is_bbl_machine */ true, *model.objects.front(), Vec3d(0, 0, 0));

    REQUIRE(pattern.line_width() > 0.);
    REQUIRE(pattern.line_width_first_layer() > 0.);
}

namespace {

struct EndState { double final_e; double max_e; };

EndState simulate_absolute_e(const std::string &gcode)
{
    double final_e = 0.;
    double max_e   = 0.;

    std::istringstream lines(gcode);
    std::string        line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::string        op;
        if (!(words >> op))
            continue;
        if (op != "G1" && op != "G0" && op != "G92")
            continue;

        std::string word;
        while (words >> word) {
            if (word.size() >= 2 && word[0] == 'E') {
                final_e = std::stod(word.substr(1));
                max_e   = std::max(max_e, final_e);
                break;
            }
        }
    }

    return {final_e, max_e};
}

} // namespace

TEST_CASE("PA pattern resets the extruder after the final layer in absolute E mode", "[Calib][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"use_relative_e_distances", "0"},
        {"line_width", "0.45"},
        {"initial_layer_line_width", "0.45"},
    });

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.08;
    params.step  = 0.002;

    CalibPressureAdvancePattern pattern(params, config, /* is_bbl_machine */ false, *model.objects.front(), Vec3d(0, 0, 0));
    const CustomGCode::Info     info = pattern.generate_custom_gcodes(config, /* is_bbl_machine */ false, *model.objects.front(),
                                                                      Vec3d(0, 0, 0));

    std::string gcode;
    for (const CustomGCode::Item &item : info.gcodes)
        gcode += item.extra;

    const EndState state = simulate_absolute_e(gcode);

    REQUIRE(state.max_e > 1.);
    REQUIRE_THAT(state.final_e, Catch::Matchers::WithinAbs(0., 1e-9));
}

TEST_CASE("Retraction tower bands are 1 mm whatever rounding the layer tops carry", "[Calib][Regression]")
{
    // A 0 to 2 mm test in 0.1 mm steps, cut like Plater::calib_retraction: a 0.4 mm base, then 21 bands of 1 mm.
    for (const double layer_height : {0.2, 0.1, 0.05}) {
        CAPTURE(layer_height);
        const int           layers_per_mm = int(std::lround(1. / layer_height));
        std::map<long, int> layers_per_band; // length in 0.1 mm -> layers
        // A running sum of layer heights, as the slicer builds print_z.
        for (double z = layer_height; z < 21.4 + 1e-6; z += layer_height)
            ++layers_per_band[std::lround(retraction_tower_length(0., 0.1, z, layer_height) * 10.)];

        REQUIRE(layers_per_band.size() == 21);
        CHECK(layers_per_band.begin()->second == int(std::lround(0.4 / layer_height)) + layers_per_mm);
        for (auto band = std::next(layers_per_band.begin()); band != layers_per_band.end(); ++band) {
            CAPTURE(band->first);
            CHECK(band->second == layers_per_mm);
        }
        // The top layer never passes the requested end.
        CHECK(layers_per_band.rbegin()->first == 20);
    }
    // A layer top a hair either side of a boundary stays in the band it closes.
    for (const double top : {1.4, 2.4, 9.4})
        CHECK(retraction_tower_length(0., 0.1, top - 1e-9, 0.2) == retraction_tower_length(0., 0.1, top + 1e-9, 0.2));
}

TEST_CASE("A calibration keeps a wider outer brim from the print profile", "[Calib][Regression]")
{
    DynamicPrintConfig config;
    const auto with_brim = [&config](BrimType type, double width) -> const DynamicPrintConfig & {
        config.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(type));
        config.set_key_value("brim_width", new ConfigOptionFloat(width));
        return config;
    };
    const auto check = [](const CalibrationBrim &brim, BrimType type, double width) {
        CHECK(int(brim.type) == int(type));
        CHECK(brim.width == width);
    };
    // The CORE One L cases: a 30 mm outer brim for PMMA stays a 30 mm outer brim on the temperature tower,
    // and replaces the PA tower's 6 mm ears.
    check(calibration_brim(btOuterOnly, 5., with_brim(btOuterOnly, 30.)), btOuterOnly, 30.);
    check(calibration_brim(btEar, 6., with_brim(btOuterOnly, 30.)), btOuterOnly, 30.);
    // The Qidi case: an outer and inner brim replaces ears too.
    check(calibration_brim(btEar, 6., with_brim(btOuterAndInner, 25.)), btOuterAndInner, 25.);
    check(calibration_brim(btOuterOnly, 5., with_brim(btOuterAndInner, 12.)), btOuterAndInner, 12.);
    // A calibration's own inner brim stays when the profile's is outer only.
    check(calibration_brim(btOuterAndInner, 5., with_brim(btOuterOnly, 30.)), btOuterAndInner, 30.);
    // Ears and leading edge only widen the calibration's own brim.
    check(calibration_brim(btEar, 6., with_brim(btEar, 10.)), btEar, 10.);
    check(calibration_brim(btOuterOnly, 3., with_brim(btLeadingEdgeOnly, 8.)), btOuterOnly, 8.);
    check(calibration_brim(btOuterOnly, 5., with_brim(btEar, 10.)), btOuterOnly, 10.);
    // A narrower or equal profile brim never changes the calibration's own.
    check(calibration_brim(btEar, 6., with_brim(btOuterOnly, 2.)), btEar, 6.);
    check(calibration_brim(btEar, 6., with_brim(btOuterOnly, 6.)), btEar, 6.);
    // Types whose brim_width is not an outer brim keep the calibration's brim.
    for (const BrimType type : {btNoBrim, btAutoBrim, btPainted, btInnerOnly}) {
        CAPTURE(int(type));
        check(calibration_brim(btEar, 6., with_brim(type, 30.)), btEar, 6.);
    }
    check(calibration_brim(btOuterOnly, 5., DynamicPrintConfig()), btOuterOnly, 5.);
}

TEST_CASE("Tuning Guide tests load the guide's models onto the bed", "[Calib][TuningGuide][Regression]")
{
    const std::string  resources = std::string(PROFILES_DIR) + "/..";
    const BoundingBoxf bed(Vec2d(0., 0.), Vec2d(250., 220.)); // the smallest bed the guide's runs used
    struct Expected { TuningGuideTest test; size_t parts; Vec3d size; };
    const Expected expected[] = {
        {TuningGuideTest::Benchy, 1, {60., 31., 48.}},
        {TuningGuideTest::FirstLayer, 5, {40., 40., 0.8}},
        {TuningGuideTest::BondCheck, 1, {50., 5.39, 45.}},
        {TuningGuideTest::Cooling, 1, {100., 90., 20.8}},
        {TuningGuideTest::CoolingTo65, 1, {100., 90., 20.8}}, // the same plate, without the 70 degree fin
        {TuningGuideTest::Dimensional, 1, {227., 126., 6.}},
        {TuningGuideTest::Seams, 1, {120., 75., 15.}},
        {TuningGuideTest::TopSurface, 2, {145., 25.98, 4.}},
        {TuningGuideTest::TopSurfaceSpeed, 2, {145., 25.98, 4.}},
        {TuningGuideTest::VAL01, 1, {70., 132., 38.}}, // its pieces spread along Y
    };
    for (const Expected &test : expected) {
        const std::vector<TuningGuidePart> parts = tuning_guide_parts(test.test, bed);
        REQUIRE(parts.size() == test.parts);
        for (const TuningGuidePart &part : parts) {
            CAPTURE(part.file, part.name);
            Model model = Model::read_from_file(resources + "/" + part.file);
            REQUIRE(model.objects.size() == 1);
            const Vec3d size = model.objects.front()->mesh().bounding_box().size();
            CHECK_THAT(size.x(), Catch::Matchers::WithinAbs(test.size.x(), 0.05));
            CHECK_THAT(size.y(), Catch::Matchers::WithinAbs(test.size.y(), 0.05));
            CHECK_THAT(size.z(), Catch::Matchers::WithinAbs(test.size.z(), 0.05));
            // The whole part lands on the bed.
            CHECK(part.center.x() - size.x() / 2. >= bed.min.x());
            CHECK(part.center.x() + size.x() / 2. <= bed.max.x());
            CHECK(part.center.y() - size.y() / 2. >= bed.min.y());
            CHECK(part.center.y() + size.y() / 2. <= bed.max.y());
        }
    }
}

TEST_CASE("The fins-to-65 cooling plate is the cooling plate without its 70 degree fin", "[Calib][TuningGuide]")
{
    const std::string  resources = std::string(PROFILES_DIR) + "/..";
    const BoundingBoxf bed(Vec2d(0., 0.), Vec2d(250., 220.));
    const auto         volume = [&](TuningGuideTest test) {
        const std::vector<TuningGuidePart> parts = tuning_guide_parts(test, bed);
        REQUIRE(parts.size() == 1);
        Model model = Model::read_from_file(resources + "/" + parts.front().file);
        return double(model.objects.front()->mesh().volume());
    };
    // The fin is a sheared 10 x 3 x 10 mm slab (300 mm3); its "70" label adds about 1.7 mm3.
    CHECK_THAT(volume(TuningGuideTest::Cooling) - volume(TuningGuideTest::CoolingTo65), Catch::Matchers::WithinAbs(301.7, 1.));
}

TEST_CASE("Tuning Guide tests set only the object settings each test needs", "[Calib][TuningGuide][Regression]")
{
    const BoundingBoxf bed(Vec2d(0., 0.), Vec2d(300., 300.));
    // Like every calibration object, each part prints without support even when the profile turns it on.
    // Returns the settings a part sets besides that.
    const auto own_keys = [](const TuningGuidePart &part) {
        CAPTURE(part.name);
        REQUIRE(part.settings.has("enable_support"));
        CHECK_FALSE(part.settings.opt_bool("enable_support"));
        t_config_option_keys keys = part.settings.keys();
        keys.erase(std::find(keys.begin(), keys.end(), "enable_support"));
        return keys;
    };
    for (const TuningGuideTest test : {TuningGuideTest::Benchy, TuningGuideTest::FirstLayer, TuningGuideTest::BondCheck,
                                       TuningGuideTest::Cooling, TuningGuideTest::CoolingTo65, TuningGuideTest::Dimensional,
                                       TuningGuideTest::Seams, TuningGuideTest::VAL01}) {
        CAPTURE(int(test));
        for (const TuningGuidePart &part : tuning_guide_parts(test, bed))
            CHECK(own_keys(part).empty());
    }
    // The full-bed first layer reaches close to the edges, where a brim would run off the bed.
    const std::vector<TuningGuidePart> full_bed = tuning_guide_parts(TuningGuideTest::FullBedFirstLayer, bed);
    REQUIRE(full_bed.size() == 1);
    CHECK(own_keys(full_bed[0]) == t_config_option_keys{"brim_type"});
    CHECK(full_bed[0].settings.opt_enum<BrimType>("brim_type") == btNoBrim);
    // The top-surface A/B differs only in the top-surface path.
    const std::vector<TuningGuidePart> top = tuning_guide_parts(TuningGuideTest::TopSurface, bed);
    REQUIRE(top.size() == 2);
    CHECK(own_keys(top[0]) == t_config_option_keys{"top_surface_pattern"});
    CHECK(own_keys(top[1]) == t_config_option_keys{"top_surface_pattern"});
    CHECK(top[0].settings.opt_enum<InfillPattern>("top_surface_pattern") == ipMonotonicLine);
    CHECK(top[1].settings.opt_enum<InfillPattern>("top_surface_pattern") == ipMonotonic);
    CHECK(top[0].center.y() > top[1].center.y()); // A is the back row
}

TEST_CASE("The top-surface speed test compares the process's speed with half of it", "[Calib][TuningGuide]")
{
    const BoundingBoxf bed(Vec2d(0., 0.), Vec2d(300., 300.));
    const std::vector<TuningGuidePart> pattern = tuning_guide_parts(TuningGuideTest::TopSurface, bed);
    const auto speed = [](const TuningGuidePart &part) {
        const auto *option = part.settings.option<ConfigOptionFloatsNullable>("top_surface_speed");
        REQUIRE(option != nullptr);
        REQUIRE(option->size() == 1); // one value applies to every nozzle
        return option->get_at(0);
    };
    struct Case { double now; double back; double front; std::string back_name; std::string front_name; };
    for (const Case &test : {Case{60., 60., 30., "Top A - 60 mm/s", "Top B - 30 mm/s"}, Case{45., 45., 23., "Top A - 45 mm/s", "Top B - 23 mm/s"},
                             Case{1., 2., 1., "Top A - 2 mm/s", "Top B - 1 mm/s"}}) {
        CAPTURE(test.now);
        const std::vector<TuningGuidePart> rows = tuning_guide_parts(TuningGuideTest::TopSurfaceSpeed, bed, {}, test.now);
        REQUIRE(rows.size() == 2);
        CHECK(speed(rows[0]) == test.back);
        CHECK(speed(rows[1]) == test.front);
        CHECK(rows[0].name == test.back_name);
        CHECK(rows[1].name == test.front_name);
        for (size_t row = 0; row < rows.size(); ++row) {
            // Nothing but the speed is set, so both rows keep the process's pattern. Support stays off as in every test.
            t_config_option_keys keys = rows[row].settings.keys();
            std::sort(keys.begin(), keys.end());
            CHECK(keys == t_config_option_keys{"enable_support", "top_surface_speed"});
            CHECK_FALSE(rows[row].settings.opt_bool("enable_support"));
            // The models and places of the pattern test.
            CHECK(rows[row].file == pattern[row].file);
            CHECK(rows[row].center == pattern[row].center);
        }
    }
}

TEST_CASE("The top-surface speed test starts from the speed the filament lets the surface print at", "[Calib][TuningGuide]")
{
    const double mm3_per_mm = Flow(0.45f, 0.2f, 0.4f).mm3_per_mm();
    CHECK(printed_top_surface_speed(60., mm3_per_mm, 17.) == 60.);
    CHECK(printed_top_surface_speed(60., mm3_per_mm, 0.) == 60.); // no limit set
    // A soft filament: 3 mm3/s holds a 200 mm/s setting to about 37 mm/s, so half of the setting would be no slower.
    const double held = printed_top_surface_speed(200., mm3_per_mm, 3.);
    CHECK(held == std::floor(3. / mm3_per_mm));
    CHECK(held < 100.);
    // A setting of 0 asks the slicer for the filament's limit.
    CHECK(printed_top_surface_speed(0., mm3_per_mm, 3.) == held);
    CHECK(printed_top_surface_speed(0., mm3_per_mm, 0.) == 100.);
}

TEST_CASE("VAL01's pieces stand far enough apart for a wide brim", "[Calib][TuningGuide][Regression]")
{
    // In the guide's layout the pins stood 8 mm from the coupon plate, so a 30 mm brim filled the plate's
    // 8 mm holes and the bracket's M5 holes (CORE One L report, 2026-11-25).
    const std::string resources = std::string(PROFILES_DIR) + "/..";
    Model model = Model::read_from_file(resources + "/calib/tuning_guide/val01_v2.stl");
    REQUIRE(model.objects.size() == 1);
    std::vector<BoundingBoxf3> pieces;
    for (const TriangleMesh &piece : model.objects.front()->mesh().split())
        pieces.push_back(piece.bounding_box());
    REQUIRE(pieces.size() == 6); // bracket, coupon plate and four pins
    double closest = std::numeric_limits<double>::max();
    for (size_t i = 0; i < pieces.size(); ++i)
        for (size_t j = i + 1; j < pieces.size(); ++j) {
            // Pieces side by side in X (the pins) overlap in Y; the gap that matters is the one along Y.
            const double gap = std::max(pieces[i].min.y() - pieces[j].max.y(), pieces[j].min.y() - pieces[i].max.y());
            if (gap > 0.)
                closest = std::min(closest, gap);
        }
    CHECK(closest >= 30.);
}

TEST_CASE("The first-layer check spreads its squares across the bed", "[Calib][TuningGuide][Regression]")
{
    // On a 180 mm bed there is just room for the four corner squares beside the centre one.
    const BoundingBoxf small_bed(Vec2d(0., 0.), Vec2d(180., 180.));
    const std::vector<TuningGuidePart> squares = tuning_guide_parts(TuningGuideTest::FirstLayer, small_bed);
    REQUIRE(squares.size() == 5);
    CHECK(squares[0].center.isApprox(Vec2d(90., 90.)));
    for (size_t i = 0; i < squares.size(); ++i) {
        CAPTURE(squares[i].name);
        CHECK(squares[i].center.x() - 20. >= small_bed.min.x() + (i ? 20. : 0.) - EPSILON);
        CHECK(squares[i].center.y() + 20. <= small_bed.max.y() - (i ? 20. : 0.) + EPSILON);
        for (size_t j = i + 1; j < squares.size(); ++j) {
            const Vec2d apart = (squares[i].center - squares[j].center).cwiseAbs();
            CHECK(std::max(apart.x(), apart.y()) >= 45.); // never overlapping, and at least 5 mm apart
        }
    }
    // A bed too small for the corners gets the centre square only.
    const std::vector<TuningGuidePart> tiny = tuning_guide_parts(TuningGuideTest::FirstLayer, BoundingBoxf(Vec2d(0., 0.), Vec2d(160., 200.)));
    REQUIRE(tiny.size() == 1);
    CHECK(tiny[0].center.isApprox(Vec2d(80., 100.)));
}

TEST_CASE("The full-bed first layer covers 95 % of the bed in one layer", "[Calib][TuningGuide][Regression]")
{
    // The Snapmaker U1's printable area, where the U1 chat first printed this test (2026-12-01).
    const BoundingBoxf     bed(Vec2d(0.5, 1.), Vec2d(270.5, 271.));
    FullBedFirstLayerSetup setup;
    setup.first_layer_height = 0.25;
    const auto placed = [&bed, &setup]() {
        const std::vector<TuningGuidePart> parts = tuning_guide_parts(TuningGuideTest::FullBedFirstLayer, bed, setup);
        REQUIRE(parts.size() == 1);
        const TuningGuidePart &slab = parts.front();
        CHECK(slab.file == "calib/tuning_guide/first_layer_square.stl");
        CHECK(slab.size.z() == Catch::Approx(setup.first_layer_height)); // one layer
        const Vec2d half = slab.size.head<2>() / 2.;
        return BoundingBoxf(slab.center - half, slab.center + half);
    };
    const BoundingBoxf slab = placed();
    CHECK(slab.size().x() * slab.size().y() == Catch::Approx(0.95 * 270. * 270.));
    // 1 mm from the back and right edges; the spare room is at the front and left, clear of the U1's prime line at Y 3.
    CHECK(slab.max.x() == Catch::Approx(269.5));
    CHECK(slab.max.y() == Catch::Approx(270.));
    CHECK(slab.min.x() > bed.min.x() + 5.);
    CHECK(slab.min.y() > 3. + 3.);

    SECTION("a skirt keeps its distance from every edge") {
        setup.edge_clearance = 6.;
        const BoundingBoxf skirted = placed();
        CHECK(skirted.min.x() >= bed.min.x() + 6. - EPSILON);
        CHECK(skirted.min.y() >= bed.min.y() + 6. - EPSILON);
        CHECK(skirted.max.x() == Catch::Approx(bed.max.x() - 6.));
        CHECK(skirted.max.y() == Catch::Approx(bed.max.y() - 6.));
    }
    SECTION("an excluded corner is cut off on the side that keeps more of the slab") {
        // 18 x 28 mm at the front left, as on Bambu Lab printers.
        setup.excluded = {BoundingBoxf(Vec2d(0.5, 1.), Vec2d(18.5, 29.))};
        const BoundingBoxf cut = placed();
        CHECK(cut.min.x() == Catch::Approx(18.5 + 1.)); // a narrower slab keeps more than a shorter one
        CHECK(cut.min.y() == Catch::Approx(slab.min.y()));
        CHECK(cut.max == slab.max);
    }
    SECTION("an excluded area elsewhere on the bed changes nothing") {
        setup.excluded = {BoundingBoxf(Vec2d(0.5, 1.), Vec2d(3., 4.)), BoundingBoxf()};
        CHECK(placed().min == slab.min);
    }
    SECTION("the loaded square takes the slab's size") {
        const TuningGuidePart part  = tuning_guide_parts(TuningGuideTest::FullBedFirstLayer, bed, setup).front();
        Model                 model = Model::read_from_file(std::string(PROFILES_DIR) + "/../" + part.file);
        REQUIRE(model.objects.size() == 1);
        ModelObject &object = *model.objects.front();
        object.add_instance();
        const ModelVolume &volume    = *object.volumes.front();
        const ObjectID     loaded_id = volume.id();
        resize_tuning_guide_part(object, part);
        const BoundingBoxf3 box = object.instance_bounding_box(0);
        CHECK_THAT(box.size().x(), Catch::Matchers::WithinAbs(part.size.x(), 0.01));
        CHECK_THAT(box.size().y(), Catch::Matchers::WithinAbs(part.size.y(), 0.01));
        CHECK_THAT(box.size().z(), Catch::Matchers::WithinAbs(0.25, 0.001));
        CHECK_THAT(box.min.z(), Catch::Matchers::WithinAbs(0., 0.001)); // on the bed
        // The plate redraws a volume only when its id is new. Before, it kept showing the loaded 40 mm square.
        CHECK(volume.id() != loaded_id);
        CHECK_THAT(volume.get_convex_hull().bounding_box().size().x(), Catch::Matchers::WithinAbs(part.size.x(), 0.01));
    }
}

TEST_CASE("PA pattern role tags follow its printer, not the last slice", "[Calib][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    Model              model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.02;
    params.step  = 0.002;

    struct FlagGuard
    {
        bool saved = GCodeProcessor::s_IsBBLPrinter;
        ~FlagGuard() { GCodeProcessor::s_IsBBLPrinter = saved; }
    } guard;

    for (const bool is_bbl : {false, true}) {
        CAPTURE(is_bbl);
        // The GUI makes the pattern before a slice sets the flag, so the flag may still describe another printer.
        GCodeProcessor::s_IsBBLPrinter = !is_bbl;
        CalibPressureAdvancePattern pattern(params, config, is_bbl, *model.objects.front(), Vec3d(0, 0, 0));
        const CustomGCode::Info     info = pattern.generate_custom_gcodes(config, is_bbl, *model.objects.front(), Vec3d(0, 0, 0));

        std::string gcode;
        for (const CustomGCode::Item &item : info.gcodes)
            gcode += item.extra;

        CHECK(gcode.find(";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, is_bbl) + "Outer wall") != std::string::npos);
        CHECK(gcode.find(";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, !is_bbl)) == std::string::npos);
    }
}

// The patterns' values reached a FibreSeek as M900, which its Klipper firmware doesn't know, so every line printed alike.
TEST_CASE("PA pattern writes Klipper's pressure advance command for a FibreSeek", "[Calib][FibreSeek][Regression]")
{
    const bool         fibreseek = GENERATE(false, true);
    DynamicPrintConfig config    = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", "marlin"}, {"printer_model", fibreseek ? "FibreSeek Seeker 3" : "Ender-3"}});
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.02;
    params.step  = 0.002;
    CalibPressureAdvancePattern pattern(params, config, /* is_bbl_machine */ false, *model.objects.front(), Vec3d(0, 0, 0));
    std::string gcode;
    for (const CustomGCode::Item &item : pattern.generate_custom_gcodes(config, false, *model.objects.front(), Vec3d(0, 0, 0)).gcodes)
        gcode += item.extra;
    CHECK((gcode.find("SET_PRESSURE_ADVANCE ADVANCE=0.004;") != std::string::npos) == fibreseek);
    CHECK((gcode.find("M900 K0.004;") != std::string::npos) == !fibreseek);
}

TEST_CASE("PA pattern speeds stay within the max volumetric speed of the filament it prints with", "[Calib][Regression]")
{
    // The INDX case: PC-PBT at 17 mm³/s, with 250 and 300 mm/s set for the pattern's 0.45 mm lines of 0.2 mm layers.
    const double mm3_per_mm = Flow(0.45f, 0.2f, 0.4f).mm3_per_mm();
    const double cap        = std::floor(17. / mm3_per_mm);
    CHECK(cap_speed_at_max_volumetric_speed(250., mm3_per_mm, 17.) == cap);
    CHECK(cap_speed_at_max_volumetric_speed(300., mm3_per_mm, 17.) == cap);
    CHECK(cap * mm3_per_mm <= 17.);
    CHECK(cap_speed_at_max_volumetric_speed(150., mm3_per_mm, 17.) == 150.); // a slower speed stays
    CHECK(cap_speed_at_max_volumetric_speed(300., mm3_per_mm, 0.) == 300.);  // no limit set

    // The object's own filament sets the limit, not the first filament.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"line_width", "0.45"},
        {"layer_height", "0.2"},
        {"outer_wall_speed", "300"},
        {"filament_max_volumetric_speed", "40,17"},
    });
    Model        model;
    ModelObject *object = model.add_object("cube", "", make_cube(20, 20, 20));
    object->add_instance();

    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.02;
    params.step  = 0.002;

    for (const int extruder : {1, 2}) {
        CAPTURE(extruder);
        object->config.set_key_value("extruder", new ConfigOptionInt(extruder));
        CalibPressureAdvancePattern pattern(params, config, /* is_bbl_machine */ false, *object, Vec3d(0, 0, 0));
        const CustomGCode::Info     info = pattern.generate_custom_gcodes(config, /* is_bbl_machine */ false, *object, Vec3d(0, 0, 0));
        std::string gcode;
        for (const CustomGCode::Item &item : info.gcodes)
            gcode += item.extra;

        const double printed = extruder == 1 ? 300. : cap;
        CHECK(pattern.requested_speed_perimeter() == 300.);
        CHECK(pattern.speed_perimeter() == printed);
        CHECK(gcode.find("F" + std::to_string(int(printed * 60))) != std::string::npos);
        if (extruder == 2)
            CHECK(gcode.find("F18000") == std::string::npos);
    }
}

TEST_CASE("PA pattern extrudes and retracts with the filament it prints with", "[Calib][Regression]")
{
    // Two tools whose filaments have different flow ratios and retraction lengths, as on a tool changer.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"nozzle_diameter", "0.4,0.4"},
        {"retraction_length", "0.8,2"},
        {"filament_flow_ratio", "1,0.9"},
        {"use_relative_e_distances", "1"},
    });
    Model        model;
    ModelObject *object = model.add_object("cube", "", make_cube(20, 20, 20));
    object->add_instance();

    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.02;
    params.step  = 0.002;

    // The filament extruded by the moves that draw, and the longest retraction. Not the first: with one extruder shared
    // by the filaments, the writers share how far it is retracted, which an earlier test may have left nonzero.
    double extruded[2]   = {0., 0.};
    double retraction[2] = {0., 0.};
    for (const int extruder : {1, 2}) {
        CAPTURE(extruder);
        object->config.set_key_value("extruder", new ConfigOptionInt(extruder));
        CalibPressureAdvancePattern pattern(params, config, /* is_bbl_machine */ false, *object, Vec3d(0, 0, 0));
        const CustomGCode::Info     info = pattern.generate_custom_gcodes(config, /* is_bbl_machine */ false, *object, Vec3d(0, 0, 0));
        std::string                 gcode;
        for (const CustomGCode::Item &item : info.gcodes)
            gcode += item.extra;
        std::istringstream lines(gcode);
        std::string        line;
        while (std::getline(lines, line)) {
            std::istringstream words(line.substr(0, line.find(';')));
            std::string        word;
            if (!(words >> word) || word != "G1")
                continue;
            bool   moves = false;
            double e     = 0.;
            while (words >> word) {
                if (word[0] == 'X' || word[0] == 'Y')
                    moves = true;
                else if (word[0] == 'E')
                    e = std::stod(word.substr(1));
            }
            if (moves && e > 0.)
                extruded[extruder - 1] += e;
            else if (!moves && e < 0.)
                retraction[extruder - 1] = std::max(retraction[extruder - 1], -e);
        }
    }
    REQUIRE(extruded[0] > 0.);
    CHECK_THAT(extruded[1], Catch::Matchers::WithinRel(0.9 * extruded[0], 1e-3));
    CHECK_THAT(retraction[0], Catch::Matchers::WithinAbs(0.8, 1e-6));
    CHECK_THAT(retraction[1], Catch::Matchers::WithinAbs(2., 1e-6));
}

// The number tab's fill retracted after each of its short lines, 954 times in six patterns, and every retraction
// used the printer's settings where the filament had its own. The digits printed at the retraction's speed.
TEST_CASE("PA pattern retracts as a print with its filament does", "[Calib][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"retraction_length", "0.8"},
        {"retraction_speed", "30"},
        {"retraction_minimum_travel", "2"},
        {"filament_retraction_length", "0.5"},
        {"filament_retraction_speed", "20"},
        {"initial_layer_speed", "35"},
        {"outer_wall_speed", "100"},
        {"use_relative_e_distances", "1"},
    });
    // Without a shortest travel, every step retracts, as it's set.
    const bool always = GENERATE(false, true);
    if (always)
        config.set_deserialize_strict({{"filament_retraction_minimum_travel", "0"}});
    CAPTURE(always);
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.02;
    params.step  = 0.002;
    CalibPressureAdvancePattern pattern(params, config, /* is_bbl_machine */ false, *model.objects.front(), Vec3d(0, 0, 0));
    std::string gcode;
    for (const CustomGCode::Item &item : pattern.generate_custom_gcodes(config, false, *model.objects.front(), Vec3d(0, 0, 0)).gcodes)
        gcode += item.extra;

    size_t      retractions = 0, short_steps = 0, retracted_short_steps = 0, drawn_retracted = 0, drawn_at_retraction_speed = 0;
    bool        retracted = false;
    Vec2d       at(0., 0.);
    double      speed = 0.;
    std::string line;
    for (std::istringstream lines(gcode); std::getline(lines, line);) {
        std::istringstream words(line.substr(0, line.find(';')));
        std::string        word;
        if (!(words >> word) || word != "G1")
            continue;
        Vec2d  to    = at;
        double e     = 0.;
        bool   moves = false;
        while (words >> word) {
            const double value = std::stod(word.substr(1));
            switch (word[0]) {
            case 'X': to.x() = value; moves = true; break;
            case 'Y': to.y() = value; moves = true; break;
            case 'E': e = value; break;
            case 'F': speed = value; break;
            }
        }
        if (!moves && e != 0.) {
            // The first one also takes back what an earlier test left in the extruder that the filaments share.
            if (e < 0. && ++retractions > 1)
                CHECK_THAT(-e, Catch::Matchers::WithinAbs(0.5, 1e-6));
            CHECK_THAT(speed, Catch::Matchers::WithinAbs(20. * 60., 1e-6));
            retracted = e < 0.;
        } else if (moves) {
            if (const double length = (to - at).norm(); e == 0. && length < 2. - 1e-3) {
                ++short_steps;
                retracted_short_steps += retracted;
            }
            if (e > 0.) {
                drawn_retracted += retracted;
                drawn_at_retraction_speed += std::abs(speed - 20. * 60.) < 1.;
            }
            at = to;
        }
    }
    CHECK(drawn_retracted == 0);
    CHECK(drawn_at_retraction_speed == 0);
    CHECK(retractions > 50); // the pattern's longer moves keep theirs
    CHECK(short_steps > 50);
    if (always)
        CHECK(retracted_short_steps == short_steps);
    else
        CHECK(retracted_short_steps < short_steps / 5); // some between a digit's strokes
}

TEST_CASE("A calibration prints with a filament slot holding the filament open for editing", "[Calib][Regression]")
{
    // The INDX report's slots: the filament under test in slots 1 and 2, PLA in slots 3 to 8.
    const std::vector<std::string> slots{"PCTG r3", "PCTG r3", "PLA", "PLA", "PLA", "PLA", "PLA", "PLA"};
    SECTION("the slot it was opened from, while that slot holds it") {
        CHECK(calibration_filament_slot(slots, "PCTG r3", 1) == std::optional<size_t>(1));
        CHECK(calibration_filament_slot(slots, "PLA", 6) == std::optional<size_t>(6));
    }
    SECTION("else the first slot holding it") {
        CHECK(calibration_filament_slot(slots, "PLA", 0) == std::optional<size_t>(2)); // slot 1 holds another filament now
        CHECK(calibration_filament_slot(slots, "PLA", -1) == std::optional<size_t>(2));
        CHECK(calibration_filament_slot(slots, "PCTG r3", 8) == std::optional<size_t>(0)); // past the last slot
    }
    SECTION("none when no slot holds it") {
        CHECK_FALSE(calibration_filament_slot(slots, "PETG", 2).has_value());
    }
    SECTION("one filament prints with its only slot") {
        CHECK(calibration_filament_slot({"PLA"}, "PLA", -1) == std::optional<size_t>(0));
    }
}

namespace {

// The numbers a PA pattern draws, one box round the extrusions of each, from the first glyph to the next layer's pattern.
// Numbers go left to right, and each starts clear of the one before.
std::vector<BoundingBoxf> pa_pattern_numbers(const std::string &gcode)
{
    std::vector<BoundingBoxf> numbers;
    std::istringstream        lines(gcode);
    std::string               line;
    Vec2d                     pos       = Vec2d::Zero();
    bool                      in_glyphs = false;
    while (std::getline(lines, line)) {
        if (line.find("Glyph:") != std::string::npos)
            in_glyphs = true;
        else if (line.find("Move to starting point") != std::string::npos)
            in_glyphs = false;
        std::istringstream words(line.substr(0, line.find(';')));
        std::string        word;
        if (!(words >> word) || word != "G1")
            continue;
        Vec2d  next = pos;
        double e    = 0.;
        while (words >> word) {
            if (word[0] == 'X')
                next.x() = std::stod(word.substr(1));
            else if (word[0] == 'Y')
                next.y() = std::stod(word.substr(1));
            else if (word[0] == 'E')
                e = std::stod(word.substr(1));
        }
        if (in_glyphs && e > 0. && next != pos) {
            if (numbers.empty() || std::min(pos.x(), next.x()) > numbers.back().max.x() + EPSILON)
                numbers.emplace_back();
            numbers.back().merge(pos);
            numbers.back().merge(next);
        }
        pos = next;
    }
    return numbers;
}

// A PA pattern's settings: first-layer lines of 140 % and first layers as high as the others, as the pattern sets up.
DynamicPrintConfig pa_pattern_config(double nozzle, double line_width_percent, double layer_height, int walls)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({nozzle}));
    config.set_key_value("line_width", new ConfigOptionFloatOrPercent(line_width_percent, true));
    config.set_key_value("initial_layer_line_width", new ConfigOptionFloatOrPercent(140., true));
    config.set_key_value("layer_height", new ConfigOptionFloat(layer_height));
    config.set_key_value("initial_layer_print_height", new ConfigOptionFloat(layer_height));
    config.set_key_value("wall_loops", new ConfigOptionInt(walls));
    config.set_key_value("use_relative_e_distances", new ConfigOptionBool(true));
    config.set_key_value("gcode_comments", new ConfigOptionBool(true)); // the glyphs' comments mark where they start
    return config;
}

Calib_Params pa_pattern_params()
{
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.06;
    params.step  = 0.005; // 13 patterns
    return params;
}

Model flow_coupons(const std::string &file)
{
    return Model::read_from_file(std::string(PROFILES_DIR) + "/../calib/filament_flow/" + file, nullptr, nullptr, LoadStrategy::LoadModel);
}

ModelObject *find_object(Model &model, const std::string &name)
{
    const auto it = std::find_if(model.objects.begin(), model.objects.end(), [&name](const ModelObject *o) { return o->name == name; });
    return it == model.objects.end() ? nullptr : *it;
}

} // namespace

TEST_CASE("PA pattern sizes below a 0.6 mm nozzle stay as they were", "[Calib][Regression]")
{
    // The pattern's size on main (129b0df9f3), before its numbers could grow, at the K2 report's speed and acceleration.
    struct Case { double nozzle, line_width, layer_height; int walls; double size_x, size_y; };
    const Case cases[] = {{0.4, 112.5, 0.2, 3, 69.72673757, 55.98640687}, {0.4, 105., 0.2, 5, 84.19701892, 55.98640687},
                          {0.4, 125., 0.2, 1, 53.29028307, 55.98640687}, {0.5, 112.5, 0.25, 3, 75.60512111, 56.12640687}};
    for (const Case &test : cases) {
        CAPTURE(test.nozzle, test.line_width, test.walls);
        DynamicPrintConfig config = pa_pattern_config(test.nozzle, test.line_width, test.layer_height, test.walls);
        config.set_deserialize_strict({{"outer_wall_speed", "82"}, {"outer_wall_acceleration", "3600"}});
        Model model;
        model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
        const Calib_Params params = pa_pattern_params();
        PaPatternProbe     pattern(params, config, /* is_bbl_machine */ false, *model.objects.front(), Vec3d::Zero());
        CHECK(pattern.glyph_scale() == 1.);
        CHECK(pattern.number_spacing() == 3.);
        CHECK_THAT(pattern.print_size_x(), Catch::Matchers::WithinAbs(test.size_x, 1e-6));
        CHECK_THAT(pattern.print_size_y(), Catch::Matchers::WithinAbs(test.size_y, 1e-6));
    }
}

TEST_CASE("PA pattern numbers grow with the lines from a 0.6 mm nozzle and stay on their tab", "[Calib][Regression]")
{
    // Lines of 112.5 % and layers of half the nozzle, as the pattern sets up. A 0.8 mm nozzle's numbers would grow to 2,
    // but every other pattern leaves room for 1.9; with one wall there is no room to grow at all.
    struct Case { double nozzle; int walls; double scale; };
    const Case cases[] = {{0.4, 3, 1.}, {0.5, 3, 1.}, {0.6, 3, 1.5}, {0.8, 3, 1.9011}, {0.6, 1, 1.}};
    for (const Case &test : cases) {
        CAPTURE(test.nozzle, test.walls);
        const DynamicPrintConfig config = pa_pattern_config(test.nozzle, 112.5, test.nozzle / 2, test.walls);
        Model                    model;
        model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
        const Calib_Params params = pa_pattern_params();

        PaPatternProbe          pattern(params, config, /* is_bbl_machine */ false, *model.objects.front(), Vec3d::Zero());
        const CustomGCode::Info info = pattern.generate_custom_gcodes(config, /* is_bbl_machine */ false, *model.objects.front(),
                                                                      Vec3d::Zero());
        CHECK_THAT(pattern.glyph_scale(), Catch::Matchers::WithinAbs(test.scale, 0.001));
        if (test.scale == 1.)
            CHECK(pattern.number_spacing() == 3.); // exactly as drawn before
        else
            CHECK_THAT(pattern.number_spacing(), Catch::Matchers::WithinAbs(3. * test.scale, 0.003));

        std::string gcode;
        for (const CustomGCode::Item &item : info.gcodes)
            gcode += item.extra;
        const std::vector<BoundingBoxf> numbers = pa_pattern_numbers(gcode);
        REQUIRE(numbers.size() == 9); // the PA of every other one of the 13 patterns, the flow and the acceleration
        const double width     = pattern.line_width();
        const double tab_start = pattern.get_start_offset().x();
        const double tab_end   = tab_start + pattern.print_size_x();
        for (size_t i = 0; i < numbers.size(); ++i) {
            CAPTURE(i);
            // The digits fill a box twice their segment long, across the pattern.
            CHECK_THAT(numbers[i].size().x(), Catch::Matchers::WithinAbs(4. * pattern.glyph_scale(), 0.01));
            // The last number, the acceleration, ran off the end of its tab from a 0.6 mm nozzle (OrcaSlicer #14456).
            CHECK(numbers[i].max.x() + width / 2 <= tab_end + EPSILON);
            // With one wall the first number has always started about half a line before the tab, the same at 0.4 mm.
            if (test.walls > 1)
                CHECK(numbers[i].min.x() - width / 2 >= tab_start - EPSILON);
            // Neighbouring numbers stay a digit's gap apart, as the digits of a number do (G-code keeps 3 decimals).
            if (i > 0 && test.scale > 1.)
                CHECK(numbers[i].min.x() - numbers[i - 1].max.x() - width >= pattern.glyph_scale() - 0.002);
        }
    }
}

TEST_CASE("Flow coupon labels are engraved again in segment digits from a 0.6 mm nozzle", "[Calib][Regression]")
{
    CHECK(flow_coupon_label("flowrate_m0.025") == "-.025");
    CHECK(flow_coupon_label("flowrate_0.01") == ".01");
    CHECK(flow_coupon_label("flowrate_0") == "0");
    CHECK(flow_coupon_label("flowrate_10") == "10");
    CHECK(flow_coupon_label("flowrate_m5") == "-5");
    CHECK(flow_coupon_label("flowrate_").empty());
    CHECK(flow_coupon_label("cube").empty());

    // Below a 0.6 mm nozzle the engraved labels stay; from there, strokes of 1.5 nozzle diameters in the coupon's own
    // millimetres, which a nozzle over 0.72 mm scales up.
    CHECK(flow_coupon_label_stroke(0.4, 1.) == 0.);
    CHECK(flow_coupon_label_stroke(0.5, 1.) == 0.);
    CHECK_THAT(flow_coupon_label_stroke(0.6, 1.), Catch::Matchers::WithinAbs(0.9, 1e-9));
    CHECK_THAT(flow_coupon_label_stroke(0.8, 0.8 / 0.6), Catch::Matchers::WithinAbs(0.9, 1e-9));

    SECTION("segment digits keep strokes and gaps a stroke wide")
    {
        const double     stroke = 0.9;
        const ExPolygons label  = segment_digits("-.025", stroke);
        REQUIRE(label.size() == 5);
        const BoundingBox box = get_extents(label);
        CHECK_THAT(unscale<double>(box.size().x()), Catch::Matchers::WithinAbs(18. * stroke, 1e-6));
        CHECK_THAT(unscale<double>(box.size().y()), Catch::Matchers::WithinAbs(7. * stroke, 1e-6));
        CHECK(box.center() == Point(0, 0));
        const float almost_half = float(scale_(0.49 * stroke));
        CHECK(shrink_ex(label, almost_half).size() == 5);  // no stroke thinner than a stroke
        const ExPolygons grown = union_ex(expand(label, almost_half));
        CHECK(grown.size() == 5);                          // no gap narrower
        CHECK(std::count_if(grown.begin(), grown.end(), [](const ExPolygon &e) { return e.holes.size() == 1; }) == 1); // the 0's
        CHECK(segment_digits("1e-3", stroke).empty());
    }

    SECTION("each coupon's label is engraved again as deep, and the rest of the coupon stays")
    {
        for (const char *file : {"Orca-LinearFlow.3mf", "Orca-LinearFlow_fine.3mf", "flowrate-test-pass1.3mf", "flowrate-test-pass2.3mf"}) {
            Model model = flow_coupons(file);
            REQUIRE(!model.objects.empty());
            for (ModelObject *coupon : model.objects) {
                CAPTURE(file, coupon->name);
                const indexed_triangle_set before    = coupon->volumes.front()->mesh().its;
                const ObjectID             loaded_id = coupon->volumes.front()->id();
                // Every label fits its tab at the strokes of a 0.6 mm nozzle, the longest ("-.025") too.
                CHECK(engrave_flow_coupon_label(*coupon, 0.9, 0.72) == 0.9);
                const indexed_triangle_set &after = coupon->volumes.front()->mesh().its;
                CHECK(coupon->volumes.front()->id() != loaded_id); // the 3D scene draws the new mesh
                CHECK(its_num_open_edges(after) == 0);
                const BoundingBoxf3 box = bounding_box(before);
                CHECK(bounding_box(after).min == box.min);
                CHECK(bounding_box(after).max == box.max);

                // Under the engraving and above the tab the coupon slices as before; through the engraving, the tab
                // shows the new label.
                const float                   z0 = float(box.min.z());
                const std::vector<float>      zs{z0 + 0.1f, z0 + 0.3f, z0 + 1.f};
                const std::vector<ExPolygons> old_slices = slice_mesh_ex(before, zs), new_slices = slice_mesh_ex(after, zs);
                CHECK_THAT(area(new_slices[0]), Catch::Matchers::WithinRel(area(old_slices[0]), 1e-6));
                CHECK_THAT(area(new_slices[2]), Catch::Matchers::WithinRel(area(old_slices[2]), 1e-6));
                const double new_label = area(new_slices[0]) - area(new_slices[1]);
                const double old_label = area(old_slices[0]) - area(old_slices[1]);
                CHECK_THAT(new_label, Catch::Matchers::WithinRel(area(segment_digits(flow_coupon_label(coupon->name), 0.9)), 0.01));
                // One level deep, as before: 0.2 mm in the coupon's own millimetres.
                CHECK_THAT(its_volume(before) - its_volume(after),
                           Catch::Matchers::WithinRel((new_label - old_label) * SCALING_FACTOR * SCALING_FACTOR * 0.2, 0.01));
            }
        }
    }

    SECTION("a label too long for its tab gets narrower strokes, but none narrower than the lines")
    {
        Model        model  = flow_coupons("Orca-LinearFlow_fine.3mf");
        ModelObject *coupon = find_object(model, "flowrate_m0.025"); // the longest label: 18 strokes and a stroke each side
        REQUIRE(coupon != nullptr);
        const ObjectID loaded_id = coupon->volumes.front()->id();
        CHECK(engrave_flow_coupon_label(*coupon, 1.5, 1.4) == 0.); // fits in neither
        CHECK(coupon->volumes.front()->id() == loaded_id);
        const double stroke = engrave_flow_coupon_label(*coupon, 1.2, 0.9);
        CHECK(stroke >= 0.9);
        CHECK(stroke < 1.2);
        CHECK(coupon->volumes.front()->id() != loaded_id);
    }

    SECTION("a painted coupon stays as it is: its painting belongs to the faces it has")
    {
        Model        model  = flow_coupons("Orca-LinearFlow.3mf");
        ModelObject *coupon = model.objects.front();
        coupon->volumes.front()->seam_facets.set_triangle_from_string(0, "4");
        REQUIRE(coupon->volumes.front()->is_any_painted());
        const ObjectID loaded_id = coupon->volumes.front()->id();
        CHECK(engrave_flow_coupon_label(*coupon, 0.9, 0.72) == 0.);
        CHECK(coupon->volumes.front()->id() == loaded_id);
    }

    SECTION("a model of any other shape stays as it is")
    {
        Model          model;
        ModelObject   *cube      = model.add_object("flowrate_0", "", make_cube(20, 20, 20));
        const ObjectID loaded_id = cube->volumes.front()->id();
        CHECK(engrave_flow_coupon_label(*cube, 0.9, 0.72) == 0.);
        CHECK(cube->volumes.front()->id() == loaded_id);
    }
}

TEST_CASE("A calibration's settings survive being saved as text", "[Calib][Regression]")
{
    Calib_Params params;
    params.mode                = CalibMode::Calib_Input_shaping_freq;
    params.extruder_id         = 1;
    params.start               = 270.;
    params.end                 = 245.;
    params.step                = 5.;
    params.print_numbers       = true;
    params.freqStartX          = 15.5;
    params.freqEndX            = 110.25;
    params.freqStartY          = 12.;
    params.freqEndY            = 90.;
    params.test_model          = 1;
    params.shaper_type         = "mzv";
    params.accelerations       = {1000., 2500.5};
    params.speeds              = {50., 125.};
    params.vfa_layer_height    = 0.12;
    params.nozzle_based_resize = false;

    Calib_Params read;
    REQUIRE(calib_params_from_json(calib_params_to_json(params), read));
    CHECK(read.mode == params.mode);
    CHECK(read.extruder_id == params.extruder_id);
    CHECK(read.start == params.start);
    CHECK(read.end == params.end);
    CHECK(read.step == params.step);
    CHECK(read.print_numbers == params.print_numbers);
    CHECK(read.freqStartX == params.freqStartX);
    CHECK(read.freqEndX == params.freqEndX);
    CHECK(read.freqStartY == params.freqStartY);
    CHECK(read.freqEndY == params.freqEndY);
    CHECK(read.test_model == params.test_model);
    CHECK(read.shaper_type == params.shaper_type);
    CHECK(read.accelerations == params.accelerations);
    CHECK(read.speeds == params.speeds);
    CHECK(read.vfa_layer_height == params.vfa_layer_height);
    CHECK(read.nozzle_based_resize == params.nozzle_based_resize);

    SECTION("an ordinary plate saves nothing") {
        CHECK(calib_params_to_json(Calib_Params()).empty());
    }
    SECTION("text it can't use leaves the settings as they were") {
        const std::string unreadable = GENERATE(as<std::string>{}, "", "not json", "[]", R"({"start": 200})",
                                                R"({"mode": "a_calibration_from_a_newer_build"})", R"({"mode": 6})",
                                                R"({"mode": "temp_tower", "start": "hot"})");
        Calib_Params kept;
        kept.mode  = CalibMode::Calib_PA_Tower;
        kept.start = 0.02;
        CHECK_FALSE(calib_params_from_json(unreadable, kept));
        CHECK(kept.mode == CalibMode::Calib_PA_Tower);
        CHECK(kept.start == 0.02);
    }
}

TEST_CASE("A PA pattern keeps the range it was made with", "[Calib]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", "klipper"}});
    Model        model;
    ModelObject *object = model.add_object("cube", "", make_cube(20, 20, 20));
    object->add_instance();
    auto params   = std::make_unique<Calib_Params>();
    params->mode  = CalibMode::Calib_PA_Pattern;
    params->start = 0.01;
    params->end   = 0.03;
    params->step  = 0.005;
    CalibPressureAdvancePattern pattern(*params, config, /* is_bbl_machine */ false, *object, Vec3d(0, 0, 0));
    const double                width = pattern.print_size_x();

    // The dialog is opened again with another range, then closed.
    params->start = 1.;
    params->step  = 0.1;
    params->end   = 5.;
    CHECK(pattern.print_size_x() == width);
    params.reset();

    std::string gcode;
    for (const CustomGCode::Item &item : pattern.generate_custom_gcodes(config, /* is_bbl_machine */ false, *object, Vec3d(0, 0, 0)).gcodes)
        gcode += item.extra;
    for (const char *value : {"ADVANCE=0.01;", "ADVANCE=0.015;", "ADVANCE=0.02;", "ADVANCE=0.025;", "ADVANCE=0.03;"}) {
        INFO(value);
        CHECK(gcode.find(value) != std::string::npos);
    }
    CHECK(gcode.find("ADVANCE=1") == std::string::npos);
}
