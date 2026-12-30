#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/RoundCompensation.hpp"
#include "libslic3r/RoundSizeTest.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/libslic3r.h"
#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;
using Catch::Matchers::WithinAbs;

static TriangleMesh calibration_plate(const std::string &path)
{
    TriangleMesh mesh;
    REQUIRE(mesh.ReadSTLFile((std::string(PROFILES_DIR) + "/../calib/" + path).c_str()));
    return mesh;
}
static TriangleMesh hole_plate() { return calibration_plate("hole_size/hole_plate.stl"); }
static TriangleMesh boss_plate() { return calibration_plate("boss_size/boss_plate.stl"); }

static DynamicPrintConfig process(const std::vector<std::string> &corrections, const std::string &key = "filament_hole_corrections")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "elefant_foot_compensation",  0 },
        { "skirt_loops",                0 },
        { "brim_type",                  "no_brim" },
        { "fuzzy_skin",                 "none" },
        { "layer_change_gcode",         "G92 E0\n" }, // validate() relative-E reset
    });
    if (corrections.size() > 1)
        config.set_deserialize_strict("filament_diameter", "1.75,1.75");
    config.set_key_value(key, new ConfigOptionStrings(corrections));
    return config;
}

// The regular polygon that a hole drawn with this many points slices to. Holes run clockwise.
static Polygon circle(double diameter, int points, Point center = {0, 0})
{
    Polygon polygon;
    for (int i = 0; i < points; ++i)
        polygon.points.emplace_back(center.x() + scaled<double>(diameter / 2.) * std::cos(2. * PI * i / points),
                                    center.y() + scaled<double>(diameter / 2.) * std::sin(2. * PI * i / points));
    polygon.make_clockwise();
    return polygon;
}

// The round holes or bosses of a layer, as their centers' x and y and their diameters, in mm. In rows from the front, each from the left.
struct Found { double x, y, diameter; };
static std::vector<Found> round_outlines(const ExPolygons &slices, RoundShape shape)
{
    std::vector<Found> found;
    const auto add = [&found](const Polygon &outline) {
        if (const auto round = find_round_outline(outline))
            found.push_back({unscaled<double>(round->center.x()), unscaled<double>(round->center.y()), round->diameter});
    };
    for (const ExPolygon &slice : slices)
        if (shape == RoundShape::Boss)
            add(slice.contour);
        else
            std::for_each(slice.holes.begin(), slice.holes.end(), add);
    std::sort(found.begin(), found.end(), [](const Found &a, const Found &b) { return std::pair(std::round(a.y / 5.), a.x) < std::pair(std::round(b.y / 5.), b.x); });
    return found;
}
static std::vector<Found> round_holes(const ExPolygons &slices) { return round_outlines(slices, RoundShape::Hole); }
static std::vector<Found> round_bosses(const ExPolygons &slices) { return round_outlines(slices, RoundShape::Boss); }

struct SlicedPlate {
    ExPolygons slices; // of the layer in its middle, where walls of several regions are apart
    size_t     regions{0};
    bool       warned{false};
};

// Slices a plate, which prepare may change.
static SlicedPlate slice_plate_with(const DynamicPrintConfig &config, const std::function<void(ModelObject &)> &prepare, const TriangleMesh &plate = hole_plate())
{
    Print print;
    Model model;
    ModelObject &object = *model.add_object();
    object.name         = "plate.stl";
    object.add_volume(plate);
    if (prepare)
        prepare(object);
    object.add_instance();
    object.ensure_on_bed();
    print.apply(model, config);
    print.set_status_silent();
    print.get_object(0)->slice();
    const PrintObject &sliced = *print.get_object(0);
    const Layer       &layer  = *sliced.get_layer(int(sliced.layer_count() / 2));
    SlicedPlate        result;
    result.slices = layer.lslices;
    for (const LayerRegion *region : layer.regions())
        result.regions += region->slices.empty() ? 0 : 1;
    for (const PrintStateBase::Warning &warning : sliced.step_state_with_warnings(posSlice).warnings)
        result.warned |= warning.message.find("fuzzy skin painted") != std::string::npos;
    return result;
}

static ExPolygons slice_plate(const DynamicPrintConfig &config) { return slice_plate_with(config, {}).slices; }
static ExPolygons slice_bosses(const DynamicPrintConfig &config) { return slice_plate_with(config, {}, boss_plate()).slices; }

