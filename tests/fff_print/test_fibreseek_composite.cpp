// End-to-end checks of composite-only FibreSeek slicing. The clean-room route planner
// (src/libslic3r/Fibreseek) runs at the end of the infill step, PrintObject::plan_fibreseek_routes()
// trims the plastic fills under the fibre, and GCode::extrude_fiberseek_composite_routes_for_layer()
// writes the routes. The strand values here are throwaway test data. Nothing here talks to a printer.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <boost/filesystem/operations.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Fibreseek/WriterAdapter.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"
#include "test_helpers.hpp"
#include "test_utils.hpp"

using namespace Slic3r;
using Catch::Matchers::ContainsSubstring;

namespace {

// The fibre settings for a 60 x 40 x 4 mm plate with medium reinforcement: fibre on every second layer.
void set_composite_only(DynamicPrintConfig &config)
{
    config.set_deserialize_strict({
        { "fiber_enabled", "1" },
        { "fiber_manufacturing_mode", "composite_only" },
        { "fiber_generate_perimeters", "1" },
        { "fiber_generate_infill", "1" },
        { "fiber_reinforcement_mode", "medium" },
        { "fiber_cut_distance", "58" },
        { "fiber_restart_length", "55" },
        { "continuous_fiber_diameter", "0.25" },
        { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.2" },
        { "wall_loops", "2" },
        { "skirt_loops", "0" },
        { "brim_type", "no_brim" },
        { "enable_prime_tower", "0" },
    });
}

// The Seeker 3 composite printer as the generated profile sets it up: extruder 1 (0.4 mm) prints
// the plastic filament, extruder 2 (0.7 mm) the CFC composite, which carries the strand data.
DynamicPrintConfig composite_only_config()
{
    DynamicPrintConfig config = Test::multifilament_config(2, {
        { "nozzle_diameter", "0.4,0.7" },
        { "printer_extruder_id", "1,2" },
        { "printer_extruder_variant", "Direct Drive Standard,Direct Drive Standard" },
        { "extruder_printable_height", "0,0" },
        { "filament_self_index", "1,2" },
        { "filament_map", "1,2" },
        { "single_extruder_multi_material", "0" },
        { "filament_type", "PCTG;CFC" },
        { "fiber_feed_factor", "0,0.8" },
    });
    Test::size_flush_to_nozzles(config);
    set_composite_only(config);
    return config;
}

void init_plate(Print &print, Model &model, const DynamicPrintConfig &config)
{
    Test::init_print({ TriangleMesh(its_make_cube(60., 40., 4.)) }, print, model, config);
}

void collect_fill_polylines(const ExtrusionEntity &entity, Polylines &out)
{
    if (const auto *collection = dynamic_cast<const ExtrusionEntityCollection *>(&entity)) {
        for (const ExtrusionEntity *child : collection->entities)
            collect_fill_polylines(*child, out);
    } else if (const auto *path = dynamic_cast<const ExtrusionPath *>(&entity)) {
        out.push_back(path->polyline.to_polyline());
    } else if (const auto *multi = dynamic_cast<const ExtrusionMultiPath *>(&entity)) {
        for (const ExtrusionPath &p : multi->paths)
            out.push_back(p.polyline.to_polyline());
    } else if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(&entity)) {
        for (const ExtrusionPath &p : loop->paths)
            out.push_back(p.polyline.to_polyline());
    }
}

size_t count(const std::string &text, const std::string &needle)
{
    size_t n = 0;
    for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size()))
        ++n;
    return n;
}

// The plate with FibreSeek's Seeker 3 values as Rocket's presets give them: FibreSeek's cut G-code,
// a 1.8 mm extended contact radius, and the composite's retraction (1 mm on travel, 5 mm on tool
// change, extra length on restart -1 for both, at 10 mm/s).
DynamicPrintConfig seeker3_config()
{
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({
        { "fiber_cut_gcode", "M2800\nM400\n;CUT DISTANCE 54.8" },
        { "fiber_nozzle_contact_radius_extended", "1.8" },
        { "retraction_length", "1,1" },
        { "retract_restart_extra", "-1,-1" },
        { "retract_length_toolchange", "5,5" },
        { "retract_restart_extra_toolchange", "-1,-1" },
        { "retraction_speed", "10,10" },
    });
    return config;
}

// Adds a modifier with the "No fiber" setting over the first `length` mm of the object's X.
ModelVolume *add_no_fiber_modifier(Model &model, float length, bool exclude)
{
    TriangleMesh box(its_make_cube(length + 10., 60., 10.));
    box.translate(-10.f, -10.f, -3.f);
    ModelVolume *modifier = model.objects.front()->add_volume(std::move(box), ModelVolumeType::PARAMETER_MODIFIER, false);
    modifier->config.set_key_value("fiber_exclude", new ConfigOptionBool(exclude));
    return modifier;
}

// A number following `axis` in a G-code move, if the move has that axis.
bool axis_value(const std::string &move, char axis, double &value)
{
    const size_t at = move.find(std::string(" ") + axis);
    if (at == std::string::npos)
        return false;
    value = std::stod(move.substr(at + 2));
    return true;
}

// The XY path from each "; Start to cut" to the following "; Cutting completed.".
std::vector<double> path_after_cuts(const std::string &gcode)
{
    std::vector<double> paths;
    double x = 0., y = 0.;
    bool after_cut = false;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line == "; Start to cut") {
            paths.push_back(0.);
            after_cut = true;
        } else if (line == "; Cutting completed.") {
            after_cut = false;
        }
        if (line.rfind("G0 ", 0) != 0 && line.rfind("G1 ", 0) != 0)
            continue;
        const std::string move = line.substr(0, line.find(';'));
        double nx = x, ny = y;
        axis_value(move, 'X', nx);
        axis_value(move, 'Y', ny);
        if (after_cut)
            paths.back() += std::hypot(nx - x, ny - y);
        x = nx;
        y = ny;
    }
    return paths;
}

} // namespace

TEST_CASE("Composite-only slicing plans fibre routes and keeps plastic fill out from under them", "[Fibreseek][FibreseekSlicing]")
{
    Print print;
    Model model;
    init_plate(print, model, composite_only_config());
    print.process();

    size_t fibre_layers   = 0;
    double plastic_fill_mm = 0.;
    for (const Layer *layer : print.objects().front()->layers()) {
        for (const LayerRegion *layerm : layer->regions()) {
            const Fibreseek::WriterLayerRoutes &routes = layerm->fibreseek_routes;
            if (routes.routes.empty())
                continue;
            ++fibre_layers;
            Polylines beads;
            for (const Fibreseek::WriterRoute &route : routes.routes) {
                CHECK(route.is_release_safe());
                for (const Fibreseek::WriterRouteSegment &segment : route.planned_segments)
                    beads.push_back(segment.polyline);
            }
            // The fibre bead is 0.8 mm wide; stay 0.05 mm inside its edge so clipping round-off
            // at the boundary doesn't count.
            const ExPolygons under_fibre = union_ex(offset(beads, float(scale_(0.35))));
            Polylines fills;
            for (const ExtrusionEntity *entity : layerm->fills.entities)
                collect_fill_polylines(*entity, fills);
            for (const Polyline &fill : fills)
                plastic_fill_mm += unscaled(fill.length());
            double overlap_mm = 0.;
            for (const Polyline &piece : intersection_pl(fills, under_fibre))
                overlap_mm += unscaled(piece.length());
            CHECK(overlap_mm < 0.1);
        }
    }
    // 20 layers, the first and the last fibre-free, fibre every second layer.
    CHECK(fibre_layers >= 8);
    CHECK(plastic_fill_mm > 0.); // plastic still fills what the fibre leaves
}

TEST_CASE("Fibre G-code writes the cut G-code verbatim and cuts the extended contact radius short of the cut distance", "[Fibreseek][FibreseekSlicing]")
{
    Print print;
    Model model;
    init_plate(print, model, seeker3_config());
    const std::string gcode = Test::gcode(print);

    const size_t routes = count(gcode, "; ORCA_CODEX_FIBER_ROUTE_START");
    REQUIRE(routes > 0);
    const size_t cuts = routes + 1; // and the priming line
    CHECK(count(gcode, "\n; Start to cut\nM2800\nM400\n;CUT DISTANCE 54.8\n") == cuts);
    // Marker lines only: the config block at the end still quotes the profile's cut G-code.
    CHECK(count(gcode, "\n;CUT DISTANCE ") == cuts);
    CHECK(count(gcode, "\nM1001 L") == cuts);
    CHECK(count(gcode, "\nG1 U55.000 ") == cuts);
    // The cut fires when 58 - 1.8 mm of path is left, as Rocket's does.
    const std::vector<double> paths = path_after_cuts(gcode);
    REQUIRE(paths.size() == cuts);
    for (const double mm : paths)
        CHECK(std::abs(mm - 56.2) < 0.05);
}

TEST_CASE("Fibre slicing stops with the setting's name when a cut or restart value is missing", "[Fibreseek][FibreseekSlicing]")
{
    DynamicPrintConfig config = composite_only_config();
    Print              print;
    Model              model;

    SECTION("no cut distance") {
        config.set_deserialize_strict("fiber_cut_distance", "0");
        init_plate(print, model, config);
        REQUIRE_THROWS_WITH(print.process(), ContainsSubstring("Fiber cut distance"));
    }
    SECTION("no restart length") {
        config.set_deserialize_strict("fiber_restart_length", "0");
        init_plate(print, model, config);
        REQUIRE_THROWS_WITH(Test::gcode(print), ContainsSubstring("Fiber restart length"));
    }
}

