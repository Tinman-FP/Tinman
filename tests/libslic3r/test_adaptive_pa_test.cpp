#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/AdaptivePaTest.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/AdaptivePAProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/calib.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

DynamicPrintConfig process(std::initializer_list<ConfigBase::SetDeserializeItem> items = {})
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"nozzle_diameter", "0.4"},
        {"layer_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"sparse_infill_line_width", "0.45"},
        {"internal_solid_infill_line_width", "0.42"},
        {"outer_wall_speed", "120"},
        {"inner_wall_speed", "200"},
        {"sparse_infill_speed", "250"},
        {"internal_solid_infill_speed", "200"},
        {"default_acceleration", "8000"},
        {"outer_wall_acceleration", "3000"},
        {"inner_wall_acceleration", "5000"},
        {"sparse_infill_acceleration", "100%"},
        {"internal_solid_infill_acceleration", "0"},
        {"machine_max_acceleration_extruding", "20000"},
        {"machine_max_speed_x", "500"},
        {"machine_max_speed_y", "500"},
        {"filament_max_volumetric_speed", "18"},
        {"filament_flow_ratio", "0.95"},
        {"enable_pressure_advance", "1"},
        {"pressure_advance", "0.03"},
    });
    config.set_deserialize_strict(items);
    return config;
}

// The readings of patterns at flows 5, 10 and 15 for each acceleration.
std::vector<AdaptivePaPoint> readings(const std::vector<std::pair<double, std::vector<std::optional<double>>>> &rows)
{
    std::vector<AdaptivePaPoint> points;
    for (const auto &[acceleration, values] : rows)
        for (size_t i = 0; i < values.size(); ++i)
            points.push_back({double(50 * (i + 1)), acceleration, double(5 * (i + 1)), values[i]});
    return points;
}

} // namespace

TEST_CASE("The adaptive PA test covers the flows and accelerations of the process", "[Calib][AdaptivePaTest]")
{
    const AdaptivePaPlan plan = plan_adaptive_pa_test(process());
    REQUIRE(plan.speeds.size() == 3);
    CHECK(plan.speeds[0] < plan.speeds[1]);
    CHECK(plan.speeds[1] < plan.speeds[2]);
    REQUIRE(plan.accelerations.size() == 2);
    CHECK(plan.accelerations[0] == 3000.);
    CHECK(plan.accelerations[1] == 8000.);
    REQUIRE(plan.points.size() == 6);
    // Infill is limited to the filament's 18 mm3/s, so the fastest pattern reaches it without going over.
    CHECK(plan.points[2].flow <= 18.);
    CHECK(plan.points[2].flow > 16.);
    // The slowest one is at half that flow or below: what a slowed wall prints at.
    CHECK(plan.points[0].flow <= 9.1);
    // Around the filament's own 0.03, in steps that can be read.
    CHECK(plan.start < 0.03);
    CHECK(plan.end > 0.045);
    CHECK_THAT(plan.step, WithinAbs(0.005, 1e-9));
}

TEST_CASE("The adaptive PA test's flows are the ones the PA pattern prints beside itself", "[Calib][AdaptivePaTest]")
{
    const double       mvs    = GENERATE(0., 18., 6.);
    DynamicPrintConfig config = process({{"filament_max_volumetric_speed", std::to_string(mvs)}});
    CAPTURE(mvs);
    const std::vector<AdaptivePaPoint> points = adaptive_pa_points(config, {60., 150., 300.}, {4000.});

    // The Calibration menu sets these before it draws a pattern.
    for (const auto &[key, percent] : SuggestedConfigCalibPAPattern().nozzle_ratio_pairs)
        config.set_key_value(key, new ConfigOptionFloatOrPercent(0.4 * percent / 100., false));
    Model        model;
    ModelObject *object = model.add_object("cube", "", make_cube(20, 20, 20));
    object->add_instance();
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.02;
    params.step  = 0.002;
    REQUIRE(points.size() == 3);
    for (size_t i = 0; i < points.size(); ++i) {
        config.set_deserialize_strict({{"outer_wall_speed", std::vector<std::string>{"60", "150", "300"}[i]}});
        const CalibPressureAdvancePattern pattern(params, config, /* is_bbl_machine */ false, *object, Vec3d(0, 0, 0));
        CHECK_THAT(points[i].speed, WithinAbs(pattern.speed_perimeter(), 1e-6));
        CHECK_THAT(points[i].flow, WithinRel(pattern.flow_val(), 1e-5));
    }
}