static double area_mm2(const ExPolygons &slices)
{
    double sum = 0.;
    for (const ExPolygon &slice : slices)
        sum += slice.area();
    return sum * SCALING_FACTOR * SCALING_FACTOR;
}

// Both plates have the same outlines, those of the second wider by their table's correction.
static void check_corrected(const std::vector<Found> &plain, const std::vector<Found> &corrected, const SizeCorrections &table, double extra = 0.)
{
    REQUIRE(plain.size() == corrected.size());
    for (size_t i = 0; i < plain.size(); ++i) {
        INFO("size " << plain[i].diameter << " mm");
        CHECK_THAT(corrected[i].x, WithinAbs(plain[i].x, 0.003));
        CHECK_THAT(corrected[i].y, WithinAbs(plain[i].y, 0.003));
        CHECK_THAT(corrected[i].diameter - plain[i].diameter, WithinAbs(size_correction(table, plain[i].diameter) + extra, 0.004));
    }
}

static const std::string table_text = "2:0.4, 5:0.2, 10:0.08, 16:-0.06";

TEST_CASE("A filament's size corrections are read, written and interpolated", "[RoundCompensation]")
{
    const auto table = parse_size_corrections(" 10:0.08 ,3:0.24,5 : 0.12");
    REQUIRE(table);
    CHECK(*table == SizeCorrections{{3., 0.24}, {5., 0.12}, {10., 0.08}});
    CHECK(size_corrections_to_string(*table) == "3:0.24, 5:0.12, 10:0.08");
    CHECK(parse_size_corrections(size_corrections_to_string(*table)) == table);

    CHECK_THAT(size_correction(*table, 3.), WithinAbs(0.24, 1e-9));
    CHECK_THAT(size_correction(*table, 4.), WithinAbs(0.18, 1e-9));
    CHECK_THAT(size_correction(*table, 7.5), WithinAbs(0.10, 1e-9));
    // Nothing is known beyond the sizes that were measured, so the nearest one's correction holds.
    CHECK_THAT(size_correction(*table, 1.), WithinAbs(0.24, 1e-9));
    CHECK_THAT(size_correction(*table, 40.), WithinAbs(0.08, 1e-9));

    CHECK(parse_size_corrections("3:0.24, 5:0.12, 10:0.08,") == table);

    const auto empty = parse_size_corrections("  ");
    REQUIRE(empty);
    CHECK(empty->empty());
    CHECK(size_correction(*empty, 3.) == 0.);

    for (const char *text : {"3", "3:", ":0.2", "3:0.2,,5:0.1", "3:0.2;5:0.1", "3:0,24", "a:0.2", "3:0.2x", "0:0.2", "-3:0.2", "3:1.6", "3:-1.6", "3:0.2, 3:0.1", "3:nan", "inf:0.1"}) {
        INFO(text);
        std::string error;
        CHECK_FALSE(parse_size_corrections(text, &error));
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("Only round outlines are found", "[RoundCompensation]")
{
    for (const auto &[diameter, points] : {std::pair{1., 24}, std::pair{3., 12}, std::pair{3., 128}, std::pair{20., 36}, std::pair{60., 200}}) {
        INFO(diameter << " mm with " << points << " points");
        const auto hole = find_round_outline(circle(diameter, points, Point::new_scale(12.3, -4.5)));
        REQUIRE(hole);
        CHECK_THAT(hole->diameter, WithinAbs(diameter, 0.002));
        CHECK_THAT(unscaled<double>(hole->center.x()), WithinAbs(12.3, 0.002));
        CHECK_THAT(unscaled<double>(hole->center.y()), WithinAbs(-4.5, 0.002));
    }

    // A point where a region border meets the wall lies on an edge, nearer the center than the circle's points.
    Polygon with_border = circle(10., 24);
    with_border.points.insert(with_border.points.begin() + 5, Point((with_border.points[4] + with_border.points[5]) / 2));
    CHECK(find_round_outline(with_border));

    // Pockets with corners, and holes with a flat, an oval or a slot in them.
    CHECK_FALSE(find_round_outline(circle(5., 4)));
    CHECK_FALSE(find_round_outline(circle(5., 6)));
    CHECK_FALSE(find_round_outline(circle(5., 8)));
    Polygon flat = circle(5., 48);
    for (Point &point : flat.points)
        point.x() = std::min(point.x(), scaled<coord_t>(2.));
    CHECK_FALSE(find_round_outline(flat));
    Polygon oval = circle(5., 48);
    for (Point &point : oval.points)
        point.x() += point.x() / 10;
    CHECK_FALSE(find_round_outline(oval));
    Polygon slot = circle(5., 48);
    for (Point &point : slot.points)
        point.x() += point.x() > 0 ? scaled<coord_t>(3.) : 0;
    CHECK_FALSE(find_round_outline(slot));
}

TEST_CASE("Compensating a slice moves only its round holes", "[RoundCompensation]")
{
    const SizeCorrections table{{3., 0.3}, {10., -0.1}};
    const SizeCorrections none;
    const auto            use_table = [&table, &none](const Polygon &, RoundShape shape) -> const SizeCorrections & { return shape == RoundShape::Hole ? table : none; };
    ExPolygon             plate(circle(60., 4));
    plate.contour.make_counter_clockwise();
    plate.holes = {circle(3., 32), circle(10., 64, Point::new_scale(12., 0.)), circle(5., 6, Point::new_scale(-12., 0.))};

    ExPolygons slices{plate};
    CHECK_THAT(unscaled<double>(compensate_round_outlines(slices, use_table)), WithinAbs(0.15, 1e-4));
    REQUIRE(slices.size() == 1);
    CHECK_THAT(slices.front().contour.area(), WithinAbs(plate.contour.area(), 1.));
    REQUIRE(slices.front().holes.size() == 3);
    const std::vector<Found> holes = round_holes(slices);
    REQUIRE(holes.size() == 2);
    CHECK_THAT(holes[0].diameter, WithinAbs(3.3, 0.002));
    CHECK_THAT(holes[1].diameter, WithinAbs(9.9, 0.002));

    // Without a hole to change, the slices stay as they are.
    ExPolygons same{plate};
    CHECK(compensate_round_outlines(same, [&none](const Polygon &, RoundShape) -> const SizeCorrections & { return none; }) == 0.);
    CHECK(same == ExPolygons{plate});

    // A hole never closes.
    const SizeCorrections large{{2., -1.4}};
    ExPolygons            small{ExPolygon(plate.contour, circle(1., 32))};
    compensate_round_outlines(small, [&large](const Polygon &, RoundShape) -> const SizeCorrections & { return large; });
    REQUIRE(round_holes(small).size() == 1);
    CHECK_THAT(round_holes(small).front().diameter, WithinAbs(0.5, 0.002));
}

static void check_plate(const std::vector<Found> &found, RoundShape shape)
{
    const std::vector<double> &diameters = size_test_diameters(shape);
    REQUIRE(found.size() == diameters.size() * size_test_rows);
    for (size_t i = 0; i < diameters.size(); ++i) {
        // Row A in front, and row B behind it in reverse order.
        CHECK_THAT(found[i].diameter, WithinAbs(diameters[i], 0.01));
        CHECK_THAT(found[found.size() - 1 - i].diameter, WithinAbs(diameters[i], 0.01));
    }
}

TEST_CASE("The hole plate has the holes that the test asks for", "[RoundCompensation][Calib]")
{
    check_plate(round_holes(slice_plate(process({""}))), RoundShape::Hole);
}

TEST_CASE("The boss plate has the bosses that the test asks for", "[RoundCompensation][Calib]")
{
    check_plate(round_bosses(slice_bosses(process({""}))), RoundShape::Boss);
}

TEST_CASE("Sliced holes get the filament's corrections", "[RoundCompensation]")
{
    const SizeCorrections  table = *parse_size_corrections(table_text);
    const ExPolygons       plain = slice_plate(process({""}));
    DynamicPrintConfig     config = process({table_text});
    const ExPolygons       corrected = slice_plate(config);
    check_corrected(round_holes(plain), round_holes(corrected), table);
    // The outline stays.
    REQUIRE(corrected.size() == plain.size());
    CHECK_THAT(corrected.front().contour.area(), WithinAbs(plain.front().contour.area(), 1.));

    SECTION("not with the process's switch off") {
        config.set_deserialize_strict("adaptive_hole_compensation", "0");
        CHECK(slice_plate(config) == plain);
    }
    SECTION("not on an object with the switch off") {
        const auto switch_off = [](ModelObject &object) { object.config.set_key_value("adaptive_hole_compensation", new ConfigOptionBool(false)); };
        CHECK(slice_plate_with(config, switch_off).slices == plain);
    }
    SECTION("on top of X-Y hole compensation, which acts per side") {
        config.set_deserialize_strict("xy_hole_compensation", "0.1");
        check_corrected(round_holes(plain), round_holes(slice_plate(config)), table, 0.2);
    }
    SECTION("and polyholes are made around the corrected size") {
        DynamicPrintConfig polyholes = process({""});
        polyholes.set_deserialize_strict("hole_to_polyhole", "1");
        const double plain_area = area_mm2(slice_plate(polyholes));
        polyholes.set_key_value("filament_hole_corrections", new ConfigOptionStrings{"3:0.2"});
        double expected = 0.;
        for (const double diameter : size_test_diameters(RoundShape::Hole))
            expected += 2. * PI / 4. * ((diameter + 0.2) * (diameter + 0.2) - diameter * diameter);
        CHECK_THAT(plain_area - area_mm2(slice_plate(polyholes)), WithinAbs(expected, 0.1 * expected));
    }
}

TEST_CASE("Sliced bosses get the filament's corrections", "[RoundCompensation]")
{
    const std::string     text   = "4:0.4, 10:0.2, 14:0.08, 20:-0.06";
    const SizeCorrections table  = *parse_size_corrections(text);
    const auto            bosses = round_bosses(slice_bosses(process({""})));
    DynamicPrintConfig    config = process({text}, "filament_boss_corrections");
    check_corrected(bosses, round_bosses(slice_bosses(config)), table);

    SECTION("not with the process's switch off") {
        config.set_deserialize_strict("adaptive_boss_compensation", "0");
        CHECK(slice_bosses(config) == slice_bosses(process({""})));
    }
    SECTION("not by the switch for holes") {
        config.set_deserialize_strict("adaptive_hole_compensation", "0");
        check_corrected(bosses, round_bosses(slice_bosses(config)), table);
    }
    SECTION("on top of X-Y contour compensation, which acts per side") {
        for (const double contour : {0.1, -0.1}) {
            config.set_key_value("xy_contour_compensation", new ConfigOptionFloat(contour));
            check_corrected(bosses, round_bosses(slice_bosses(config)), table, 2. * contour);
        }
    }
    SECTION("and leave a plate with straight sides alone") {
        const ExPolygons plain = slice_plate(process({""}));
        CHECK(slice_plate(config) == plain);
    }
}

TEST_CASE("Bosses that several regions share are corrected whole", "[RoundCompensation]")
{
    const std::string     text   = "4:0.4, 10:0.2, 14:0.08, 20:-0.06";
    const auto            bosses = round_bosses(slice_bosses(process({""})));
    // A modifier over the plate's left part, up to the middle of row A's 14 mm boss.
    const double border = bosses[3].x;
    const auto   modify = [border](const char *key, int value) {
        return [border, key, value](ModelObject &object) {
            const Vec3d  center = boss_plate().bounding_box().center();
            TriangleMesh box    = Test::cube(200.);
            box.translate(float(center.x() + border - 200.), float(center.y() - 100.), -50.f);
            ModelVolume &modifier = *object.add_volume(std::move(box));
            modifier.set_type(ModelVolumeType::PARAMETER_MODIFIER);
            modifier.config.set_key_value(key, new ConfigOptionInt(value));
        };
    };

    SECTION("with one filament") {
        const SlicedPlate corrected = slice_plate_with(process({text}, "filament_boss_corrections"), modify("wall_loops", 5), boss_plate());
        REQUIRE(corrected.regions == 2);
        check_corrected(bosses, round_bosses(corrected.slices), *parse_size_corrections(text));
    }
    SECTION("each with the filament of its walls") {
        const SlicedPlate plate = slice_plate_with(process({"4:0.1", "4:0.3"}, "filament_boss_corrections"), modify("outer_wall_filament_id", 2), boss_plate());
        REQUIRE(plate.regions == 2);
        const std::vector<Found> corrected = round_bosses(plate.slices);
        REQUIRE(corrected.size() == bosses.size());
        for (size_t i = 0; i < bosses.size(); ++i) {
            if (std::abs(bosses[i].x - border) < 0.5 * bosses[i].diameter)
                continue;
            INFO("boss of " << bosses[i].diameter << " mm at " << bosses[i].x);
            CHECK_THAT(corrected[i].diameter - bosses[i].diameter, WithinAbs(bosses[i].x < border ? 0.3 : 0.1, 0.004));
        }
    }
}

TEST_CASE("A tube gets both corrections, and a boss keeps clear of the hole around it", "[RoundCompensation]")
{
    const SizeCorrections hole{{5., 0.2}, {20., 0.1}}, boss{{5., 0.3}, {20., 0.16}};
    const auto            use_both = [&hole, &boss](const Polygon &, RoundShape shape) -> const SizeCorrections & { return shape == RoundShape::Hole ? hole : boss; };
    const auto            contour  = [](double diameter) { Polygon polygon = circle(diameter, 96); polygon.make_counter_clockwise(); return polygon; };

    // A pin of 5 mm inside a tube of 20 mm with a 6 mm hole.
    ExPolygons slices{ExPolygon(contour(20.), circle(6., 96)), ExPolygon(contour(5.))};
    CHECK_THAT(unscaled<double>(compensate_round_outlines(slices, use_both)), WithinAbs(0.15, 1e-4));
    REQUIRE(slices.size() == 2);
    const std::vector<Found> holes = round_holes(slices), bosses = round_bosses(slices);
    REQUIRE(holes.size() == 1);
    CHECK_THAT(holes.front().diameter, WithinAbs(6. + size_correction(hole, 6.), 0.002));
    REQUIRE(bosses.size() == 2);
    CHECK_THAT(std::min(bosses[0].diameter, bosses[1].diameter), WithinAbs(5.3, 0.002));
    CHECK_THAT(std::max(bosses[0].diameter, bosses[1].diameter), WithinAbs(20.16, 0.002));

    // Posts with corners stay.
    ExPolygon square(circle(10., 4)), hexagon(circle(10., 6));
    square.contour.make_counter_clockwise();
    hexagon.contour.make_counter_clockwise();
    ExPolygons corners{square, hexagon};
    CHECK(compensate_round_outlines(corners, use_both) == 0.);
    CHECK(corners == ExPolygons{square, hexagon});
}

TEST_CASE("Holes that several regions share are corrected whole", "[RoundCompensation]")
{
    const ExPolygons plain = slice_plate(process({""}));
    const auto       holes = round_holes(plain);
    // A modifier over the plate's left part, up to the middle of row A's 6 mm hole.
    const double     border = holes[4].x;
    const auto       modify = [border](const char *key, int value) {
        return [border, key, value](ModelObject &object) {
            // The slices' origin is the center of the plate.
            const Vec3d  center = hole_plate().bounding_box().center();
            TriangleMesh box    = Test::cube(200.);
            box.translate(float(center.x() + border - 200.), float(center.y() - 100.), -50.f);
            ModelVolume &modifier = *object.add_volume(std::move(box));
            modifier.set_type(ModelVolumeType::PARAMETER_MODIFIER);
            modifier.config.set_key_value(key, new ConfigOptionInt(value));
        };
    };

    SECTION("with one filament") {
        const SlicedPlate corrected = slice_plate_with(process({table_text}), modify("wall_loops", 5));
        REQUIRE(corrected.regions == 2);
        check_corrected(holes, round_holes(corrected.slices), *parse_size_corrections(table_text));
        // Merging the regions moves the outlines by a rounding error, less than 0.001 mm along their 500 mm.
        CHECK_THAT(area_mm2(corrected.slices), WithinAbs(area_mm2(slice_plate(process({table_text}))), 0.5));
    }
    SECTION("each with the filament of its walls") {
        const SlicedPlate plate = slice_plate_with(process({"3:0.1", "3:0.3"}), modify("outer_wall_filament_id", 2));
        REQUIRE(plate.regions == 2);
        const std::vector<Found> corrected = round_holes(plate.slices);
        REQUIRE(corrected.size() == holes.size());
        for (size_t i = 0; i < holes.size(); ++i) {
            // Both filaments print a part of a hole on the border, so either will do for it.
            if (std::abs(holes[i].x - border) < 0.5 * holes[i].diameter)
                continue;
            INFO("hole of " << holes[i].diameter << " mm at " << holes[i].x);
            CHECK_THAT(corrected[i].diameter - holes[i].diameter, WithinAbs(holes[i].x < border ? 0.3 : 0.1, 0.004));
        }
    }
}

TEST_CASE("Fuzzy skin painting drops the size corrections, with a warning", "[RoundCompensation][FuzzySkin]")
{
    const auto paint = [](ModelObject &object) {
        ModelVolume     &volume = *object.volumes.front();
        TriangleSelector selector(volume.mesh());
        for (int facet = 0; facet < int(volume.mesh().facets_count()); ++facet)
            selector.set_facet(facet, EnforcerBlockerType::FUZZY_SKIN);
        REQUIRE(volume.fuzzy_skin_facets.set(selector));
    };
    const SlicedPlate corrected = slice_plate_with(process({table_text}), paint);
    const SlicedPlate plain     = slice_plate_with(process({""}), paint);
    CHECK(corrected.warned);
    CHECK_FALSE(plain.warned);
    CHECK_THAT(area_mm2(corrected.slices), WithinAbs(area_mm2(plain.slices), 0.01));
}

TEST_CASE("New size corrections slice again, and text that is no table is refused", "[RoundCompensation]")
{
    Print print;
    Model model;
    init_print({hole_plate()}, print, model, process({""}));
    print.get_object(0)->slice();
    REQUIRE(print.get_object(0)->is_step_done(posSlice));
    CHECK(print.validate().string == "");

    print.apply(model, process({table_text}));
    CHECK_FALSE(print.get_object(0)->is_step_done(posSlice));
    CHECK(print.validate().string == "");

    print.apply(model, process({"3 mm: 0.2"}));
    const StringObjectException refused = print.validate();
    CHECK_FALSE(refused.string.empty());
    CHECK(refused.opt_key == "filament_hole_corrections");

    // The same for bosses.
    print.apply(model, process({""}));
    print.get_object(0)->slice();
    REQUIRE(print.get_object(0)->is_step_done(posSlice));
    print.apply(model, process({table_text}, "filament_boss_corrections"));
    CHECK_FALSE(print.get_object(0)->is_step_done(posSlice));
    CHECK(print.validate().string == "");
    print.apply(model, process({"3 mm: 0.2"}, "filament_boss_corrections"));
    CHECK(print.validate().opt_key == "filament_boss_corrections");
}

TEST_CASE("Readings of the hole plate become the filament's corrections", "[RoundCompensation][Calib]")
{
    RoundSizeTest test(RoundShape::Hole);
    const auto   measure = [&test](size_t size, std::optional<double> a, std::optional<double> b = {}) { test.readings[size] = {a, b}; };
    const auto   issues  = [](const SizeTestReview &review) {
        std::map<double, SizeTestIssue> by_diameter;
        for (const auto &[issue, diameter] : review.issues)
            by_diameter.emplace(diameter, issue);
        return by_diameter;
    };

    CHECK(review_round_size_test(test).has_error());
    measure(1, 2.75, 2.77);
    CHECK(issues(review_round_size_test(test)).at(0.) == SizeTestIssue::NoReadings);

    // The first print, with some holes left out.
    measure(3, 4.88);
    measure(6, 9.93, 9.91);
    SizeTestReview review = review_round_size_test(test);
    CHECK(review.issues.empty());
    CHECK(size_corrections_to_string(review.corrections) == "3:0.24, 5:0.12, 10:0.08");
    CHECK_THAT(review.largest_error, WithinAbs(0.24, 1e-9));
    CHECK(has_unsaved_corrections(test, {}));
    CHECK_FALSE(has_unsaved_corrections(test, review.corrections));
    CHECK_FALSE(has_unsaved_corrections(RoundSizeTest(RoundShape::Hole), review.corrections));

    // The second one prints with them. What is still missing comes on top, or off again.
    RoundSizeTest again(RoundShape::Hole);
    again.printed_with = review.corrections;
    again.readings[1]  = {2.94, 2.96};
    again.readings[2]  = {4.02, {}};
    again.readings[6]  = {10.03, 10.03};
    review             = review_round_size_test(again);
    // 5 mm was not measured again and keeps its correction.
    CHECK(size_corrections_to_string(review.corrections) == "3:0.29, 4:0.16, 5:0.12, 10:0.05");
    CHECK(review.largest_error < size_test_tolerance);

    // One size alone can be measured again, and a size that is not on the plate stays as it was typed.
    RoundSizeTest one(RoundShape::Hole);
    one.printed_with = {{3., 0.24}, {3.4, 0.6}, {10., 0.08}};
    CHECK(issues(review_round_size_test(one)).at(0.) == SizeTestIssue::NoReadings);
    one.readings[1] = {2.97, {}};
    review          = review_round_size_test(one);
    CHECK(review.issues.empty());
    CHECK(size_corrections_to_string(review.corrections) == "3:0.27, 3.4:0.6, 10:0.08");

    const auto stored = round_size_test_from_json(round_size_test_to_json(again), RoundShape::Hole);
    REQUIRE(stored);
    CHECK(stored->printed_with == again.printed_with);
    CHECK(stored->readings == again.readings);
    for (const char *text : {"", "{}", "[1]", "{\"printed_with\":\"3:x\",\"readings\":[]}", "{\"printed_with\":\"\",\"readings\":[[1,2]]}"})
        CHECK_FALSE(round_size_test_from_json(text, RoundShape::Hole));
    // The other test has other sizes.
    CHECK_FALSE(round_size_test_from_json(round_size_test_to_json(again), RoundShape::Boss));

    // The reading of another hole, one that slipped, rows that disagree, and more than a table can hold.
    measure(1, 4.88);
    CHECK(issues(review_round_size_test(test)).at(3.) == SizeTestIssue::Unlikely);
    CHECK(review_round_size_test(test).corrections.empty());
    measure(1, 2.6, 2.8);
    CHECK(issues(review_round_size_test(test)).at(3.) == SizeTestIssue::RowsDiffer);
    CHECK_FALSE(review_round_size_test(test).has_error());
    measure(1, 2.76);
    measure(3, 4.6);
    CHECK(issues(review_round_size_test(test)).at(5.) == SizeTestIssue::Uneven);
    again.printed_with = {{3., 1.4}};
    again.readings[1]  = {2.8, {}};
    CHECK(issues(review_round_size_test(again)).at(3.) == SizeTestIssue::CorrectionTooBig);
    CHECK(review_round_size_test(again).has_error());
}

TEST_CASE("Readings of the boss plate become the filament's corrections", "[RoundCompensation][Calib]")
{
    // What the posts of a PPS-CF print measured, clear of the seam.
    RoundSizeTest test(RoundShape::Boss);
    REQUIRE(test.readings.size() == 5);
    test.readings[1] = {5.757, 5.747};
    test.readings[2] = {9.77, 9.81};
    test.readings[3] = {13.807, 13.805};
    test.readings[4] = {19.833, 19.78};
    const SizeTestReview review = review_round_size_test(test);
    CHECK(review.issues.empty());
    REQUIRE(review.corrections.size() == 4);
    CHECK_THAT(size_correction(review.corrections, 6.), WithinAbs(0.248, 1e-9));
    CHECK_THAT(size_correction(review.corrections, 14.), WithinAbs(0.194, 1e-9));
    CHECK_THAT(size_correction(review.corrections, 40.), WithinAbs(0.194, 0.001));

    const auto stored = round_size_test_from_json(round_size_test_to_json(test), RoundShape::Boss);
    REQUIRE(stored);
    CHECK(stored->shape == RoundShape::Boss);
    CHECK(stored->readings == test.readings);
}

TEST_CASE("A size test notices that the process's X-Y compensation changed after its print", "[RoundCompensation][Calib]")
{
    const RoundSizeTest test(RoundShape::Boss, {}, 0.02);
    // It acts per side, so a diameter changes by twice as much.
    CHECK_THAT(xy_compensation_change(test, 0.05), WithinAbs(0.06, 1e-9));
    CHECK_THAT(xy_compensation_change(test, -0.01), WithinAbs(-0.06, 1e-9));
    CHECK_THAT(xy_compensation_change(test, 0.02), WithinAbs(0., 1e-9));

    const auto stored = round_size_test_from_json(round_size_test_to_json(test), RoundShape::Boss);
    REQUIRE(stored);
    CHECK(stored->xy_compensation == test.xy_compensation);

    // A test that an older version kept does not say, so nothing is known to have changed.
    const auto old = round_size_test_from_json("{\"printed_with\":\"\",\"readings\":[[3.74,3.73],[null,null],[null,null],[null,null],[19.78,19.78]]}", RoundShape::Boss);
    REQUIRE(old);
    CHECK_FALSE(old->xy_compensation);
    CHECK(xy_compensation_change(*old, 0.05) == 0.);
}

TEST_CASE("Both plates in one print keep the seams at the back and the brims out of the holes", "[RoundCompensation][Calib]")
{
    const double brim = GENERATE(4., 25.);
    CAPTURE(brim);
    DynamicPrintConfig config = process({""});
    config.set_deserialize_strict({
        { "gcode_flavor",             "klipper" },
        { "printer_model",            "Generic" },
        { "printable_area",           "0x0,270x0,270x270,0x270" },
        { "seam_position",            "back" },
        { "brim_type",                "outer_only" },
        { "brim_width",               brim },
        { "brim_object_gap",          0 },
        { "enable_arc_fitting",       "0" },
        { "use_relative_e_distances", "1" },
    });
    const SizePlatesLayout layout = place_size_plates(brim);
    const auto             place  = [](TriangleMesh plate, double y) {
        const Vec3d center = plate.bounding_box().center();
        plate.translate(float(135. - center.x()), float(135. + y - center.y()), 0.f);
        return plate;
    };
    const TriangleMesh holes = place(hole_plate(), layout.hole_plate_y), bosses = place(boss_plate(), layout.boss_plate_y);
    const BoundingBoxf hole_plate_box(to_2d(holes.bounding_box().min), to_2d(holes.bounding_box().max));
    CHECK_THAT(holes.bounding_box().min.y() - brim, WithinAbs(135. - layout.size.y() / 2., 0.01));
    CHECK_THAT(bosses.bounding_box().max.y() + brim, WithinAbs(135. + layout.size.y() / 2., 0.01));
    CHECK_THAT(holes.bounding_box().size().x() + 2. * brim, WithinAbs(layout.size.x(), 0.01));

    Print print;
    Model model;
    init_print(std::vector<TriangleMesh>{holes, bosses}, print, model, config, nullptr, false);
    std::istringstream lines(Test::gcode(print));

    // The outer walls, each with the point it starts at.
    std::vector<std::vector<Vec2d>> walls;
    Vec2d  position(0., 0.);
    bool   outer_wall = false, brim_line = false, extruding = false;
    size_t brim_lines = 0, brim_in_plate = 0;
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(";TYPE:", 0) == 0) {
            outer_wall = line == ";TYPE:Outer wall";
            brim_line  = line == ";TYPE:Brim";
            extruding  = false;
        } else if (Vec2d to = position; std::sscanf(line.c_str(), "G1 X%lf Y%lf", &to.x(), &to.y()) == 2) {
            const bool extrudes = line.find(" E") != std::string::npos && line.find(" E-") == std::string::npos;
            if (outer_wall && extrudes) {
                if (!extruding)
                    walls.push_back({position});
                walls.back().push_back(to);
            }
            if (brim_line && extrudes) {
                ++brim_lines;
                brim_in_plate += hole_plate_box.contains(to) ? 1 : 0;
            }
            extruding = extrudes;
            position  = to;
        }
    }

    CHECK(brim_lines > 20);
    CHECK(brim_in_plate == 0);

    size_t round = 0;
    for (const std::vector<Vec2d> &wall : walls) {
        const BoundingBoxf box(wall);
        const double       radius = box.size().x() / 2.;
        // The holes and bosses, but not the plates and the digits on them.
        if (wall.size() < 12 || !std::all_of(wall.begin(), wall.end(), [&box, radius](const Vec2d &p) { return std::abs((p - box.center()).norm() - radius) < 0.05; }))
            continue;
        ++round;
        const Vec2d start = wall.front() - box.center();
        CAPTURE(box.center().x(), box.center().y(), box.size().x(), start.x(), start.y());
        // Within 30 degrees of the back.
        CHECK(start.y() > std::abs(start.x()) * std::sqrt(3.));
    }
    // 16 holes in 5 mm of layers and 10 bosses in 8 mm.
    CHECK(round > 16 * 20 + 10 * 30);
}