TEST_CASE("Composite-only slicing on a one-extruder printer stops with a clear error", "[Fibreseek][FibreseekSlicing]")
{
    // The writer prints plastic with T1 and fibre with T0, so one extruder can't run it.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "filament_type", "CFC" }, { "fiber_feed_factor", "0.8" } });
    set_composite_only(config);
    Print print;
    Model model;
    init_plate(print, model, config);
    REQUIRE_THROWS_WITH(print.process(), ContainsSubstring("needs a printer with two extruders"));
}

TEST_CASE("The idle tool waits at its own material's standby temperature", "[Fibreseek][FibreseekSlicing]")
{
    // 0 keeps the values the writer used before: 150 plastic, 180 composite.
    const bool set = GENERATE(true, false);
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict("fiber_nozzle_temperature_standby", set ? "120,150" : "0,0");
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);

    const size_t blocks = count(gcode, "T0 R ; switch extruder type to:FIBER");
    REQUIRE(blocks > 0);
    CHECK(count(gcode, set ? "\nM104 S120 T1\n" : "\nM104 S150 T1\n") == blocks);
    CHECK(count(gcode, set ? "\nM104 S150 T0\n" : "\nM104 S180 T0\n") == blocks);
}

TEST_CASE("Each composite tool change lifts Z 5 mm above its layer before the brush station", "[Fibreseek][FibreseekSlicing]")
{
    // A 6 mm printable height caps the lift above the 4 mm plate's upper fibre layers.
    const double printable_height = GENERATE(250., 6.);
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict("printable_height", printable_height > 10. ? "250" : "6");
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);

    // Per fibre layer: the change to fibre, the layer marker, the routes, the change back to plastic.
    static const std::regex layer_marker(R"(^; ORCA_CODEX_FIBER_LAYER layer=\d+ z=(\S+) )");
    std::vector<double> lifts, expected;
    bool in_change = false, lifted = false;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        std::smatch match;
        if (line == "; Start change extruder") {
            in_change = true;
            lifted = false;
        } else if (in_change && line.rfind("G0 Z", 0) == 0 && !lifted) {
            lifts.push_back(std::stod(line.substr(4)));
            lifted = true;
        } else if (in_change && line == "MOVE_TO_BRUSH_STATION") {
            CHECK(lifted);
            in_change = false;
        } else if (std::regex_search(line, match, layer_marker)) {
            const double z = std::min(std::stod(match[1].str()) + 5., printable_height);
            expected.insert(expected.end(), { z, z });
        }
    }
    REQUIRE(!expected.empty());
    REQUIRE(lifts.size() == expected.size());
    for (size_t i = 0; i < lifts.size(); ++i)
        CHECK(std::abs(lifts[i] - expected[i]) < 0.001);
    if (printable_height < 10.)
        CHECK(std::any_of(lifts.begin(), lifts.end(), [](double z) { return std::abs(z - 6.) < 0.001; }));
}

TEST_CASE("Objects on a layer share one change to the fibre tool and back", "[Fibreseek][FibreseekSlicing]")
{
    // Two plates of the same height, so every fibre layer has the routes of both.
    DynamicPrintConfig config = seeker3_config();
    Print print;
    Model model;
    Test::init_print({ TriangleMesh(its_make_cube(60., 40., 4.)), TriangleMesh(its_make_cube(60., 40., 4.)) }, print, model, config);
    const std::string gcode = Test::gcode(print);

    static const std::regex layer_marker(R"(^; ORCA_CODEX_FIBER_LAYER layer=\d+ z=(\S+) )");
    static const std::regex unretract(R"(^G1 V(\S+) F600 ; Extrude restart)");
    std::map<std::string, size_t> objects_per_height;
    std::vector<double> unretracts; // of the current block's routes
    double z = 0., layer_z = 0.;
    size_t blocks = 0, routes_in_block = 0;
    bool   after_retract = false, prime = false;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        std::smatch match;
        prime = prime ? line != "; ORCA_CODEX_FIBER_PRIME_END" : line == "; ORCA_CODEX_FIBER_PRIME_START";
        if (line.rfind("T0 R ;", 0) == 0) {
            ++blocks;
            routes_in_block = 0;
            unretracts.clear();
        } else if (std::regex_search(line, match, layer_marker)) {
            ++objects_per_height[match[1].str()];
            layer_z = std::stod(match[1].str());
        } else if (line.rfind("; ORCA_CODEX_FIBER_ROUTE_START", 0) == 0) {
            ++routes_in_block;
            after_retract = true;
        } else if (!prime && std::regex_search(line, match, unretract)) {
            unretracts.push_back(std::stod(match[1].str()));
        } else if (line.rfind("G0 ", 0) == 0 || line.rfind("G1 ", 0) == 0) {
            const std::string move = line.substr(0, line.find(';'));
            double x = 0.;
            axis_value(move, 'Z', z);
            // The travel to a route's start is 1 mm or more above the layer, also after another route.
            if (after_retract && axis_value(move, 'X', x)) {
                CHECK(z > layer_z + 0.999);
                after_retract = false;
            }
        } else if (line.rfind("T1 ;", 0) == 0 && routes_in_block > 0) {
            // Only the first route (or the priming line) after the tool change takes the tool-change unretraction.
            REQUIRE(unretracts.size() == routes_in_block);
            for (size_t i = 1; i < unretracts.size(); ++i)
                CHECK(std::abs(unretracts[i]) < 1e-9);
            routes_in_block = 0;
        }
    }
    REQUIRE(!objects_per_height.empty());
    for (const auto &[height, objects] : objects_per_height)
        CHECK(objects == 2);
    CHECK(blocks == objects_per_height.size());
    CHECK(count(gcode, "; continuous_fiber_layers = " + std::to_string(objects_per_height.size()) + "\n") == 1);
    CHECK(count(gcode, "; continuous_fiber_route_count = " + std::to_string(count(gcode, "; ORCA_CODEX_FIBER_ROUTE_START")) + "\n") == 1);
}

TEST_CASE("Avoid crossing walls keeps the fibre nozzle off the open windows of a part", "[Fibreseek][FibreseekSlicing]")
{
    // One or two 120 x 80 mm frames, each with two 40 x 50 mm windows 10 mm apart.
    const int objects = GENERATE(1, 2);
    // Every fibre travel between two routes, as the points it goes through, and the windows it may not cross.
    const auto slice = [objects](bool avoid, std::vector<std::vector<Vec3d>> &fiber_travels, ExPolygons &windows) {
        DynamicPrintConfig config = seeker3_config();
        // Random starts are the same in every slice, and put windows in the way.
        config.set_deserialize_strict({ { "reduce_crossing_wall", avoid ? "1" : "0" }, { "fiber_seam_position", "random" } });
        Print print;
        Model model;
        Test::init_print(std::vector<TriangleMesh>(objects, TriangleMesh(its_make_cube(120., 80., 4.))), print, model, config);
        for (ModelObject *object : model.objects)
            for (const float x : { 15.f, 65.f }) {
                TriangleMesh window(its_make_cube(40., 50., 10.));
                window.translate(x, 15.f, -3.f);
                object->add_volume(std::move(window), ModelVolumeType::NEGATIVE_VOLUME, false);
            }
        print.apply(model, config);
        const std::string gcode = Test::gcode(print);

        for (const PrintObject *object : print.objects())
            for (const ExPolygon &island : object->layers()[1]->lslices)
                for (Polygon hole : island.holes) {
                    hole.reverse();
                    hole.translate(object->instances().front().shift);
                    append(windows, offset_ex(hole, -float(scale_(0.1))));
                }
        REQUIRE(windows.size() == size_t(2 * objects));

        Vec3d              position = Vec3d::Zero();
        double             layer_z = 0.;
        std::vector<Vec3d> travel;
        std::istringstream stream(gcode);
        for (std::string line; std::getline(stream, line);) {
            if (line.rfind("; ORCA_CODEX_FIBER_LAYER", 0) == 0) {
                layer_z = std::stod(line.substr(line.find(" z=") + 3));
            } else if (line.rfind("; ORCA_CODEX_FIBER_ROUTE_END", 0) == 0) {
                travel = { position };
            } else if (line.rfind("M1001", 0) == 0) {
                if (!travel.empty())
                    fiber_travels.push_back(travel);
                travel.clear();
            } else if (line.rfind("T0 ", 0) == 0 || line.rfind("T1 ", 0) == 0) {
                travel.clear(); // the head comes from the brush station
            } else if (line.rfind("G0 ", 0) == 0 || line.rfind("G1 ", 0) == 0) {
                const std::string move = line.substr(0, line.find(';'));
                const bool moves_x = axis_value(move, 'X', position.x()), moves_y = axis_value(move, 'Y', position.y());
                axis_value(move, 'Z', position.z());
                if ((moves_x || moves_y) && !travel.empty()) {
                    travel.push_back(position);
                    CHECK(position.z() > layer_z + 0.999);
                }
            }
        }
    };

    std::vector<std::vector<Vec3d>> straight, around;
    ExPolygons                      windows, windows_on;
    slice(false, straight, windows);
    slice(true, around, windows_on);

    const auto crossings = [&windows](const std::vector<std::vector<Vec3d>> &travels) {
        size_t crossing = 0;
        for (const std::vector<Vec3d> &travel : travels) {
            Polyline path;
            for (const Vec3d &point : travel)
                path.append(Point::new_scale(point.x(), point.y()));
            crossing += !intersection_pl(Polylines{ path }, windows).empty();
        }
        return crossing;
    };
    // Off, each travel is one straight move, and some of them cross a window.
    REQUIRE(!straight.empty());
    CHECK(std::all_of(straight.begin(), straight.end(), [](const std::vector<Vec3d> &travel) { return travel.size() == 2; }));
    CHECK(crossings(straight) > 0);
    // On, they join the same points and none does.
    REQUIRE(around.size() == straight.size());
    for (size_t i = 0; i < around.size(); ++i) {
        CHECK((around[i].front() - straight[i].front()).norm() < 1e-6);
        CHECK((around[i].back() - straight[i].back()).norm() < 1e-6);
    }
    CHECK(crossings(around) == 0);
}