TEST_CASE("The adaptive PA test keeps to one acceleration, and to usable speeds, where the process gives no more", "[Calib][AdaptivePaTest]")
{
    const AdaptivePaPlan one = plan_adaptive_pa_test(process({{"outer_wall_acceleration", "0"}, {"inner_wall_acceleration", "0"}}));
    CHECK(one.accelerations == std::vector<double>{8000.});
    CHECK(one.points.size() == 3);

    // The machine's own limit counts.
    const AdaptivePaPlan limited = plan_adaptive_pa_test(process({{"machine_max_acceleration_extruding", "5000"}}));
    CHECK(limited.accelerations == std::vector<double>{3000., 5000.});

    // TPU: a flow limit that keeps every feature slow still gets three different flows.
    const AdaptivePaPlan slow = plan_adaptive_pa_test(process({{"filament_max_volumetric_speed", "2.5"}}));
    REQUIRE(slow.points.size() == 6);
    CHECK(slow.points[0].flow < slow.points[1].flow);
    CHECK(slow.points[1].flow < slow.points[2].flow);
    CHECK(slow.points[2].flow <= 2.5);

    // No PA of its own: the PA pattern's usual range.
    const AdaptivePaPlan fresh = plan_adaptive_pa_test(process({{"enable_pressure_advance", "0"}}));
    CHECK(fresh.start == 0.);
    CHECK(fresh.end == 0.08);
    CHECK(fresh.step == 0.005);

    // A Bowden extruder's PA gets a range of its own size.
    const AdaptivePaPlan bowden = plan_adaptive_pa_test(process({{"pressure_advance", "0.5"}}));
    CHECK(bowden.start <= 0.2);
    CHECK(bowden.end >= 0.9);
    CHECK(calibration_step_count(bowden.start, bowden.end, bowden.step) <= 17);
}

TEST_CASE("Good adaptive PA readings become the filament's measurements", "[Calib][AdaptivePaTest]")
{
    const AdaptivePaReview review = review_adaptive_pa(readings({{8000., {0.03, 0.024, 0.02}}, {3000., {0.036, 0.03, 0.026}}}), 0.012, 0.055, 0.004);
    CHECK(review.issues.empty());
    CHECK(review.model == "0.036,5,3000\n0.03,10,3000\n0.026,15,3000\n0.03,5,8000\n0.024,10,8000\n0.02,15,8000");
    CHECK(AdaptivePAProcessor::validate_adaptive_pa_model(review.model).empty());
    CHECK(AdaptivePAProcessor::adaptive_pa_model_has_measurements(review.model));
}

