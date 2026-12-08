#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"
#include "test_helpers.hpp"

using namespace Slic3r;

namespace {

struct Move
{
    double feedrate; // mm/min
    double e_per_mm;
};

// Extruding moves under a ";TYPE:<type>" tag: only the first one after each tag, or all of them. The PA line test prints
// no object, so its fast segments are the first move after each ";TYPE:Outer wall" and the box under its numbers is
// all of ";TYPE:Bottom surface".
std::vector<Move> extrusions_of_type(const std::string &gcode, const std::string &type, bool first_only)
{
    const std::string  tag = ";TYPE:" + type;
    std::vector<Move>  out;
    std::istringstream lines(gcode);
    std::string        line;
    bool               relative = false;
    bool               armed    = false;
    double             x = 0., y = 0., e = 0., f = 0.;
    while (std::getline(lines, line)) {
        if (line.rfind(";TYPE:", 0) == 0) {
            armed = line == tag;
            continue;
        }
        if (line.rfind("M83", 0) == 0)
            relative = true;
        else if (line.rfind("M82", 0) == 0)
            relative = false;
        const bool is_move = line.rfind("G1 ", 0) == 0 || line.rfind("G0 ", 0) == 0;
        if (!is_move && line.rfind("G92 ", 0) != 0)
            continue;

        std::istringstream words(line.substr(0, line.find(';')));
        std::string        word;
        words >> word; // the command
        double nx = x, ny = y, ev = 0.;
        bool   has_e = false;
        while (words >> word) {
            const double v = std::stod(word.substr(1));
            switch (word[0]) {
            case 'X': nx = v; break;
            case 'Y': ny = v; break;
            case 'E': ev = v; has_e = true; break;
            case 'F': f = v; break;
            default: break;
            }
        }
        if (!is_move) { // G92
            if (has_e)
                e = ev;
            continue;
        }
        const double length = std::hypot(nx - x, ny - y);
        if (has_e && armed && length > 0.) {
            out.push_back({f, (relative ? ev : ev - e) / length});
            armed = !first_only;
        }
        if (has_e)
            e = relative ? e + ev : ev;
        x = nx;
        y = ny;
    }
    return out;
}

} // namespace

TEST_CASE("The PA line test prints with the speed and extrusion of the filament assigned to it", "[Calib]")
{
    // Filament 1: 1.75 mm, flow ratio 1, up to 21 mm3/s. Filament 2: 2.85 mm, flow ratio 0.9, up to 4 mm3/s, so its
    // volumetric limit caps the fast lines well below filament 1's.
    const int  filament      = GENERATE(1, 2);
    const bool print_numbers = GENERATE(false, true);
    CAPTURE(filament, print_numbers);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"filament_self_index", "1,2"},
        {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"filament_diameter", "1.75,2.85"},
        {"filament_flow_ratio", "1,0.9"},
        {"filament_max_volumetric_speed", "21,4"},
        {"print_flow_ratio", "1"},
        {"outer_wall_speed", "200"},
        {"initial_layer_print_height", "0.2"},
        {"enable_prime_tower", 0},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", std::to_string(filament)}}};
    Test::init_print({Test::cube(20)}, print, model, config, &overrides);
    Calib_Params params;
    params.mode          = CalibMode::Calib_PA_Line;
    params.start         = 0.;
    params.end           = 0.02;
    params.step          = 0.002;
    params.print_numbers = print_numbers;
    print.set_calib_params(params);
    const std::string       gcode    = Test::gcode(print);
    const std::vector<Move> segments = extrusions_of_type(gcode, "Outer wall", true);
    REQUIRE_FALSE(segments.empty());
    // The box under the numbers is drawn with the same line width and height as the PA lines.
    const std::vector<Move> box = extrusions_of_type(gcode, "Bottom surface", false);
    CHECK(box.empty() != print_numbers);

    // The test prints 1.5 nozzle-wide lines on the 0.2 mm first layer (CalibPressureAdvanceLine).
    const size_t idx          = size_t(filament - 1);
    const double mm3_per_mm   = Flow(0.4 * 1.5, 0.2, 0.4).mm3_per_mm();
    const double max_vol      = config.option<ConfigOptionFloats>("filament_max_volumetric_speed")->get_at(idx);
    const double diameter     = config.option<ConfigOptionFloats>("filament_diameter")->get_at(idx);
    const double flow_ratio   = config.option<ConfigOptionFloatsNullable>("filament_flow_ratio")->get_at(idx);
    // Fast lines run at the outer wall speed (at least 100 mm/s), capped by the filament's volumetric speed.
    const double fast_speed   = std::floor(std::min(std::max(100., 200.), max_vol / mm3_per_mm));
    const double e_per_mm     = mm3_per_mm * flow_ratio / (PI * diameter * diameter / 4.);
    for (const Move &move : segments) {
        CHECK_THAT(move.feedrate, Catch::Matchers::WithinAbs(fast_speed * 60., 1.));
        CHECK_THAT(move.e_per_mm, Catch::Matchers::WithinRel(e_per_mm, 0.005));
    }
    for (const Move &move : box)
        CHECK_THAT(move.e_per_mm, Catch::Matchers::WithinRel(e_per_mm, 0.005));
}