TEST_CASE("The plastic nozzle's fan returns to its layer's speed after a fibre block", "[Fibreseek][FibreseekSlicing]")
{
    // The change back to plastic runs that fan at full speed for the wipe.
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({
        { "fiber_plastic_extruder_has_fan", "1" },
        { "fiber_composite_extruder_has_fan", "1" },
        { "fiber_plastic_extruder_fan_index", "1" },
        { "fiber_composite_extruder_fan_index", "2" },
        { "close_fan_the_first_x_layers", "1,1" },
        { "reduce_fan_stop_start_freq", "1,1" },
        { "fan_min_speed", "40,60" },
        { "fan_max_speed", "40,60" },
    });
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);

    std::string fan, before_block;
    size_t      blocks = 0;
    bool        to_plastic = false;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line == "; Start change extruder" && !to_plastic && before_block.empty())
            before_block = fan;
        else if (line.rfind("T1 ;", 0) == 0 && !before_block.empty())
            to_plastic = true;
        else if (line.rfind("M106 P1 S", 0) == 0)
            fan = line.substr(9);
        else if (line == "; End change extruder" && to_plastic) {
            CHECK(std::stod(fan) == std::stod(before_block));
            CHECK(std::stod(fan) < 255.);
            ++blocks;
            to_plastic = false;
            before_block.clear();
        }
    }
    CHECK(blocks > 0);
    CHECK(blocks == count(gcode, "T0 R ; switch extruder type to:FIBER"));
    // No marker meant for the cooling buffer is left. The one per layer change always stays.
    CHECK(count(gcode, ";_") == count(gcode, ";_SET_FAN_SPEED_CHANGING_LAYER\n"));
}

TEST_CASE("A fibre job books its plastic to material 1, in the export and from the file", "[Fibreseek][FibreseekSlicing]")
{
    // The firmware's T1 is the plastic tool, which prints material 1, and T0 the fibre tool, which prints material 2.
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({ { "plastic_nozzle_diameter", "0.4" }, { "composite_nozzle_diameter", "0.7" } });
    Print print;
    Model model;
    init_plate(print, model, config);
    GCodeProcessorResult result;
    const std::string    gcode = Test::gcode(print, &result);
    ScopedTemporaryFile  file(".gcode");
    std::ofstream(file.string()) << gcode;
    GCodeProcessor processor;
    processor.process_file(file.string());
    for (const GCodeProcessorResult *read : std::initializer_list<const GCodeProcessorResult *>{ &result, &processor.get_result() }) {
        const std::map<size_t, double> &volumes = read->print_statistics.total_volumes_per_extruder;
        REQUIRE(volumes.count(0) == 1);
        CHECK(volumes.at(0) > 1000.);
        CHECK((volumes.count(1) == 0 || volumes.at(1) == 0.));
    }
}

TEST_CASE("Each route start unretracts the composite's retraction plus extra length", "[Fibreseek][FibreseekSlicing]")
{
    Print print;
    Model model;
    init_plate(print, model, seeker3_config());
    const std::string gcode = Test::gcode(print);

    const size_t blocks = count(gcode, "T0 R ; switch extruder type to:FIBER");
    const size_t routes = count(gcode, "; ORCA_CODEX_FIBER_ROUTE_START");
    REQUIRE(blocks > 0);
    REQUIRE(routes >= blocks);
    // 5 - 1 after each tool change (the priming line takes the first one), 1 - 1 between routes, at
    // 10 mm/s. The G-code export drops an F that repeats the one before.
    CHECK(count(gcode, "\nG1 V4.00000 F600 ; Extrude restart\nG4 P0\n") == blocks);
    CHECK(count(gcode, "\nG1 V0.00000 F600 ; Extrude restart\nG4 P0\n") == routes + 1 - blocks);
    // The travel retraction after every cut, topped up to the tool-change retraction before the change to plastic.
    CHECK(count(gcode, "\nG1 V-1 F600 ; Retract\n") + count(gcode, "\nG1 V-1 ; Retract\n") == routes + 1);
    CHECK(count(gcode, "\nG1 V-4 F600 ; Retract\n") + count(gcode, "\nG1 V-4 ; Retract\n") == blocks);
    // Every one of these stays a G1 move: none is left as a bare axis word.
    CHECK(count(gcode, "\n V") + count(gcode, "\n U") + count(gcode, "\n E") == 0);
}

TEST_CASE("Fibre route moves take P from the bead geometry, the priming line keeps its own", "[Fibreseek][FibreseekSlicing]")
{
    // 0.2 mm layers, 0.8 mm fibre line width, 0.25 mm fibre and 1.75 mm composite filament. With
    // Composite plastic multiplier 0.8, as Rocket: 0.8 x (0.8 x 0.2 - pi x 0.25^2 / 4) / (pi x 1.75^2 / 4)
    // = 0.03689. With only the legacy Fiber feed factor 0.8, P stays pi x 0.25^2 / 4 x 0.8 = 0.03927.
    const bool multiplier = GENERATE(true, false);
    DynamicPrintConfig config = composite_only_config();
    if (multiplier)
        config.set_deserialize_strict("fiber_composite_plastic_multiplier", "0,0.8");
    const std::string route_p = multiplier ? "0.03689" : "0.03927";
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);

    // V = U x P on every route move.
    static const std::regex fibre_move(R"(^G1 X\S+ Y\S+ V(\S+) U(\S+) P(\S+))");
    size_t moves = 0;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        std::smatch match;
        if (!std::regex_search(line, match, fibre_move))
            continue;
        ++moves;
        CHECK(match[3].str() == route_p);
        CHECK(std::abs(std::stod(match[1].str()) - std::stod(match[2].str()) * std::stod(route_p)) < 1e-5);
    }
    CHECK(moves > 0);
    // The priming line keeps the legacy model either way.
    const size_t prime = gcode.find("; ORCA_CODEX_FIBER_PRIME_START");
    REQUIRE(prime != std::string::npos);
    CHECK_THAT(gcode.substr(prime, gcode.find("; ORCA_CODEX_FIBER_PRIME_END") - prime), ContainsSubstring(" P0.03927 F"));
}

TEST_CASE("Fibre slicing needs a composite plastic multiplier or the legacy feed factor", "[Fibreseek][FibreseekSlicing]")
{
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({ { "fiber_feed_factor", "0,0" }, { "fiber_composite_plastic_multiplier", "0,0" } });
    Print print;
    Model model;
    init_plate(print, model, config);
    REQUIRE_THROWS_WITH(Test::gcode(print), ContainsSubstring("Composite plastic multiplier"));
}

TEST_CASE("M1001 L covers the restart and the fibre fed before the cut", "[Fibreseek][FibreseekSlicing]")
{
    // A 60 mm restart: the priming line feeds 60 + (90 - 56.2) = 93.8 mm before its cut.
    DynamicPrintConfig config = seeker3_config();
    config.set_deserialize_strict("fiber_restart_length", "60");
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);

    CHECK(count(gcode, "\nM1001 L94\n") == 1);
    // Every route: L at least the restart plus the U fed up to its cut.
    static const std::regex fed(R"( U(\S+) P)");
    double load = 0., fed_mm = 0.;
    size_t routes = 0;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        std::smatch match;
        if (line.rfind("M1001 L", 0) == 0) {
            load = std::stod(line.substr(7));
            fed_mm = 0.;
        } else if (std::regex_search(line, match, fed)) {
            fed_mm += std::stod(match[1].str());
        } else if (line == "M1002") {
            ++routes;
            CHECK(load + 1e-6 >= std::ceil(60. + fed_mm - 1e-3));
        }
    }
    CHECK(routes > 1);
}

TEST_CASE("Composite-only G-code lays one priming line, in front of the print, before the first route", "[Fibreseek][FibreseekSlicing]")
{
    // The test part sits around the origin: a bed reaching below Y 0 has room in front of it, the
    // default bed from Y 0 only behind it. The part widens after its first layer, from 20 to 40 mm
    // deep, before the first fibre layer: the line must clear the wide part, not the first layer.
    const bool room_in_front = GENERATE(true, false);
    DynamicPrintConfig config = seeker3_config();
    if (room_in_front)
        config.set_deserialize_strict("printable_area", "-100x-100,200x-100,200x200,-100x200");
    indexed_triangle_set part = its_make_cube(60., 20., 0.2);
    its_translate(part, Vec3f(0.f, 10.f, 0.f));
    indexed_triangle_set wide = its_make_cube(60., 40., 3.8);
    its_translate(wide, Vec3f(0.f, 0.f, 0.2f));
    its_merge(part, wide);
    Print print;
    Model model;
    Test::init_print({ TriangleMesh(part) }, print, model, config);
    const std::string gcode = Test::gcode(print);

    REQUIRE(count(gcode, "; ORCA_CODEX_FIBER_PRIME_START") == 1);
    const size_t prime = gcode.find("; ORCA_CODEX_FIBER_PRIME_START");
    const size_t prime_end = gcode.find("; ORCA_CODEX_FIBER_PRIME_END");
    CHECK(prime_end < gcode.find("; ORCA_CODEX_FIBER_ROUTE_START"));
    // It lifts back to the tool-change height before travelling to the first route.
    const std::string lift_after_prime = "; ORCA_CODEX_FIBER_PRIME_END\nG0 Z";
    CHECK(gcode.compare(prime_end, lift_after_prime.size(), lift_after_prime) == 0);

    // 2 mm in front of everything printed (behind it without room there), reached before coming down.
    static const std::regex approach(R"(\nG0 X(\S+) Y(\S+) F30000\nG0 Z1\.200 F600\n)");
    std::smatch match;
    const std::string block = gcode.substr(prime, prime_end - prime);
    REQUIRE(std::regex_search(block, match, approach));
    BoundingBoxf first_layer, printed;
    for (const Point &point : print.first_layer_convex_hull().points)
        first_layer.merge(print.translate_to_print_space(point));
    const PrintObject &object = *print.objects().front();
    for (const Point &corner : { object.bounding_box().min, object.bounding_box().max })
        printed.merge(print.translate_to_print_space(Point(corner + object.instances().front().shift)));
    REQUIRE(printed.max.y() - printed.min.y() > first_layer.max.y() - first_layer.min.y() + 15.);
    CHECK(std::abs(std::stod(match[1].str()) - 106.5) < 0.001);
    const double expected_y = room_in_front ? printed.min.y() - 2. : printed.max.y() + 2.;
    CHECK(std::abs(std::stod(match[2].str()) - expected_y) < 0.001);
}