TEST_CASE("Adaptive PA readings that cannot be used are refused, and doubtful ones are pointed out", "[Calib][AdaptivePaTest]")
{
    const auto review = [](const std::vector<AdaptivePaPoint> &points, double start = 0.) { return review_adaptive_pa(points, start, 0.08, 0.005); };

    const AdaptivePaReview none = review(readings({{3000., {std::nullopt, std::nullopt}}}));
    CHECK(none.has(AdaptivePaIssue::NoReadings));
    CHECK(none.has_error());
    CHECK(none.model.empty());

    // The interpolator needs two flows for each acceleration.
    const AdaptivePaReview single = review(readings({{3000., {0.04, 0.03}}, {8000., {0.03, std::nullopt}}}));
    CHECK(single.has(AdaptivePaIssue::SingleFlow));
    CHECK(single.model.empty());

    const AdaptivePaReview range = review(readings({{3000., {0.04, 2.5, 0.03}}}));
    CHECK(range.has(AdaptivePaIssue::OutOfRange));
    CHECK(range.model.empty());

    const AdaptivePaReview gap = review(readings({{3000., {0.04, std::nullopt, 0.02}}}));
    CHECK(gap.issues == std::vector<AdaptivePaIssue>{AdaptivePaIssue::MissingReadings});
    CHECK_FALSE(gap.model.empty());

    CHECK(review(readings({{3000., {0.08, 0.05, 0.03}}})).has(AdaptivePaIssue::AtRangeEdge));
    CHECK(review(readings({{3000., {0.05, 0.03, 0.02}}}), 0.02).has(AdaptivePaIssue::AtRangeEdge));
    // A range from 0 has nothing below it.
    CHECK_FALSE(review(readings({{3000., {0.05, 0.03, 0.}}})).has(AdaptivePaIssue::AtRangeEdge));

    CHECK(review(readings({{3000., {0.02, 0.03, 0.045}}})).has(AdaptivePaIssue::RisesWithFlow));
    // One step up is within what can be read.
    CHECK_FALSE(review(readings({{3000., {0.04, 0.045, 0.02}}})).has(AdaptivePaIssue::RisesWithFlow));

    const AdaptivePaReview flat = review(readings({{3000., {0.04, 0.035, 0.035}}, {8000., {0.035, 0.035, 0.04}}}));
    CHECK(flat.issues == std::vector<AdaptivePaIssue>{AdaptivePaIssue::FixedIsEnough});
    CHECK_FALSE(flat.has_error());
}

TEST_CASE("The adaptive PA test's patterns and readings survive being stored", "[Calib][AdaptivePaTest]")
{
    AdaptivePaPlan plan = plan_adaptive_pa_test(process());
    plan.points[1].pa   = 0.025;
    const std::optional<AdaptivePaPlan> read = adaptive_pa_points_from_json(adaptive_pa_points_to_json(plan));
    REQUIRE(read.has_value());
    CHECK(read->start == plan.start);
    CHECK(read->end == plan.end);
    CHECK(read->step == plan.step);
    CHECK(read->speeds == plan.speeds);
    CHECK(read->accelerations == plan.accelerations);
    REQUIRE(read->points.size() == plan.points.size());
    for (size_t i = 0; i < plan.points.size(); ++i) {
        CHECK(read->points[i].flow == plan.points[i].flow);
        CHECK(read->points[i].pa == plan.points[i].pa);
    }
    for (const char *bad : {"", "{}", "[]", "{\"points\":[]}", "{\"points\":[{\"speed\":1}],\"start\":0,\"end\":1,\"step\":1}", "not json"})
        CHECK_FALSE(adaptive_pa_points_from_json(bad).has_value());
}

TEST_CASE("The adaptive PA check tower alternates fixed and adaptive bands and slows its upper half", "[Calib][AdaptivePaTest]")
{
    const double h = adaptive_pa_check_band_height;
    for (int band = 0; band < adaptive_pa_check_bands; ++band)
        for (const double z : {band * h + 0.05, band * h + 0.5 * h, (band + 1) * h - 0.05}) {
            CAPTURE(z);
            CHECK(adaptive_pa_check_band_is_fixed(z, h) == (band % 2 == 0));
            CHECK(adaptive_pa_check_band_is_slow(z, h) == (band >= adaptive_pa_check_bands / 2));
        }

    Calib_Params params;
    params.mode = CalibMode::Calib_Adaptive_PA_Check;
    params.step = h;
    Calib_Params read;
    REQUIRE(calib_params_from_json(calib_params_to_json(params), read));
    CHECK(read.mode == CalibMode::Calib_Adaptive_PA_Check);
    CHECK(read.step == h);
}