namespace {

// Each layer's "; Calib_Retraction_tower" line: the layer's top and its retraction length.
std::vector<std::pair<double, double>> retraction_lengths(const std::string &gcode)
{
    const std::string                      tag = "; Calib_Retraction_tower: Z_HEIGHT: ";
    std::vector<std::pair<double, double>> out;
    std::istringstream                     lines(gcode);
    std::string                            line;
    while (std::getline(lines, line)) {
        double z = 0., length = 0.;
        if (line.rfind(tag, 0) == 0 && std::sscanf(line.c_str() + tag.size(), "%lf, length:%lf", &z, &length) == 2)
            out.emplace_back(z, length);
    }
    return out;
}

// Per layer, where each outer wall loop starts: the seam.
std::vector<std::vector<Vec2d>> outer_wall_starts(const std::string &gcode)
{
    std::vector<std::vector<Vec2d>> layers;
    std::istringstream              lines(gcode);
    std::string                     line;
    bool                            relative = false, outer = false, travelled = true;
    double                          x = 0., y = 0., e = 0.;
    while (std::getline(lines, line)) {
        if (line.rfind(";LAYER_CHANGE", 0) == 0)
            layers.emplace_back();
        else if (line.rfind(";TYPE:", 0) == 0)
            outer = line == ";TYPE:Outer wall";
        else if (line.rfind("M83", 0) == 0 || line.rfind("M82", 0) == 0)
            relative = line[2] == '3';
        if (line.rfind("G1 ", 0) != 0 && line.rfind("G0 ", 0) != 0)
            continue;
        std::istringstream words(line.substr(3, line.find(';') - 3));
        std::string        word;
        double             nx = x, ny = y, ev = relative ? 0. : e;
        while (words >> word) {
            if (word[0] == 'X') nx = std::stod(word.substr(1));
            if (word[0] == 'Y') ny = std::stod(word.substr(1));
            if (word[0] == 'E') ev = std::stod(word.substr(1));
        }
        const bool moves    = nx != x || ny != y;
        const bool extrudes = moves && (relative ? ev : ev - e) > 0.;
        if (extrudes && travelled && outer && !layers.empty())
            layers.back().emplace_back(x, y);
        if (moves)
            travelled = !extrudes;
        e         = relative ? e + ev : ev;
        x         = nx;
        y         = ny;
    }
    return layers;
}

struct SlicedTower
{
    std::string                        gcode;
    std::vector<double>                slice_z;
    std::vector<std::array<double, 2>> outer; // per layer above the base: the left pillar's min x, the right one's max x
};

// The retraction tower as Plater::calib_retraction makes it, cut to the range, sliced with or without its band marks.
SlicedTower slice_retraction_tower(const Calib_Params &params, bool marks)
{
    Model model = Model::read_from_file(std::string(PROFILES_DIR) + "/../calib/retraction/retraction_tower.drc");
    REQUIRE(model.objects.size() == 1);
    {
        const double       height = 1.4 + (params.end - params.start) / params.step - EPSILON;
        const ModelObject *tower  = model.objects.front();
        Cut cut(tower, 0, Geometry::translation_transform(height * Vec3d::UnitZ() - tower->instances.front()->get_offset()),
                ModelObjectCutAttribute::KeepLower);
        const ModelObjectPtrs lower = cut.perform_with_plane();
        REQUIRE(lower.size() == 1);
        model.delete_object(size_t(0));
        model.add_object(*lower.front())->ensure_on_bed();
    }
    if (marks)
        REQUIRE(add_retraction_tower_marks(*model.objects.front()));

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"layer_height", 0.2}, {"initial_layer_print_height", 0.2}, {"wall_loops", 2},
                                   {"top_shell_layers", 0}, {"bottom_shell_layers", 3}, {"sparse_infill_density", "0%"},
                                   {"skirt_loops", 0}, {"brim_type", "no_brim"}});
    Print print;
    print.auto_assign_extruders(model.objects.front());
    print.apply(model, config);
    print.validate();
    print.set_calib_params(params);

    SlicedTower tower;
    tower.gcode = Test::gcode(print);
    for (const Layer *layer : print.objects().front()->layers()) {
        if (layer->slice_z < 0.4) // the base plate
            continue;
        REQUIRE(layer->lslices.size() == 2); // a notch never cuts a pillar apart
        BoundingBox a = get_extents(layer->lslices[0]), b = get_extents(layer->lslices[1]);
        if (a.center().x() > b.center().x())
            std::swap(a, b);
        tower.slice_z.push_back(layer->slice_z);
        tower.outer.push_back({unscale<double>(a.min.x()), unscale<double>(b.max.x())});
    }
    return tower;
}

} // namespace