TEST_CASE("The priming line must fit on the bed polygon, not just its bounding box", "[Fibreseek][FibreseekSlicing]")
{
    // A triangular bed whose bounding box holds the line in front of and behind the part, while the
    // bed itself holds neither: the line is skipped, with a warning.
    DynamicPrintConfig config = seeker3_config();
    config.set_deserialize_strict("printable_area", "-100x-100,200x-100,-100x200");
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);

    CHECK(count(gcode, "; ORCA_CODEX_FIBER_PRIME_START") == 0);
    CHECK(count(gcode, "; TINMANX1_FIBER_PRIME_SKIPPED") == 1);
    std::string warnings;
    for (const auto &warning : print.step_state_with_warnings(psGCodeExport).warnings)
        warnings += warning.message + "\n";
    CHECK_THAT(warnings, ContainsSubstring("fiber priming line"));
}

#ifndef _WIN32
TEST_CASE("A warning of the native fibre planner is a slicing warning of the G-code export", "[Fibreseek][FibreseekSlicing]")
{
    // A stand-in for the overlay mode's planner, run by /bin/sh so no Python is needed: it marks the
    // G-code ($2, after --in-gcode) as planned and reports a warning, as the real one does when the
    // priming line has no room.
    ScopedTemporaryFile script(".sh");
    std::ofstream(script.string()) << "echo '; STAND_IN_PLANNED' >> \"$2\"\n"
                                      "echo 'warning: no room for the fiber priming line' >&2\n";
    ScopedEnvVar planner("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER", "1");
    ScopedEnvVar planner_script("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER_SCRIPT", script.string());
    ScopedEnvVar python("ORCASLICER_CODEX_PYTHON", "/bin/sh");
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict("fiber_manufacturing_mode", "plastic_plus_fiber_overlay");
    Print print;
    Model model;
    init_plate(print, model, config);
    CHECK(count(Test::gcode(print), "; STAND_IN_PLANNED") == 1);

    // The export step ends after the planner, so the warning is stored with it, where the GUI and
    // the CLI read slicing warnings.
    CHECK(print.is_step_done(psGCodeExport));
    const auto warnings = print.step_state_with_warnings(psGCodeExport).warnings;
    CHECK(std::any_of(warnings.begin(), warnings.end(), [](const PrintStateBase::Warning &warning) {
        return warning.message == "no room for the fiber priming line" &&
               warning.message_id == PrintStateBase::SlicingContinuousFiberWarning &&
               warning.level == PrintStateBase::WarningLevel::NON_CRITICAL;
    }));

    // Exporting again, after the step is done, plans the new file once, outside the step, and the
    // planned G-code already at a path is kept as it is.
    ScopedTemporaryFile second(".gcode");
    const auto read = [](const std::string &path) {
        std::ifstream file(path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    };
    print.export_gcode(second.string(), nullptr);
    CHECK(count(read(second.string()), "; STAND_IN_PLANNED") == 1);
    print.export_gcode(second.string(), nullptr);
    CHECK(count(read(second.string()), "; STAND_IN_PLANNED") == 1);
    CHECK(print.is_step_done(psGCodeExport));
}

TEST_CASE("The print time and the plate check of an overlay job count the planned fibre", "[Fibreseek][FibreseekSlicing]")
{
    // A stand-in planner that adds an hour's wait and, off the plate, a move that extrudes.
    const bool off_plate = GENERATE(false, true);
    ScopedTemporaryFile script(".sh");
    std::ofstream(script.string()) << "awk '{ print } /^;TYPE:Outer wall/ && !done { print \"G4 S3600\"; "
                                   << (off_plate ? "print \"G1 X5000 Y5000 E5 F6000\"; " : "")
                                   << "done = 1 }' \"$2\" > \"$2.planned\" && mv \"$2.planned\" \"$2\"\n";
    ScopedEnvVar planner_script("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER_SCRIPT", script.string());
    ScopedEnvVar python("ORCASLICER_CODEX_PYTHON", "/bin/sh");
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({
        { "fiber_manufacturing_mode", "plastic_plus_fiber_overlay" },
        { "printable_area", "-100x-100,200x-100,200x200,-100x200" }, // the test part sits around the origin
    });
    const auto slice = [&config](const char *planned, GCodeProcessorResult &result) {
        ScopedEnvVar planner("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER", planned);
        Print print;
        Model model;
        init_plate(print, model, config);
        return Test::gcode(print, &result);
    };
    GCodeProcessorResult plastic, planned;
    slice("0", plastic);
    const std::string gcode = slice("1", planned);
    REQUIRE(count(gcode, "\nG4 S3600\n") == 1);

    const auto time = [](const GCodeProcessorResult &result) {
        return result.print_statistics.modes[size_t(PrintEstimatedStatistics::ETimeMode::Normal)].time;
    };
    CHECK(time(planned) > time(plastic) + 3599.);
    CHECK_THAT(gcode, ContainsSubstring("; estimated printing time (normal mode) = 1h"));
    CHECK(plastic.gcode_check_result.error_code == 0);
    CHECK((planned.gcode_check_result.error_code != 0) == off_plate);
    // What the first reading counted is not counted twice.
    CHECK(planned.print_statistics.total_filament_changes == plastic.print_statistics.total_filament_changes);
    CHECK(planned.print_statistics.total_travel_moves == plastic.print_statistics.total_travel_moves);
    CHECK(planned.print_statistics.total_seam_gap_distance == plastic.print_statistics.total_seam_gap_distance);
}

TEST_CASE("A failed overlay planner leaves no G-code behind", "[Fibreseek][FibreseekSlicing]")
{
    // The plastic alone would look like the whole job.
    ScopedTemporaryFile script(".sh");
    std::ofstream(script.string()) << "echo 'no fibre data' >&2\nexit 3\n";
    ScopedEnvVar planner("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER", "1");
    ScopedEnvVar planner_script("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER_SCRIPT", script.string());
    ScopedEnvVar python("ORCASLICER_CODEX_PYTHON", "/bin/sh");
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict("fiber_manufacturing_mode", "plastic_plus_fiber_overlay");
    Print print;
    Model model;
    init_plate(print, model, config);
    print.process();
    ScopedTemporaryFile file(".gcode");
    CHECK_THROWS_WITH(print.export_gcode(file.string(), nullptr), ContainsSubstring("no fibre data"));
    CHECK(!boost::filesystem::exists(file.string()));
    CHECK(!boost::filesystem::exists(file.string() + ".tmp"));
    CHECK(!print.is_step_done(psGCodeExport));
}

TEST_CASE("A plastic-only process on a fibre printer runs no fibre planner", "[Fibreseek][FibreseekSlicing]")
{
    // The stand-in planner above. The printer has Fiber enabled; the process has fibre perimeters
    // and infill off, and only a layup payload with bands still asks for fibre.
    ScopedTemporaryFile script(".sh");
    std::ofstream(script.string()) << "echo '; STAND_IN_PLANNED' >> \"$2\"\n";
    ScopedEnvVar planner("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER", "1");
    ScopedEnvVar planner_script("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER_SCRIPT", script.string());
    ScopedEnvVar python("ORCASLICER_CODEX_PYTHON", "/bin/sh");
    const auto [payload, planned] = GENERATE(table<std::string, bool>({
        { "", false },
        { "{}", false },
        { " [ ] ", false },
        { R"({"layup_bands":[{"from_layer":2,"perimeters":true}]})", true },
    }));
    CAPTURE(payload);
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({
        { "fiber_manufacturing_mode", "plastic_plus_fiber_overlay" },
        { "fiber_generate_perimeters", "0" },
        { "fiber_generate_infill", "0" },
    });
    config.set_key_value("fiber_reinforcement_payload", new ConfigOptionString(payload));
    REQUIRE(config.opt_bool("fiber_enabled"));
    Print print;
    Model model;
    init_plate(print, model, config);
    CHECK(count(Test::gcode(print), "; STAND_IN_PLANNED") == (planned ? 1 : 0));
}
#endif

TEST_CASE("A No fiber modifier keeps fibre out of its area and changes no plastic wall", "[Fibreseek][FibreseekSlicing]")
{
    // 80 of the bar's 200 mm: both the area and the rest are large enough for routes.
    const DynamicPrintConfig config = composite_only_config();
    const auto slice = [&config](Print &print, Model &model, bool exclude) {
        Test::init_print({ TriangleMesh(its_make_cube(200., 40., 4.)) }, print, model, config);
        add_no_fiber_modifier(model, 80.f, exclude);
        print.apply(model, config);
        print.process();
    };
    Print print, without;
    Model model, model_without;
    slice(print, model, true);
    slice(without, model_without, false);

    const auto walls_mm = [](const Layer &layer) {
        double length = 0.;
        for (const LayerRegion *layerm : layer.regions())
            length += total_length(layerm->perimeters.as_polylines());
        return length * SCALING_FACTOR;
    };
    size_t fibre_layers = 0;
    bool   filled_area  = false;
    const PrintObject &object = *print.objects().front();
    REQUIRE(object.layers().size() == without.objects().front()->layers().size());
    for (size_t i = 0; i < object.layers().size(); ++i) {
        const Layer &layer = *object.layers()[i];
        CHECK(std::abs(walls_mm(layer) - walls_mm(*without.objects().front()->layers()[i])) < 0.01);
        ExPolygons excluded, footprint;
        for (const LayerRegion *layerm : layer.regions()) {
            if (layerm->region().config().fiber_exclude) {
                CHECK(!layerm->has_fibreseek_routes());
                append(excluded, to_expolygons(layerm->slices.surfaces));
            }
            Polylines beads;
            for (const Fibreseek::WriterRoute &route : layerm->fibreseek_routes.routes)
                for (const Fibreseek::WriterRouteSegment &segment : route.planned_segments)
                    beads.push_back(segment.polyline);
            append(footprint, union_ex(offset(beads, float(scale_(0.35)))));
        }
        if (footprint.empty())
            continue;
        ++fibre_layers;
        REQUIRE(!excluded.empty());
        CHECK(area(intersection_ex(footprint, excluded)) < scale_(0.1) * scale_(0.1));
        // No plastic fill lies under the fibre, whichever region holds it, and the area is filled.
        Polylines fills;
        for (const LayerRegion *layerm : layer.regions())
            collect_fill_polylines(layerm->fills, fills);
        CHECK(total_length(intersection_pl(fills, offset_ex(footprint, -float(scale_(0.1))))) * SCALING_FACTOR < 1.);
        filled_area = filled_area || total_length(intersection_pl(fills, excluded)) * SCALING_FACTOR > 100.;
    }
    CHECK(fibre_layers > 0);
    CHECK(filled_area);

    // Turning it off plans the fibre again.
    model.objects.front()->volumes.back()->config.set_key_value("fiber_exclude", new ConfigOptionBool(false));
    print.apply(model, config);
    CHECK(!print.objects().front()->is_step_done(posInfill));
}

TEST_CASE("Fibre runs up to a No fiber area that has no plastic walls of its own", "[Fibreseek][FibreseekSlicing]")
{
    const bool               own_walls = GENERATE(false, true);
    const DynamicPrintConfig config    = composite_only_config();
    Print print;
    Model model;
    Test::init_print({ TriangleMesh(its_make_cube(200., 40., 4.)) }, print, model, config);
    ModelVolume *modifier = add_no_fiber_modifier(model, 80.f, true);
    if (own_walls)
        modifier->config.set_key_value("wall_loops", new ConfigOptionInt(config.opt_int("wall_loops") + 1));
    print.apply(model, config);
    print.process();

    size_t fibre_layers = 0;
    for (const Layer *layer : print.objects().front()->layers()) {
        ExPolygons excluded;
        Polylines  beads;
        for (const LayerRegion *layerm : layer->regions()) {
            if (layerm->region().config().fiber_exclude)
                append(excluded, to_expolygons(layerm->slices.surfaces));
            for (const Fibreseek::WriterRoute &route : layerm->fibreseek_routes.routes)
                for (const Fibreseek::WriterRouteSegment &segment : route.planned_segments)
                    beads.push_back(segment.polyline);
        }
        if (beads.empty())
            continue;
        ++fibre_layers;
        // Beads are 0.7 to 0.8 mm wide. Walls of its own keep the fibre two plastic loops further away.
        const bool beside = !intersection_pl(beads, offset_ex(excluded, float(scale_(0.45)))).empty();
        CHECK(beside == !own_walls);
    }
    CHECK(fibre_layers > 0);
}

TEST_CASE("Overlay G-code names the no-fibre areas for the planner, in printed coordinates", "[Fibreseek][FibreseekSlicing]")
{
    const bool overlay = GENERATE(true, false);
    ScopedEnvVar planner("ORCASLICER_CODEX_NATIVE_FIBER_PLANNER", "0"); // keep the G-code as the slicer wrote it
    DynamicPrintConfig config = composite_only_config();
    if (overlay)
        config.set_deserialize_strict("fiber_manufacturing_mode", "plastic_plus_fiber_overlay");
    Print print;
    Model model;
    init_plate(print, model, config);
    add_no_fiber_modifier(model, 10.f, true);
    print.apply(model, config);
    const std::string gcode = Test::gcode(print);
    CHECK(count(gcode, "; NO_FIBER_AREA ") == (overlay ? print.objects().front()->layers().size() : 0));
    if (!overlay)
        return;

    // The area is the 10 mm end of the plate that the modifier covers, where the walls are printed.
    const auto bounds = [&gcode](const std::string &line_start, const std::regex &point) {
        BoundingBoxf box;
        std::istringstream stream(gcode);
        for (std::string line; std::getline(stream, line);)
            if (line.rfind(line_start, 0) == 0)
                for (std::sregex_iterator it(line.begin(), line.end(), point); it != std::sregex_iterator(); ++it)
                    box.merge(Vec2d(std::stod((*it)[1].str()), std::stod((*it)[2].str())));
        return box;
    };
    const BoundingBoxf area  = bounds("; NO_FIBER_AREA ", std::regex(R"((-?[\d.]+),(-?[\d.]+))"));
    const BoundingBoxf plate = bounds("G1 X", std::regex(R"(^G1 X(-?[\d.]+) Y(-?[\d.]+) E)"));
    CHECK(std::abs(area.size().x() - 10.) < 0.1);
    CHECK(std::abs(area.size().y() - 40.) < 0.1);
    CHECK(std::abs(area.min.x() - plate.min.x()) < 0.5);
    CHECK(std::abs(area.min.y() - plate.min.y()) < 0.5);
}

TEST_CASE("Each fibre route runs at the start speed for exactly Fiber slow length", "[Fibreseek][FibreseekSlicing]")
{
    // 3 mm is shorter than the planner's 7 mm anchor, so the slow zone ends inside the Start phase.
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({ { "fiber_slow_length", "3" }, { "fiber_start_speed", "5" } });
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);

    // Fibre-feeding moves while the feed rate is 5 mm/s (F300; F is modal). U is the move's fibre.
    static const std::regex fibre_move(R"(^G1 X\S+ Y\S+ V\S+ U(\S+) P\S+)");
    static const std::regex feed_word(R"( F(\d+))");
    std::vector<double> slow_fibre_mm;
    double              feed = 0.;
    std::istringstream  stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line.rfind("; ORCA_CODEX_FIBER_ROUTE_START", 0) == 0)
            slow_fibre_mm.push_back(0.);
        if (line.rfind("G1 ", 0) != 0)
            continue;
        const std::string move = line.substr(0, line.find(';'));
        std::smatch       match;
        if (std::regex_search(move, match, feed_word))
            feed = std::stod(match[1].str());
        if (!slow_fibre_mm.empty() && feed == 300. && std::regex_search(move, match, fibre_move))
            slow_fibre_mm.back() += std::stod(match[1].str());
    }
    REQUIRE(!slow_fibre_mm.empty());
    for (const double mm : slow_fibre_mm)
        CHECK(std::abs(mm - 3.) < 0.01);
}

