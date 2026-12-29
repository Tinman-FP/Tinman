#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/HoleCompensation.hpp"
#include "libslic3r/HoleSizeTest.hpp"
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

static TriangleMesh hole_plate()
{
    TriangleMesh mesh;
    REQUIRE(mesh.ReadSTLFile((std::string(PROFILES_DIR) + "/../calib/hole_size/hole_plate.stl").c_str()));
    return mesh;
}

static DynamicPrintConfig process(const std::vector<std::string> &corrections)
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
    config.set_key_value("filament_hole_corrections", new ConfigOptionStrings(corrections));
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

// The round holes of a layer, as their centers' x and y and their diameters, in mm. In rows from the front, each from the left.
struct FoundHole { double x, y, diameter; };
static std::vector<FoundHole> round_holes(const ExPolygons &slices)
{
    std::vector<FoundHole> holes;
    for (const ExPolygon &slice : slices)
        for (const Polygon &hole : slice.holes)
            if (const auto round = find_round_hole(hole))
                holes.push_back({unscaled<double>(round->center.x()), unscaled<double>(round->center.y()), round->diameter});
    std::sort(holes.begin(), holes.end(), [](const FoundHole &a, const FoundHole &b) { return std::pair(std::round(a.y / 5.), a.x) < std::pair(std::round(b.y / 5.), b.x); });
    return holes;
}

struct SlicedPlate {
    ExPolygons slices; // of the layer in its middle, where walls of several regions are apart
    size_t     regions{0};
    bool       warned{false};
};

