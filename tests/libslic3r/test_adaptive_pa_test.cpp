#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "libslic3r/AdaptivePaTest.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/GCode/AdaptivePAProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleMeshSlicer.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"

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

ExPolygons slice_at(const TriangleMesh &mesh, double z) { return slice_mesh_ex(mesh.its, std::vector<float>{float(z)}).front(); }

} // namespace

TEST_CASE("The adaptive PA test covers the flows and accelerations of the process", "[Calib][AdaptivePaTest]")
{
    const AdaptivePaPlan plan = plan_adaptive_pa_test(process(), AdaptivePaShape::Patterns);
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
    const std::vector<AdaptivePaPoint> points = adaptive_pa_points(config, AdaptivePaShape::Patterns, {60., 150., 300.}, {4000.});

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
    const AdaptivePaPlan one = plan_adaptive_pa_test(process({{"outer_wall_acceleration", "0"}, {"inner_wall_acceleration", "0"}}), AdaptivePaShape::Patterns);
    CHECK(one.accelerations == std::vector<double>{8000.});
    CHECK(one.points.size() == 3);

    // The machine's own limit counts.
    const AdaptivePaPlan limited = plan_adaptive_pa_test(process({{"machine_max_acceleration_extruding", "5000"}}), AdaptivePaShape::Patterns);
    CHECK(limited.accelerations == std::vector<double>{3000., 5000.});

    // Klipper's one acceleration is held to the X and Y limits too, so a higher one would never be printed.
    const DynamicPrintConfig klipper = process({{"gcode_flavor", "klipper"}, {"machine_max_acceleration_extruding", "20000"},
                                                {"machine_max_acceleration_x", "5250"}, {"machine_max_acceleration_y", "6000"}});
    CHECK(adaptive_pa_max_acceleration(klipper) == 5250.);
    CHECK(plan_adaptive_pa_test(klipper, AdaptivePaShape::Towers).accelerations == std::vector<double>{3000., 5250.});
    CHECK(adaptive_pa_max_acceleration(process({{"machine_max_acceleration_extruding", "5000"}, {"machine_max_acceleration_x", "500"}})) == 5000.);
    CHECK(adaptive_pa_max_acceleration(process({{"machine_max_acceleration_extruding", "0"}})) == 0.);
    CHECK(adaptive_pa_max_acceleration(process({{"gcode_flavor", "smoothie"}, {"machine_max_acceleration_extruding", "5000"}})) == 0.);

    // TPU: a flow limit that keeps every feature slow still gets three different flows.
    const AdaptivePaPlan slow = plan_adaptive_pa_test(process({{"filament_max_volumetric_speed", "2.5"}}), AdaptivePaShape::Patterns);
    REQUIRE(slow.points.size() == 6);
    CHECK(slow.points[0].flow < slow.points[1].flow);
    CHECK(slow.points[1].flow < slow.points[2].flow);
    CHECK(slow.points[2].flow <= 2.5);

    // No PA of its own: the PA pattern's usual range.
    const AdaptivePaPlan fresh = plan_adaptive_pa_test(process({{"enable_pressure_advance", "0"}}), AdaptivePaShape::Patterns);
    CHECK(fresh.start == 0.);
    CHECK(fresh.end == 0.08);
    CHECK(fresh.step == 0.005);

    // A Bowden extruder's PA gets a range of its own size.
    const AdaptivePaPlan bowden = plan_adaptive_pa_test(process({{"pressure_advance", "0.5"}}), AdaptivePaShape::Patterns);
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
    AdaptivePaPlan plan = plan_adaptive_pa_test(process(), AdaptivePaShape::Patterns);
    plan.points[1].pa   = 0.025;
    const std::optional<AdaptivePaPlan> read = adaptive_pa_points_from_json(adaptive_pa_points_to_json(plan));
    REQUIRE(read.has_value());
    CHECK(read->shape == plan.shape);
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

TEST_CASE("Adaptive PA readings stored before there were towers are those of patterns", "[Calib][AdaptivePaTest]")
{
    const std::optional<AdaptivePaPlan> read = adaptive_pa_points_from_json(
        R"({"start":0,"end":0.02,"step":0.002,"points":[{"speed":60,"acceleration":800,"flow":4.9,"pa":0.012}]})");
    REQUIRE(read.has_value());
    CHECK(read->shape == AdaptivePaShape::Patterns);

    const AdaptivePaPlan towers = plan_adaptive_pa_test(process(), AdaptivePaShape::Towers);
    const std::optional<AdaptivePaPlan> stored = adaptive_pa_points_from_json(adaptive_pa_points_to_json(towers));
    REQUIRE(stored.has_value());
    CHECK(stored->shape == AdaptivePaShape::Towers);
}

TEST_CASE("The adaptive PA test's towers cover the same flows with the outer wall's line", "[Calib][AdaptivePaTest]")
{
    const DynamicPrintConfig config = process();
    const AdaptivePaPlan     towers = plan_adaptive_pa_test(config, AdaptivePaShape::Towers), patterns = plan_adaptive_pa_test(config, AdaptivePaShape::Patterns);
    CHECK(towers.accelerations == patterns.accelerations);
    CHECK(towers.start == patterns.start);
    CHECK(towers.end == patterns.end);
    CHECK(towers.step == patterns.step);
    REQUIRE(towers.points.size() == patterns.points.size());
    const double area = Flow(0.42f, 0.2f, 0.4f).mm3_per_mm();
    for (size_t i = 0; i < towers.points.size(); ++i) {
        CHECK_THAT(towers.points[i].flow, WithinRel(towers.points[i].speed * area * 0.95, 1e-6));
        // Whole mm/s, so the flows of the two differ by less than one of them.
        CHECK_THAT(towers.points[i].flow, WithinAbs(patterns.points[i].flow, 0.1));
    }
    // A wall without a width of its own takes the process's line width.
    const DynamicPrintConfig wide = process({{"outer_wall_line_width", "0"}, {"line_width", "0.5"}});
    const std::vector<AdaptivePaPoint> points = adaptive_pa_points(wide, AdaptivePaShape::Towers, {50.}, {3000.});
    CHECK_THAT(points.front().flow, WithinRel(50. * Flow(0.5f, 0.2f, 0.4f).mm3_per_mm() * 0.95, 1e-6));
}

TEST_CASE("A height on an adaptive PA tower stands for the PA it prints there", "[Calib][AdaptivePaTest]")
{
    AdaptivePaPlan plan;
    std::tie(plan.start, plan.end, plan.step) = GENERATE(std::tuple{0., 0.06, 0.002}, std::tuple{0.008, 0.036, 0.002}, std::tuple{0., 0.08, 0.005}, std::tuple{0.2, 1., 0.05});
    const double layer_height = GENERATE(0.1, 0.2, 0.25);
    CAPTURE(plan.start, plan.step, layer_height);
    const int bands  = calibration_step_count(plan.start, plan.end, plan.step); // the tower's height in mm
    const int layers = int(std::lround(bands / layer_height));
    for (int layer = 0; layer < layers; ++layer) {
        CAPTURE(layer);
        const double printed = calibration_value_for_layer(float(plan.start), float(plan.end), float(plan.step), layer, unsigned(layers));
        CHECK_THAT(adaptive_pa_tower_value(plan, (layer + 0.5) * layer_height), WithinAbs(printed, 1e-5));
    }
    for (int band = 0; band < bands; ++band) {
        CHECK(adaptive_pa_tower_height(plan, adaptive_pa_tower_value(plan, band)) == band);
        CHECK(adaptive_pa_tower_height(plan, adaptive_pa_tower_value(plan, band + 0.9)) == band);
    }
    CHECK_THAT(adaptive_pa_tower_value(plan, bands + 20.), WithinAbs(plan.end, 1e-9));
}

TEST_CASE("The adaptive PA towers are as small as their speeds allow", "[Calib][AdaptivePaTest]")
{
    using Widths = std::pair<double, double>;
    CHECK(adaptive_pa_tower_widths({39., 59., 78.}, {800., 2500.}, 0.4) == Widths(35., 40.));
    // From a corner to 200 mm/s and back takes 200^2 / 1000 = 40 mm of an edge that is 1 / sqrt(2) of the width.
    const Widths fast = adaptive_pa_tower_widths({100., 200.}, {1000., 8000.}, 0.4);
    CHECK_THAT(fast.first, WithinAbs(56.57, 0.01));
    CHECK(fast.second == 70.);
    CHECK(adaptive_pa_tower_widths({500.}, {1000.}, 0.4) == Widths(70., 70.));
    CHECK(adaptive_pa_tower_widths({78.}, {2500.}, 0.6).second == 60.);
}

TEST_CASE("The adaptive PA towers stand in rows, every other one half a place to the side", "[Calib][AdaptivePaTest]")
{
    const auto same = [](const Vec2d &a, const Vec2d &b) { return (a - b).norm() < 1e-9; };

    const AdaptivePaTowerBlock row = adaptive_pa_tower_block(3, 1, 56.);
    CHECK(same(row.size, Vec2d(168., 56.)));
    REQUIRE(row.places.size() == 3);
    CHECK(same(row.places[0], Vec2d(-56., 0.)));
    CHECK(same(row.places[1], Vec2d(0., 0.)));
    CHECK(same(row.places[2], Vec2d(56., 0.)));

    // Three speeds at two accelerations: a row for each acceleration.
    const AdaptivePaTowerBlock two = adaptive_pa_tower_block(6, 2, 10.);
    CHECK(same(two.size, Vec2d(35., 20.)));
    REQUIRE(two.places.size() == 6);
    CHECK(same(two.places[0], Vec2d(-12.5, -5.)));
    CHECK(same(two.places[3], Vec2d(-7.5, 5.)));

    // Every tower keeps a place to itself inside the block.
    for (size_t towers = 1; towers <= 9; ++towers)
        for (size_t rows = 1; rows <= towers; ++rows) {
            CAPTURE(towers, rows);
            const AdaptivePaTowerBlock block = adaptive_pa_tower_block(towers, rows, 10.);
            REQUIRE(block.places.size() == towers);
            for (size_t i = 0; i < towers; ++i) {
                const Vec2d &place = block.places[i];
                CHECK((place.cwiseAbs() + Vec2d(5., 5.) - 0.5 * block.size).maxCoeff() < 1e-9);
                for (size_t j = 0; j < i; ++j)
                    CHECK((place - block.places[j]).cwiseAbs().maxCoeff() > 10. - 1e-9);
            }
        }
    CHECK(adaptive_pa_tower_block(0, 1, 10.).places.empty());
}

TEST_CASE("An adaptive PA tower carries its speed, its acceleration and a scale", "[Calib][AdaptivePaTest]")
{
    const double nozzle = GENERATE(0.2, 0.4, 0.8);
    const double height = GENERATE(3., 15., 41.);
    CAPTURE(nozzle, height);
    Model              model;
    const ModelObject &tower = add_adaptive_pa_tower(model, 39., 12000., 40., height, nozzle);
    CHECK(tower.name == "pa_tower_39_12000");
    CHECK(tower.config.get().option<ConfigOptionFloatsNullable>("outer_wall_speed")->values == std::vector<double>{39.});
    CHECK(tower.config.get().option<ConfigOptionFloatsNullable>("outer_wall_acceleration")->values == std::vector<double>{12000.});
    REQUIRE(tower.instances.size() == 1);
    REQUIRE(tower.volumes.size() == 2);
    for (const ModelVolume *volume : tower.volumes) {
        CHECK(its_num_open_edges(volume->mesh().its) == 0);
        CHECK(its_volume(volume->mesh().its) > 0.f);
        CHECK(volume->is_model_part());
    }

    TriangleMesh body = tower.volumes[0]->mesh(), marks = tower.volumes[1]->mesh();
    body.transform(tower.volumes[0]->get_matrix());
    marks.transform(tower.volumes[1]->get_matrix());
    const BoundingBoxf3 outer = body.bounding_box(), marked = marks.bounding_box();
    CHECK(is_approx(outer.min, Vec3d(-20., -20., 0.), 1e-3));
    CHECK(is_approx(outer.max, Vec3d(20., 20. + 2. * nozzle, height), 1e-3)); // to the top of the ridge
    // The marks stand out at the back and the sides only, clear of the bed, the top and the front corner.
    CHECK_THAT(marked.max.y(), WithinAbs(20. + 1.25 * nozzle, 1e-3));
    CHECK(marked.min.y() > 10.);
    CHECK(marked.min.z() > 0.9);
    CHECK(marked.max.z() < height);
    if (height > 6.)
        CHECK_THAT(marked.max.x(), WithinAbs(20. + 1.25 * nozzle, 1e-3));
    else // too low for a tick: the numbers only
        CHECK(marked.max.x() < 20.);

    // Every layer is one island: the marks grow out of the walls, clear of the ridge.
    for (const double z : {0.5, 1.5, 0.5 * height, height - 0.1}) {
        CAPTURE(z);
        ExPolygons slice = slice_at(body, z);
        append(slice, slice_at(marks, z));
        slice = union_ex(slice);
        CHECK(slice.size() == 1);
        CHECK(slice.front().contains(Point::new_scale(0., 20. + 1.9 * nozzle)));
        for (const double side : {-1., 1.})
            CHECK_FALSE(slice.front().contains(Point::new_scale(side * (2. * nozzle + 0.5), 20.1)));
    }

    // Read from behind, the speed is on the left: at larger x.
    if (height == 15. && nozzle == 0.4) {
        double left = 0., right = 0.;
        for (const ExPolygon &shape : slice_at(marks, 2.))
            (shape.contour.centroid().x() > 0 ? left : right) += shape.area();
        CHECK(left > 0.);
        CHECK(right > left); // 12000 against 39
    }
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