TEST_CASE("Fibre slows down on curves when a min speed is set", "[Fibreseek][FibreseekSlicing]")
{
    // The plate's wall loops have 12 mm corners at most, its infill has tight U-turns.
    struct Move { double x0, y0, x, y, speed; bool feeds_fibre; };
    struct Laid { std::vector<std::vector<Move>> routes; double fibre_mm { 0. }, matrix { 0. }; };
    const auto lay = [](const char *normal_min, const char *finish_min) {
        DynamicPrintConfig config = composite_only_config();
        config.set_deserialize_strict({
            { "fiber_min_radius", "12" }, { "fiber_slow_length", "0" }, { "fiber_normal_max_speed", "30" }, { "fiber_finish_max_speed", "10" },
            { "fiber_normal_min_speed", normal_min }, { "fiber_normal_min_limit_speed", "2" },
            { "fiber_finish_min_speed", finish_min }, { "fiber_finish_min_limit_speed", "2" },
        });
        Print print;
        Model model;
        init_plate(print, model, config);
        Laid   laid;
        double x = 0., y = 0., feed = 0.;
        bool   in_route = false;
        std::istringstream stream(Test::gcode(print));
        for (std::string line; std::getline(stream, line);) {
            if (line.rfind("; ORCA_CODEX_FIBER_ROUTE_START", 0) == 0) {
                laid.routes.emplace_back();
                in_route = true;
            } else if (line.rfind("; ORCA_CODEX_FIBER_ROUTE_END", 0) == 0)
                in_route = false;
            if (line.rfind("G0 ", 0) != 0 && line.rfind("G1 ", 0) != 0)
                continue;
            const std::string move = line.substr(0, line.find(';'));
            double nx = x, ny = y, u = 0., v = 0.;
            axis_value(move, 'F', feed);
            const bool to_x = axis_value(move, 'X', nx);
            const bool to_y = axis_value(move, 'Y', ny);
            const bool feeds_fibre = axis_value(move, 'U', u);
            if (in_route && (to_x || to_y) && axis_value(move, 'V', v) && v > 0.) {
                laid.routes.back().push_back({ x, y, nx, ny, feed / 60., feeds_fibre });
                laid.fibre_mm += u;
                laid.matrix += v;
            }
            x = nx;
            y = ny;
        }
        return laid;
    };

    const Laid even = lay("0", "0");
    REQUIRE(!even.routes.empty());
    for (const std::vector<Move> &route : even.routes)
        for (const Move &move : route)
            CHECK(std::abs(move.speed - (move.feeds_fibre ? 30. : 10.)) < 0.01);

    const Laid slowed = lay("5", "3");
    REQUIRE(slowed.routes.size() == even.routes.size());
    // The same fibre and plastic on the same path: only the speed changes.
    CHECK(std::abs(slowed.fibre_mm - even.fibre_mm) < 1e-4 * even.fibre_mm);
    CHECK(std::abs(slowed.matrix - even.matrix) < 1e-3 * even.matrix);
    bool slow_curve = false, full_straight = false, slow_tail = false;
    for (const std::vector<Move> &route : slowed.routes)
        for (size_t i = 0; i < route.size(); ++i) {
            const Move &move   = route[i];
            const double length = std::hypot(move.x - move.x0, move.y - move.y0);
            CHECK(move.speed >= 2. - 0.01);
            CHECK(move.speed <= (move.feeds_fibre ? 30. : 10.) + 0.01);
            if (length > 10. && move.feeds_fibre) {
                CHECK(std::abs(move.speed - 30.) < 0.01);
                full_straight = true;
            }
            // A move that turns 5 degrees or more within 1 mm is on a curve of 12 mm or less.
            if (i > 0 && length < 1.) {
                const Move &prev = route[i - 1];
                const double turn = std::abs(std::remainder(std::atan2(move.y - move.y0, move.x - move.x0) -
                                                            std::atan2(prev.y - prev.y0, prev.x - prev.x0), 2. * PI));
                if (turn > 5. * PI / 180. && length > 0.1) {
                    CHECK(move.speed < 15.);
                    slow_curve = slow_curve || (move.feeds_fibre && move.speed < 5.1);
                    slow_tail  = slow_tail || (!move.feeds_fibre && move.speed < 3.1);
                }
            }
        }
    CHECK(slow_curve);
    CHECK(full_straight);
    CHECK(slow_tail);
}