// Slices a plate, which prepare may change.
static SlicedPlate slice_plate_with(const DynamicPrintConfig &config, const std::function<void(ModelObject &)> &prepare)
{
    Print print;
    Model model;
    ModelObject &object = *model.add_object();
    object.name         = "hole_plate.stl";
    object.add_volume(hole_plate());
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

static double area_mm2(const ExPolygons &slices)
{
    double sum = 0.;
    for (const ExPolygon &slice : slices)
        sum += slice.area();
    return sum * SCALING_FACTOR * SCALING_FACTOR;
}

// Both plates have the same holes, those of the second wider by their table's correction.
static void check_corrected(const std::vector<FoundHole> &plain, const std::vector<FoundHole> &corrected, const HoleCorrections &table, double extra = 0.)
{
    REQUIRE(plain.size() == corrected.size());
    for (size_t i = 0; i < plain.size(); ++i) {
        INFO("hole of " << plain[i].diameter << " mm");
        CHECK_THAT(corrected[i].x, WithinAbs(plain[i].x, 0.003));
        CHECK_THAT(corrected[i].y, WithinAbs(plain[i].y, 0.003));
        CHECK_THAT(corrected[i].diameter - plain[i].diameter, WithinAbs(hole_correction(table, plain[i].diameter) + extra, 0.004));
    }
}

static const std::string table_text = "2:0.4, 5:0.2, 10:0.08, 16:-0.06";

TEST_CASE("A filament's hole corrections are read, written and interpolated", "[HoleCompensation]")
{
    const auto table = parse_hole_corrections(" 10:0.08 ,3:0.24,5 : 0.12");
    REQUIRE(table);
    CHECK(*table == HoleCorrections{{3., 0.24}, {5., 0.12}, {10., 0.08}});
    CHECK(hole_corrections_to_string(*table) == "3:0.24, 5:0.12, 10:0.08");
    CHECK(parse_hole_corrections(hole_corrections_to_string(*table)) == table);

    CHECK_THAT(hole_correction(*table, 3.), WithinAbs(0.24, 1e-9));
    CHECK_THAT(hole_correction(*table, 4.), WithinAbs(0.18, 1e-9));
    CHECK_THAT(hole_correction(*table, 7.5), WithinAbs(0.10, 1e-9));
    // Nothing is known beyond the sizes that were measured, so the nearest one's correction holds.
    CHECK_THAT(hole_correction(*table, 1.), WithinAbs(0.24, 1e-9));
    CHECK_THAT(hole_correction(*table, 40.), WithinAbs(0.08, 1e-9));

    CHECK(parse_hole_corrections("3:0.24, 5:0.12, 10:0.08,") == table);

    const auto empty = parse_hole_corrections("  ");
    REQUIRE(empty);
    CHECK(empty->empty());
    CHECK(hole_correction(*empty, 3.) == 0.);

    for (const char *text : {"3", "3:", ":0.2", "3:0.2,,5:0.1", "3:0.2;5:0.1", "3:0,24", "a:0.2", "3:0.2x", "0:0.2", "-3:0.2", "3:1.6", "3:-1.6", "3:0.2, 3:0.1", "3:nan", "inf:0.1"}) {
        INFO(text);
        std::string error;
        CHECK_FALSE(parse_hole_corrections(text, &error));
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("Only round holes are found", "[HoleCompensation]")
{
    for (const auto &[diameter, points] : {std::pair{1., 24}, std::pair{3., 12}, std::pair{3., 128}, std::pair{20., 36}, std::pair{60., 200}}) {
        INFO(diameter << " mm with " << points << " points");
        const auto hole = find_round_hole(circle(diameter, points, Point::new_scale(12.3, -4.5)));
        REQUIRE(hole);
        CHECK_THAT(hole->diameter, WithinAbs(diameter, 0.002));
        CHECK_THAT(unscaled<double>(hole->center.x()), WithinAbs(12.3, 0.002));
        CHECK_THAT(unscaled<double>(hole->center.y()), WithinAbs(-4.5, 0.002));
    }

    // A point where a region border meets the wall lies on an edge, nearer the center than the circle's points.
    Polygon with_border = circle(10., 24);
    with_border.points.insert(with_border.points.begin() + 5, Point((with_border.points[4] + with_border.points[5]) / 2));
    CHECK(find_round_hole(with_border));

    // Pockets with corners, and holes with a flat, an oval or a slot in them.
    CHECK_FALSE(find_round_hole(circle(5., 4)));
    CHECK_FALSE(find_round_hole(circle(5., 6)));
    CHECK_FALSE(find_round_hole(circle(5., 8)));
    Polygon flat = circle(5., 48);
    for (Point &point : flat.points)
        point.x() = std::min(point.x(), scaled<coord_t>(2.));
    CHECK_FALSE(find_round_hole(flat));
    Polygon oval = circle(5., 48);
    for (Point &point : oval.points)
        point.x() += point.x() / 10;
    CHECK_FALSE(find_round_hole(oval));
    Polygon slot = circle(5., 48);
    for (Point &point : slot.points)
        point.x() += point.x() > 0 ? scaled<coord_t>(3.) : 0;
    CHECK_FALSE(find_round_hole(slot));
}

TEST_CASE("Compensating a slice moves only its round holes", "[HoleCompensation]")
{
    const HoleCorrections table{{3., 0.3}, {10., -0.1}};
    const auto            use_table = [&table](const Polygon &) -> const HoleCorrections & { return table; };
    ExPolygon             plate(circle(60., 4));
    plate.contour.make_counter_clockwise();
    plate.holes = {circle(3., 32), circle(10., 64, Point::new_scale(12., 0.)), circle(5., 6, Point::new_scale(-12., 0.))};

    ExPolygons slices{plate};
    CHECK_THAT(unscaled<double>(compensate_round_holes(slices, use_table)), WithinAbs(0.15, 1e-4));
    REQUIRE(slices.size() == 1);
    CHECK_THAT(slices.front().contour.area(), WithinAbs(plate.contour.area(), 1.));
    REQUIRE(slices.front().holes.size() == 3);
    const std::vector<FoundHole> holes = round_holes(slices);
    REQUIRE(holes.size() == 2);
    CHECK_THAT(holes[0].diameter, WithinAbs(3.3, 0.002));
    CHECK_THAT(holes[1].diameter, WithinAbs(9.9, 0.002));

    // Without a hole to change, the slices stay as they are.
    const HoleCorrections none;
    ExPolygons            same{plate};
    CHECK(compensate_round_holes(same, [&none](const Polygon &) -> const HoleCorrections & { return none; }) == 0.);
    CHECK(same == ExPolygons{plate});

    // A hole never closes.
    const HoleCorrections large{{2., -1.4}};
    ExPolygons            small{ExPolygon(plate.contour, circle(1., 32))};
    compensate_round_holes(small, [&large](const Polygon &) -> const HoleCorrections & { return large; });
    REQUIRE(round_holes(small).size() == 1);
    CHECK_THAT(round_holes(small).front().diameter, WithinAbs(0.5, 0.002));
}

TEST_CASE("The hole plate has the holes that the test asks for", "[HoleCompensation][Calib]")
{
    const std::vector<FoundHole> holes = round_holes(slice_plate(process({""})));
    REQUIRE(holes.size() == hole_test_diameters.size() * hole_test_rows);
    for (size_t i = 0; i < hole_test_diameters.size(); ++i) {
        // Row A in front, and row B behind it in reverse order.
        CHECK_THAT(holes[i].diameter, WithinAbs(hole_test_diameters[i], 0.005));
        CHECK_THAT(holes[holes.size() - 1 - i].diameter, WithinAbs(hole_test_diameters[i], 0.005));
    }
}

TEST_CASE("Sliced holes get the filament's corrections", "[HoleCompensation]")
{
    const HoleCorrections  table = *parse_hole_corrections(table_text);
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
        for (const double diameter : hole_test_diameters)
            expected += 2. * PI / 4. * ((diameter + 0.2) * (diameter + 0.2) - diameter * diameter);
        CHECK_THAT(plain_area - area_mm2(slice_plate(polyholes)), WithinAbs(expected, 0.1 * expected));
    }
}

TEST_CASE("Holes that several regions share are corrected whole", "[HoleCompensation]")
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
        check_corrected(holes, round_holes(corrected.slices), *parse_hole_corrections(table_text));
        // Merging the regions moves the outlines by a rounding error, less than 0.001 mm along their 500 mm.
        CHECK_THAT(area_mm2(corrected.slices), WithinAbs(area_mm2(slice_plate(process({table_text}))), 0.5));
    }
    SECTION("each with the filament of its walls") {
        const SlicedPlate plate = slice_plate_with(process({"3:0.1", "3:0.3"}), modify("outer_wall_filament_id", 2));
        REQUIRE(plate.regions == 2);
        const std::vector<FoundHole> corrected = round_holes(plate.slices);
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

TEST_CASE("Fuzzy skin painting drops the hole corrections, with a warning", "[HoleCompensation][FuzzySkin]")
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

TEST_CASE("New hole corrections slice again, and text that is no table is refused", "[HoleCompensation]")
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
}

TEST_CASE("Readings of the hole plate become the filament's corrections", "[HoleCompensation][Calib]")
{
    HoleSizeTest test;
    const auto   measure = [&test](size_t size, std::optional<double> a, std::optional<double> b = {}) { test.readings[size] = {a, b}; };
    const auto   issues  = [](const HoleTestReview &review) {
        std::map<double, HoleTestIssue> by_diameter;
        for (const auto &[issue, diameter] : review.issues)
            by_diameter.emplace(diameter, issue);
        return by_diameter;
    };

    CHECK(review_hole_size_test(test).has_error());
    measure(1, 2.75, 2.77);
    CHECK(issues(review_hole_size_test(test)).at(0.) == HoleTestIssue::NoReadings);

    // The first print, with some holes left out.
    measure(3, 4.88);
    measure(6, 9.93, 9.91);
    HoleTestReview review = review_hole_size_test(test);
    CHECK(review.issues.empty());
    CHECK(hole_corrections_to_string(review.corrections) == "3:0.24, 5:0.12, 10:0.08");
    CHECK_THAT(review.largest_error, WithinAbs(0.24, 1e-9));

    // The second one prints with them. What is still missing comes on top, or off again.
    HoleSizeTest again;
    again.printed_with = review.corrections;
    again.readings[1]  = {2.94, 2.96};
    again.readings[2]  = {4.02, {}};
    again.readings[6]  = {10.03, 10.03};
    review             = review_hole_size_test(again);
    // 5 mm was not measured again and keeps its correction.
    CHECK(hole_corrections_to_string(review.corrections) == "3:0.29, 4:0.16, 5:0.12, 10:0.05");
    CHECK(review.largest_error < hole_test_tolerance);

    // One size alone can be measured again, and a size that is not on the plate stays as it was typed.
    HoleSizeTest one;
    one.printed_with = {{3., 0.24}, {3.4, 0.6}, {10., 0.08}};
    CHECK(issues(review_hole_size_test(one)).at(0.) == HoleTestIssue::NoReadings);
    one.readings[1] = {2.97, {}};
    review          = review_hole_size_test(one);
    CHECK(review.issues.empty());
    CHECK(hole_corrections_to_string(review.corrections) == "3:0.27, 3.4:0.6, 10:0.08");

    const auto stored = hole_size_test_from_json(hole_size_test_to_json(again));
    REQUIRE(stored);
    CHECK(stored->printed_with == again.printed_with);
    CHECK(stored->readings == again.readings);
    for (const char *text : {"", "{}", "[1]", "{\"printed_with\":\"3:x\",\"readings\":[]}", "{\"printed_with\":\"\",\"readings\":[[1,2]]}"})
        CHECK_FALSE(hole_size_test_from_json(text));

    // The reading of another hole, one that slipped, rows that disagree, and more than a table can hold.
    measure(1, 4.88);
    CHECK(issues(review_hole_size_test(test)).at(3.) == HoleTestIssue::Unlikely);
    CHECK(review_hole_size_test(test).corrections.empty());
    measure(1, 2.6, 2.8);
    CHECK(issues(review_hole_size_test(test)).at(3.) == HoleTestIssue::RowsDiffer);
    CHECK_FALSE(review_hole_size_test(test).has_error());
    measure(1, 2.76);
    measure(3, 4.6);
    CHECK(issues(review_hole_size_test(test)).at(5.) == HoleTestIssue::Uneven);
    again.printed_with = {{3., 1.4}};
    again.readings[1]  = {2.8, {}};
    CHECK(issues(review_hole_size_test(again)).at(3.) == HoleTestIssue::CorrectionTooBig);
    CHECK(review_hole_size_test(again).has_error());
}