TEST_CASE("The retraction tower notches the start of each band and keeps its lengths and seam", "[Calib][Regression]")
{
    // A K2 Plus chat graded a 0.2 to 2.0 mm tower by measuring a photo against the G-code (report, 2026-12-07).
    struct Range { double start, end, step; size_t bands; };
    for (const Range range : {Range{0.2, 2., 0.2, 10}, Range{0., 2., 0.1, 21}}) {
        CAPTURE(range.start, range.end, range.step);
        Calib_Params params;
        params.mode  = CalibMode::Calib_Retraction_tower;
        params.start = range.start;
        params.end   = range.end;
        params.step  = range.step;
        const SlicedTower plain  = slice_retraction_tower(params, false);
        const SlicedTower marked = slice_retraction_tower(params, true);

        // The marks change no layer and no retraction length.
        const std::vector<std::pair<double, double>> lengths = retraction_lengths(marked.gcode);
        REQUIRE_FALSE(lengths.empty());
        CHECK(lengths == retraction_lengths(plain.gcode));
        CHECK_THAT(lengths.back().second, Catch::Matchers::WithinAbs(range.end, 1e-6));
        REQUIRE(marked.slice_z == plain.slice_z);

        // One mark at each band start after the first, deeper every fifth band.
        const std::vector<RetractionTowerMark> marks = retraction_tower_marks(1.4 + (range.end - range.start) / range.step - EPSILON);
        REQUIRE(marks.size() == range.bands - 1);
        for (const RetractionTowerMark &mark : marks) {
            CAPTURE(mark.band);
            CHECK(mark.depth == (mark.band % 5 == 0 ? 1. : 0.6));
            // The band's first layer in the G-code starts at the mark.
            const auto first = std::find_if(lengths.begin(), lengths.end(), [&](const auto &l) {
                return std::abs(l.second - (range.start + mark.band * range.step)) < 1e-6;
            });
            REQUIRE(first != lengths.end());
            CHECK_THAT(first->first - 0.2, Catch::Matchers::WithinAbs(mark.z, 1e-6));
        }

        // Each pillar's outer side is cut back by the notch's depth less the height into it, and nowhere else.
        for (size_t i = 0; i < marked.slice_z.size(); ++i) {
            const double z = marked.slice_z[i];
            CAPTURE(z);
            double expected = 0.;
            for (const RetractionTowerMark &mark : marks)
                if (z > mark.z && z < mark.z + mark.depth)
                    expected = mark.depth - (z - mark.z);
            CHECK_THAT(marked.outer[i][0] - plain.outer[i][0], Catch::Matchers::WithinAbs(expected, 0.03));
            CHECK_THAT(plain.outer[i][1] - marked.outer[i][1], Catch::Matchers::WithinAbs(expected, 0.03));
        }

        // On every pillar layer the seam stays on the ridge each pillar turns to the other, where the plain tower has
        // it (the ridge is 0.6 mm across), so every travel between the pillars, which the test strings on, is as long
        // as before. Without the enforcer the marks moved it to the far sides, 5 mm away.
        const std::vector<std::vector<Vec2d>> plain_seams = outer_wall_starts(plain.gcode);
        const std::vector<std::vector<Vec2d>> seams       = outer_wall_starts(marked.gcode);
        REQUIRE(seams.size() == plain_seams.size());
        for (size_t i = seams.size() - marked.slice_z.size(); i < seams.size(); ++i) {
            CAPTURE(i);
            REQUIRE(seams[i].size() == 2);
            REQUIRE(plain_seams[i].size() == 2);
            for (size_t j = 0; j < 2; ++j)
                CHECK((seams[i][j] - plain_seams[i][j]).norm() < 0.3);
        }
    }
}