TEST_CASE("A fibre setting change redoes the infill only while composite-only fibre is on", "[Fibreseek][FibreseekSlicing]")
{
    const bool fibre_on = GENERATE(false, true);
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({ { "fiber_enabled", fibre_on ? "1" : "0" }, { "gcode_comments", "1" } }); // init_print sets gcode_comments
    Print print;
    Model model;
    init_plate(print, model, config);
    print.process();
    REQUIRE(print.objects().front()->is_step_done(posInfill));

    config.set_deserialize_strict("fiber_restart_length", "60");
    print.apply(model, config);
    CHECK(print.objects().front()->is_step_done(posInfill) == !fibre_on);
}

TEST_CASE("Seeker 3 plastic part cooling names the plastic nozzle's fan", "[Fibreseek][FibreseekSlicing]")
{
    // The Seeker 3's M106 without P runs the plastic (P1) and composite (P2) nozzle fans together, so the
    // plastic's part cooling, off on the first layer and 40% after it, must name P1.
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({
        { "fiber_plastic_extruder_has_fan", "1" },
        { "fiber_composite_extruder_has_fan", "1" },
        { "fiber_plastic_extruder_fan_index", "1" },
        { "fiber_composite_extruder_fan_index", "2" },
        { "close_fan_the_first_x_layers", "1,1" },
        { "reduce_fan_stop_start_freq", "1,1" },
        { "fan_min_speed", "40,40" },
        { "fan_max_speed", "40,40" },
    });
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);

    const std::string cooling_pwm = std::to_string(int(255.5 * 40 / 100.));
    CHECK(count(gcode, "\nM106 P1 S" + cooling_pwm) > 0);
    CHECK(count(gcode, "\nM106 P1 S0") > 0);
    CHECK(count(gcode, "\nM106 S") == 0);
    CHECK(count(gcode, "\nM107") == 0);
}

namespace {

// A plastic-only job on a two-tool FibreSeek printer: material 1 PCTG on the 0.4 mm plastic nozzle and,
// with two materials, the CFC composite loaded as material 2 but not printed. The process asks for no
// fibre, and Fiber enabled may be off, as in Tinman AI's job copies for the OG. printer names a shipped
// FibreSeek machine profile, layered over the common one it inherits; empty, the Seeker 3 composite
// printer as composite_only_config() sets it up.
DynamicPrintConfig plastic_only_config(const std::string &printer, unsigned int materials, bool fiber_enabled)
{
    const bool two = materials == 2;
    DynamicPrintConfig config = Test::multifilament_config(materials, {
        { "nozzle_diameter", "0.4,0.7" },
        { "printer_extruder_id", "1,2" },
        { "printer_extruder_variant", "Direct Drive Standard,Direct Drive Standard" },
        { "extruder_printable_height", "0,0" },
        { "single_extruder_multi_material", "0" },
        { "fiber_enabled", "1" },
        { "plastic_nozzle_diameter", "0.4" },
        { "composite_nozzle_diameter", "0.7" },
    });
    const std::vector<std::string> profiles = printer.empty() ? std::vector<std::string>{} :
                                                                std::vector<std::string>{ "FibreSeek machine common", printer };
    for (const std::string &profile : profiles) {
        const std::string path = std::string(PROFILES_DIR) + "/FibreSeek/machine/" + profile + ".json";
        DynamicPrintConfig                 machine;
        ConfigSubstitutionContext          substitutions{ForwardCompatibilitySubstitutionRule::Enable};
        std::map<std::string, std::string> key_values;
        std::string                        reason;
        machine.load_from_json(path, substitutions, false, key_values, reason);
        INFO("profile: " << path << " " << reason);
        REQUIRE(machine.has("machine_start_gcode"));
        config.apply(machine);
    }
    config.set_deserialize_strict({
        { "filament_type", two ? "PCTG;CFC" : "PCTG" },
        { "filament_self_index", two ? "1,2" : "1" },
        { "filament_map", two ? "1,2" : "1" },
        { "fiber_enabled", fiber_enabled ? "1" : "0" },
        { "fiber_manufacturing_mode", "plastic_plus_fiber_overlay" },
        { "fiber_generate_perimeters", "0" },
        { "fiber_generate_infill", "0" },
        { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.2" },
        { "skirt_loops", "0" },
        { "brim_type", "no_brim" },
        { "enable_prime_tower", "0" },
    });
    config.set_key_value("fiber_reinforcement_payload", new ConfigOptionString("{}"));
    Test::size_flush_to_nozzles(config);
    return config;
}

// Material 1's volume is all the processor counts: material 2 is loaded, not printed.
void check_only_material_1_used(const GCodeProcessorResult &result)
{
    const std::map<size_t, double> &volumes = result.print_statistics.total_volumes_per_extruder;
    CHECK(volumes.count(0) == 1);
    CHECK((volumes.count(0) == 1 && volumes.at(0) > 0.));
    for (const auto &[filament, volume] : volumes)
        CHECK((filament == 0 || volume == 0.));
}

// What the file runs between the last plastic tool select before the first layer and that layer: the lines
// that move Z or clean the nozzle.
std::vector<std::string> initial_plastic_cleaning(const std::string &gcode)
{
    std::vector<std::string> steps;
    std::istringstream       stream(gcode);
    for (std::string line; std::getline(stream, line) && line != ";LAYER_CHANGE";) {
        if (line == "T1 ; switch extruder type to:PLASTIC")
            steps.clear();
        else if (line.rfind("G0 Z", 0) == 0 || line.find("BRUSH_STATION") != std::string::npos || line == "CLEAN_NOZZLE")
            steps.push_back(line);
    }
    return steps;
}

const std::vector<std::string> cleaned_at_z10{ "G0 Z10 F900", "MOVE_TO_BRUSH_STATION", "CLEAN_NOZZLE", "MOVE_OUT_BRUSH_STATION" };

// The tool selected at the first move that extrudes is the plastic tool, by its managed command, and
// was waited for. No nozzle temperature leaves the tool to whichever is active, and none heats T0.
void check_plastic_tool_only(const std::string &gcode)
{
    static const std::regex extrusion(R"(^G[01] [^;]*E([0-9.]+))");
    static const std::regex temperature(R"(^M10[49] S(\d+))");
    std::string              tool_at_first_extrusion, first_extrusion;
    bool                     waited_for_plastic_tool = false;
    std::vector<std::string> heating_not_on_t1;
    size_t                   t0_selects = 0;
    std::istringstream       stream(gcode);
    for (std::string line, tool; std::getline(stream, line);) {
        const std::string code = line.substr(0, line.find(';'));
        std::smatch       match;
        if (code.rfind('T', 0) == 0) {
            tool = line;
            t0_selects += code.rfind("T0", 0) == 0;
        } else if (std::regex_search(code, match, temperature) && std::stoi(match[1].str()) > 0) {
            if (code.find(" T1") == std::string::npos)
                heating_not_on_t1.push_back(line);
            else if (code.rfind("M109", 0) == 0 && first_extrusion.empty())
                waited_for_plastic_tool = true;
        } else if (first_extrusion.empty() && std::regex_search(code, match, extrusion) && std::stod(match[1].str()) > 0.) {
            first_extrusion         = line;
            tool_at_first_extrusion = tool;
        }
    }
    INFO("first extrusion: " << first_extrusion);
    REQUIRE(!first_extrusion.empty());
    CHECK(tool_at_first_extrusion == "T1 ; switch extruder type to:PLASTIC");
    CHECK(waited_for_plastic_tool);
    CHECK(t0_selects == 0);
    for (const std::string &line : heating_not_on_t1)
        FAIL_CHECK("heats a tool other than T1: " << line);
}

} // namespace

TEST_CASE("A plastic-only job on a two-tool FibreSeek printer selects and heats only the plastic tool", "[Fibreseek][FibreseekSlicing]")
{
    // The FibreSeek firmware's T0 is the fibre tool and T1 the plastic tool. Orca's own commands would
    // select T0 for material 1, or no tool with one material, and heat the active tool, whichever it is.
    const std::string printer = GENERATE(as<std::string>{}, "", "FibreSeek Seeker 3 0.4+0.7 composite nozzle",
                                         "FibreSeek Seeker 3 0.6+0.7 composite nozzle", "FibreSeek Seeker 3 0.8+0.7 composite nozzle");
    const unsigned int materials     = GENERATE(1u, 2u);
    const bool         fiber_enabled = GENERATE(true, false);
    CAPTURE(printer, materials, fiber_enabled);
    if (!printer.empty() && !boost::filesystem::exists(std::string(PROFILES_DIR) + "/FibreSeek/machine/" + printer + ".json"))
        SKIP("shipped profile not present: " << printer); // CI test artifacts may omit the shipped profiles
    Print                print;
    Model                model;
    init_plate(print, model, plastic_only_config(printer, materials, fiber_enabled));
    GCodeProcessorResult result;
    const std::string    gcode = Test::gcode(print, &result);
    check_plastic_tool_only(gcode);
    // The printer cleans only the fibre nozzle before it runs the file.
    CHECK(initial_plastic_cleaning(gcode) == cleaned_at_z10);
    CHECK(count(gcode, "\nCLEAN_NOZZLE\n") == 1);

    // The processor reads that T1 as material 1, in the export and from the file.
    check_only_material_1_used(result);
    ScopedTemporaryFile file(".gcode");
    std::ofstream(file.string()) << gcode;
    GCodeProcessor processor;
    processor.process_file(file.string());
    check_only_material_1_used(processor.result());
}

TEST_CASE("A FibreSeek start G-code that heats the plastic tool itself keeps it selected and heated alone", "[Fibreseek][FibreseekSlicing]")
{
    // Tinman AI's start G-code for the OG selects T1 and waits for it; the writer then adds no wait of its own.
    DynamicPrintConfig config = plastic_only_config("", 1, false);
    config.set_deserialize_strict("machine_start_gcode",
                                  "T1 ; plastic nozzle\nM109 S{nozzle_temperature_initial_layer[0]} T1\nG92 E0\nG0 Z10 F900\n");
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);
    check_plastic_tool_only(gcode);
    CHECK(count(gcode, "\nM109 ") == 1);
    CHECK(initial_plastic_cleaning(gcode) == cleaned_at_z10);
}

TEST_CASE("A composite FibreSeek job cleans the plastic nozzle before its first layer", "[Fibreseek][FibreseekSlicing]")
{
    // The start G-code leaves the nozzle at the plate, and a 6 mm printable height caps the lift.
    const double       printable_height = GENERATE(250., 6.);
    DynamicPrintConfig config           = composite_only_config();
    config.set_deserialize_strict({
        { "machine_start_gcode", "G1 Z0.3 F900\n" },
        { "printable_height", printable_height > 10. ? "250" : "6" },
    });
    Print print;
    Model model;
    init_plate(print, model, config);
    std::vector<std::string> expected = cleaned_at_z10;
    if (printable_height < 10.)
        expected.front() = "G0 Z6 F900";
    CHECK(initial_plastic_cleaning(Test::gcode(print)) == expected);
}

namespace {

// The lines a FibreSeek printer reads its preheat temperatures from, as its firmware expects them.
std::string preflight_header(const std::string &mode, int t0, int t1, int bed, int chamber)
{
    return "; TINMAN_FIBRESEEK_PREFLIGHT_V1\n"
           "; Generated with Tinman; OEM metadata wire format only, not a Rocket slice\n"
           "; Metadata compatibility: FibreSeek Rocket Slicer v1.4 on Tinman export\n"
           "; PRINTING_MODE: " + mode + "\n"
           "; Preflight temperature: M109 S" + std::to_string(t0) + " T0\n"
           "; Preflight temperature: M109 S" + std::to_string(t1) + " T1\n"
           "; Preflight temperature: M190 S" + std::to_string(bed) + "\n"
           "; Preflight temperature: M141 S" + std::to_string(chamber) + "\n";
}

// The print summary, which is the file's last line.
nlohmann::json print_info(const std::string &gcode)
{
    const std::string tag = "\n; PRINTINFO: ";
    const size_t      at  = gcode.rfind(tag);
    REQUIRE(at != std::string::npos);
    CHECK(gcode.find('\n', at + 1) + 1 == gcode.size());
    return nlohmann::json::parse(gcode.substr(at + tag.size()));
}

// Where the file extrudes along X or Y, from its first layer on.
BoundingBoxf printed_area(const std::string &gcode)
{
    static const std::regex word(R"(([XYE])(-?[0-9.]+))");
    BoundingBoxf            area;
    Vec2d                   at = Vec2d::Zero();
    std::istringstream      stream(gcode);
    bool                    printing = false;
    for (std::string line; std::getline(stream, line);) {
        printing |= line == ";LAYER_CHANGE";
        if (line.rfind("G1 ", 0) != 0 && line.rfind("G0 ", 0) != 0)
            continue;
        const std::string code = line.substr(0, line.find(';'));
        Vec2d             to   = at;
        double            e    = 0.;
        for (std::sregex_iterator it(code.begin(), code.end(), word), end; it != end; ++it)
            ((*it)[1] == "X" ? to.x() : (*it)[1] == "Y" ? to.y() : e) = std::stod((*it)[2]);
        if (printing && e > 0. && to != at) {
            area.merge(at);
            area.merge(to);
        }
        at = to;
    }
    return area;
}

} // namespace

TEST_CASE("A plastic-only FibreSeek job tells the printer not to preheat the fibre nozzle", "[Fibreseek][FibreseekSlicing]")
{
    // The printer heats and primes both nozzles from the file's header before it runs the file. Without one it
    // takes the first nozzle temperature it finds for T0, the fibre tool.
    const unsigned int materials = GENERATE(1u, 2u);
    const bool         chamber   = GENERATE(false, true);
    const double       plate_x   = GENERATE(0., 400.);
    CAPTURE(materials, chamber, plate_x);
    DynamicPrintConfig config = plastic_only_config("", materials, true);
    const bool         two    = materials == 2;
    config.set_deserialize_strict({
        { "nozzle_temperature_initial_layer", two ? "261,274" : "261" },
        { "nozzle_temperature", two ? "259,272" : "259" },
        { "curr_bed_type", "High Temp Plate" },
        { "hot_plate_temp_initial_layer", two ? "83,71" : "83" },
        { "hot_plate_temp", two ? "83,71" : "83" },
        { "support_chamber_temp_control", "1" },
        { "activate_chamber_temp_control", chamber ? (two ? "1,1" : "1") : (two ? "0,0" : "0") },
        { "chamber_temperature", two ? "45,45" : "45" },
        // Priming in the start G-code is no part of the printed area.
        { "machine_start_gcode", "G1 X95 Y95 E5 F900\n" },
    });
    Print print;
    Model model;
    init_plate(print, model, config);
    print.set_plate_origin({ plate_x, 0., 0. });
    GCodeProcessorResult result;
    const std::string    gcode  = Test::gcode(print, &result);
    const std::string    header = preflight_header("Plastic Only", 0, 261, 83, chamber ? 45 : 0);
    CHECK(gcode.substr(0, header.size()) == header);
    CHECK(count(gcode, "; Preflight temperature: ") == 4);
    // The printer reads one slicer's lines. Tinman names itself in its own.
    CHECK_THAT(gcode, ContainsSubstring("\n; generated by Tinman "));
    CHECK(count(gcode, "; generated by OrcaSlicer ") == 0);

    const nlohmann::json info = print_info(gcode);
    INFO(info.dump());
    const float time = result.print_statistics.modes[size_t(PrintEstimatedStatistics::ETimeMode::Normal)].time;
    CHECK(info["time"] == int(std::round(time)));
    CHECK(info["model_info"]["total_layers"] == 20);
    CHECK(info["model_info"]["total_height"] == 4.);
    CHECK(info["model_info"]["macro_layer_height"] == 0.2);
    CHECK(info["extruders"]["0"]["nozzle_diameter"] == 0.7);
    CHECK(info["extruders"]["0"]["p"]["length"] == 0.);
    CHECK(info["extruders"]["0"]["f"].is_null());
    CHECK(info["extruders"]["1"]["nozzle_diameter"] == 0.4);
    CHECK(info["extruders"]["1"]["p"]["name"] == "PCTG");
    CHECK(info["extruders"]["1"]["f"].is_null());
    const double volume = result.print_statistics.total_volumes_per_extruder.at(0);
    CHECK_THAT(info["extruders"]["1"]["p"]["length"].get<double>(),
               Catch::Matchers::WithinAbs(volume / (PI * 0.875 * 0.875) / 1000., 0.002));

    const BoundingBoxf area = printed_area(gcode);
    REQUIRE(area.defined);
    const nlohmann::json &low = info["model_info"]["boundingbox_min"], &high = info["model_info"]["boundingbox_max"];
    CHECK_THAT(low["X"].get<double>(), Catch::Matchers::WithinAbs(area.min.x(), 0.002));
    CHECK_THAT(low["Y"].get<double>(), Catch::Matchers::WithinAbs(area.min.y(), 0.002));
    CHECK_THAT(high["X"].get<double>(), Catch::Matchers::WithinAbs(area.max.x(), 0.002));
    CHECK_THAT(high["Y"].get<double>(), Catch::Matchers::WithinAbs(area.max.y(), 0.002));
    CHECK(low["Z"] == 0.);
    CHECK(high["Z"] == 4.);

    // Tinman still reads its own file: the settings, and the time and filament.
    ScopedTemporaryFile file(".gcode");
    std::ofstream(file.string()) << gcode;
    DynamicPrintConfig read;
    read.load_from_gcode_file(file.string(), ForwardCompatibilitySubstitutionRule::Disable);
    CHECK(read.opt_string("filament_type", 0u) == "PCTG");
    GCodeProcessor processor;
    processor.process_file(file.string());
    check_only_material_1_used(processor.result());
}

TEST_CASE("A pressure advance line test gives a FibreSeek printer the area it draws on", "[Fibreseek][FibreseekSlicing]")
{
    // The printer probes its bed mesh over this area. The test's object only stands in for the lines.
    const bool numbers = GENERATE(false, true);
    CAPTURE(numbers);
    Print print;
    Model model;
    init_plate(print, model, plastic_only_config("", 1, true));
    Calib_Params params;
    params.mode          = CalibMode::Calib_PA_Line;
    params.start         = 0.;
    params.end           = 0.02;
    params.step          = 0.002;
    params.print_numbers = numbers;
    print.set_calib_params(params);
    const std::string    gcode = Test::gcode(print);
    const nlohmann::json info  = print_info(gcode);
    INFO(info.dump());
    const BoundingBoxf area = printed_area(gcode);
    REQUIRE(area.defined);
    const nlohmann::json &low = info["model_info"]["boundingbox_min"], &high = info["model_info"]["boundingbox_max"];
    CHECK_THAT(low["X"].get<double>(), Catch::Matchers::WithinAbs(area.min.x(), 0.002));
    CHECK_THAT(low["Y"].get<double>(), Catch::Matchers::WithinAbs(area.min.y(), 0.002));
    CHECK_THAT(high["X"].get<double>(), Catch::Matchers::WithinAbs(area.max.x(), 0.002));
    CHECK_THAT(high["Y"].get<double>(), Catch::Matchers::WithinAbs(area.max.y(), 0.002));
    // One layer of lines, and the numbers on a second one.
    const double height = numbers ? 0.4 : 0.2;
    CHECK_THAT(high["Z"].get<double>(), Catch::Matchers::WithinAbs(height, 0.001));
    CHECK_THAT(info["model_info"]["total_height"].get<double>(), Catch::Matchers::WithinAbs(height, 0.001));
    CHECK(info["model_info"]["total_layers"] == (numbers ? 2 : 1));
}

TEST_CASE("A fibre job preheats each FibreSeek nozzle to its own temperature", "[Fibreseek][FibreseekSlicing]")
{
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({
        { "plastic_nozzle_diameter", "0.4" },
        { "composite_nozzle_diameter", "0.7" },
        { "nozzle_temperature_initial_layer", "261,274" },
        { "nozzle_temperature", "259,272" },
        { "fiber_nozzle_temperature_preheat", "0,271" },
        { "curr_bed_type", "High Temp Plate" },
        { "hot_plate_temp_initial_layer", "83,83" },
        { "hot_plate_temp", "83,83" },
        { "chamber_temperature", "0,0" },
        { "continuous_fiber_name", "Test strand" },
        { "continuous_fiber_linear_density", "66" },
        { "fiber_plastic_type", ";PETG" },
    });
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);
    // The marker stays the first line, for the tools that look for it there.
    const std::string start = "; ORCA_CODEX_NATIVE_FIBER_PLANNER_MERGED\n" + preflight_header("Plastic and Composite", 271, 261, 83, 0);
    CHECK(gcode.substr(0, start.size()) == start);
    CHECK(count(gcode, "; PRINTING_MODE: ") == 1);
    CHECK(count(gcode, "; generated by OrcaSlicer ") == 0);
    // The file's own commands ask for the same.
    CHECK(count(gcode, "\nM104 S271 T0\n") >= 1);
    CHECK(count(gcode, "\nM109 S261 T1\n") >= 1);

    const nlohmann::json info = print_info(gcode);
    INFO(info.dump());
    CHECK(info["extruders"]["0"]["f"]["name"] == "Test strand");
    const double strand_m = info["extruders"]["0"]["f"]["length"].get<double>();
    CHECK(strand_m > 0.);
    CHECK_THAT(info["extruders"]["0"]["f"]["weight"].get<double>(), Catch::Matchers::WithinAbs(strand_m * 0.066, 0.001));
    CHECK(info["extruders"]["1"]["p"]["name"] == "PCTG");
    CHECK(info["extruders"]["1"]["p"]["length"].get<double>() > 0.);
    // The composite's name has its plastic, as the printer's own name for it does.
    CHECK(info["extruders"]["0"]["p"]["name"] == "CFC PETG");
}

namespace {

// The file's pressure advance lines without their comments. The firmware is Klipper and has no M900.
std::vector<std::string> pressure_advance_lines(const std::string &gcode)
{
    CHECK(count(gcode, "\nM900") == 0);
    std::vector<std::string> lines;
    std::istringstream       stream(gcode);
    for (std::string line; std::getline(stream, line);)
        if (line.rfind("SET_PRESSURE_ADVANCE", 0) == 0)
            lines.push_back(line.substr(0, line.find(';')));
    return lines;
}

} // namespace

TEST_CASE("A plastic-only FibreSeek job sets the pressure advance and heats, whatever the flavor", "[Fibreseek][FibreseekSlicing]")
{
    // The profiles have Marlin's flavor. A user who knows that the printer runs Klipper may pick that one, for
    // which other printers' files leave the heating to a start macro.
    const std::string flavor  = GENERATE("marlin", "marlin2", "klipper");
    const std::string printer = GENERATE("", "FibreSeek Seeker 3 0.4+0.7 composite nozzle");
    // The filament's own name for the printer, or its Type as the printer spells it.
    const std::string name = flavor == "klipper" ? "Fiberon PET CF" : "";
    CAPTURE(flavor, printer);
    DynamicPrintConfig config = plastic_only_config(printer, 2, true);
    config.set_deserialize_strict({
        { "gcode_flavor", flavor },
        { "filament_type", "PET-CF;CFC" },
        { "filament_printer_type", "\"" + name + "\";\"\"" },
        { "enable_pressure_advance", "1,1" },
        { "pressure_advance", "0.031,0.02" },
        { "nozzle_temperature_initial_layer", "261,274" },
        { "nozzle_temperature", "261,274" },
        { "curr_bed_type", "High Temp Plate" },
        { "hot_plate_temp_initial_layer", "83,71" },
        { "hot_plate_temp", "83,71" },
    });
    Print print;
    Model model;
    init_plate(print, model, config);
    GCodeProcessorResult result;
    const std::string    gcode = Test::gcode(print, &result);
    check_plastic_tool_only(gcode);
    CHECK(pressure_advance_lines(gcode) == std::vector<std::string>{"SET_PRESSURE_ADVANCE ADVANCE=0.031"});
    // It goes to the active tool, so it follows the select of the plastic one and precedes the first layer.
    const size_t advance = gcode.find("\nSET_PRESSURE_ADVANCE "), layer = gcode.find("\n;LAYER_CHANGE");
    CHECK(gcode.find("\nT1 ; switch extruder type to:PLASTIC") < advance);
    CHECK(advance < layer);
    CHECK(gcode.find("\nM190 S83") < layer);
    CHECK(gcode.find("\nM109 S261 T1") < layer);
    // The preview shows it.
    for (const GCodeProcessorResult::MoveVertex &move : result.moves)
        if (move.type == EMoveType::Extrude && move.extrusion_role == erExternalPerimeter) {
            CHECK_THAT(move.pressure_advance, Catch::Matchers::WithinAbs(0.031, 1e-6));
            break;
        }
    CHECK(print_info(gcode)["extruders"]["1"]["p"]["name"] == (name.empty() ? "PET CF" : name));
}

TEST_CASE("A fibre job sets the plastic tool's pressure advance and leaves the fibre tool at 0", "[Fibreseek][FibreseekSlicing]")
{
    DynamicPrintConfig config = composite_only_config();
    config.set_deserialize_strict({
        { "plastic_nozzle_diameter", "0.4" },
        { "composite_nozzle_diameter", "0.7" },
        { "enable_pressure_advance", "1,1" },
        { "pressure_advance", "0.031,0.02" },
    });
    Print print;
    Model model;
    init_plate(print, model, config);
    const std::string gcode = Test::gcode(print);
    CHECK(pressure_advance_lines(gcode) ==
          std::vector<std::string>{"SET_PRESSURE_ADVANCE EXTRUDER=extruder ADVANCE=0", "SET_PRESSURE_ADVANCE ADVANCE=0.031"});
    CHECK(gcode.find("\nT1 ") < gcode.find("\nSET_PRESSURE_ADVANCE ADVANCE=0.031"));
}
