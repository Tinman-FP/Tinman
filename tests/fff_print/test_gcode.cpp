#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_tostring.hpp>
#include <boost/filesystem/operations.hpp>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/ModelArrange.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"

#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <initializer_list>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <ios>
#include <regex>
#include <set>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

using namespace Slic3r;

TEST_CASE("Kobra 2 layer-change templates do not emit numeric commands", "[GCode][Kobra2][Regression]")
{
    const char *template_key = GENERATE("before_layer_change_gcode", "layer_change_gcode");
    const std::string profile_path = std::string(PROFILES_DIR) + "/Anycubic/machine/Anycubic Kobra 2 0.4 nozzle.json";
    // CI test artifacts may omit the shipped profiles.
    if (!boost::filesystem::exists(profile_path))
        SKIP("shipped profile not present: " << profile_path);

    DynamicPrintConfig machine;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    std::map<std::string, std::string> metadata;
    std::string reason;
    machine.load_from_json(profile_path, substitutions, false, metadata, reason);
    INFO("profile: " << profile_path << "\nload reason: " << reason);
    REQUIRE(machine.has(template_key));
    REQUIRE_FALSE(machine.opt_string(template_key).empty());

    auto config = Test::multifilament_config(1, {
        {"gcode_flavor", "marlin"},
        {"layer_height", "0.2"},
        {"first_layer_height", "0.2"},
        {"use_relative_e_distances", "0"},
        {"machine_start_gcode", ""},
        {"machine_end_gcode", ""},
        {"before_layer_change_gcode", ""},
        {"layer_change_gcode", ""},
    });
    // Exercise each shipped template separately through a real G-code export.
    config.set_key_value(template_key, machine.option(template_key)->clone());
    const std::string gcode = Test::slice({Test::cube(1.)}, config);
    INFO("template: " << template_key);
    REQUIRE(gcode.find(";LAYER_CHANGE") != std::string::npos);

    GCodeReader reader;
    reader.parse_buffer(gcode, [](GCodeReader &, const GCodeReader::GCodeLine &line) {
        const auto command = line.cmd();
        if (!command.empty()) {
            INFO("executable line: " << line.raw());
            CHECK_FALSE(std::isdigit(static_cast<unsigned char>(command.front())));
        }
    });
}

TEST_CASE("Klipper object labels name each copy without the characters Klipper cannot parse", "[GCode]")
{
    const auto [name, label] = GENERATE(table<std::string, std::string>({
        {"my part (2)", "my_part_2"},
        {"(cube)", "cube"},
    }));
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", "klipper"}, {"exclude_object", "1"}});
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{Test::cube(20.)}, print, model, config, nullptr, false, 2);
    model.objects.front()->name = name;
    arrange_objects(model, BoundingBox{Point::new_scale(0., 0.), Point::new_scale(500., 500.)},
                    ArrangeParams{scaled(min_object_distance(config))});
    print.apply(model, config);

    const std::string gcode = Test::gcode(print);
    for (const char *copy : {"0", "1"}) {
        const std::string instance_label = label + "_id_0_copy_" + copy;
        INFO(instance_label);
        CHECK(gcode.find("EXCLUDE_OBJECT_DEFINE NAME=" + instance_label + " ") != std::string::npos);
        CHECK(gcode.find("EXCLUDE_OBJECT_START NAME=" + instance_label + "\n") != std::string::npos);
    }
}

// Prusa's Buddy firmware (Marlin 2 flavor) reads 95 characters of a command and stops the print on a longer line
// ("Gcode Cropped"). The PA pattern wrote Klipper's whole-bed EXCLUDE_OBJECT_DEFINE, 116 characters on the CORE One's
// bed, for every flavor.
TEST_CASE("The PA pattern defines its objects with the firmware's own commands", "[GCode][Calib][Regression]")
{
    const std::string flavor = GENERATE(as<std::string>{}, "klipper", "marlin2", "marlin", "reprapfirmware");
    CAPTURE(flavor);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", flavor}, {"exclude_object", "1"},
                                   {"printable_area", "0x0,250x0,250x220,0x220"}});
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{Test::cube(20.)}, print, model, config);
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.08;
    params.step  = 0.002;
    // The pattern is custom G-code at its layers, made from the handle object as Plater::_calib_pa_pattern_gen_gcode() does.
    CalibPressureAdvancePattern pattern(params, config, false, *model.objects.front(), Vec3d::Zero());
    model.plates_custom_gcodes[model.curr_plate_index] =
        pattern.generate_custom_gcodes(config, false, *model.objects.front(), Vec3d::Zero());
    print.apply(model, config);
    print.set_calib_params(params);
    const std::string gcode = Test::gcode(print);
    REQUIRE(gcode.find("; start pressure advance pattern for layer") != std::string::npos);

    if (flavor == "klipper") {
        CHECK(gcode.find("\nEXCLUDE_OBJECT_DEFINE NAME=Orca-PA-Calibration-Test CENTER=") != std::string::npos);
        return;
    }
    CHECK(gcode.find("EXCLUDE_OBJECT") == std::string::npos);
    CHECK(gcode.find("\nM486 S0") != std::string::npos);
    if (flavor == "reprapfirmware")
        return;
    std::string        too_long;
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);)
        if (line.substr(0, line.find(';')).size() > 95)
            too_long += line + "\n";
    INFO(too_long);
    CHECK(too_long.empty());
}

// The PA pattern's Klipper object and first-layer area were the whole bed less 25 mm, so a Qidi Plus 4's adaptive
// mesh touch-probed 81 points of its bed for a 13-minute pattern (2026-12-17 report). They are the area the pattern
// prints now.
TEST_CASE("The PA pattern's Klipper object is the area the pattern prints", "[GCode][Calib][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", "klipper"}, {"exclude_object", "1"}, {"use_relative_e_distances", "1"},
                                   {"printable_area", "0x0,305x0,305x305,0x305"},
                                   {"machine_start_gcode", "; AREA {first_layer_print_min[0]} {first_layer_print_min[1]} "
                                                           "{first_layer_print_max[0]} {first_layer_print_max[1]}"}});
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{Test::cube(5.)}, print, model, config);
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.04;
    params.end   = 0.072;
    params.step  = 0.004;
    // As Plater::_calib_pa_pattern() and _calib_pa_pattern_gen_gcode() leave the model.
    CalibPressureAdvancePattern pattern(params, config, false, *model.objects.front(), Vec3d::Zero());
    model.plates_custom_gcodes[model.curr_plate_index] =
        pattern.generate_custom_gcodes(config, false, *model.objects.front(), Vec3d::Zero());
    model.calib_pa_pattern = std::make_unique<CalibPressureAdvancePattern>(pattern);
    print.apply(model, config);
    print.set_calib_params(params);
    const std::string gcode = Test::gcode(print);

    // The outline's corners.
    const std::string define = "\nEXCLUDE_OBJECT_DEFINE NAME=Orca-PA-Calibration-Test CENTER=";
    const size_t      at     = gcode.find(define);
    REQUIRE(at != std::string::npos);
    std::string polygon = gcode.substr(gcode.find("POLYGON=", at) + 8, gcode.find('\n', at + 1) - gcode.find("POLYGON=", at) - 8);
    std::replace_if(polygon.begin(), polygon.end(), [](char c) { return c == '[' || c == ']' || c == ','; }, ' ');
    BoundingBoxf outline;
    std::istringstream corners(polygon);
    for (double x, y; corners >> x >> y;)
        outline.merge(Vec2d(x, y));
    REQUIRE(outline.defined);
    INFO("outline " << outline.min.transpose() << " to " << outline.max.transpose());

    // Every extrusion is inside it.
    size_t      extrusions = 0;
    std::string outside;
    GCodeReader reader;
    reader.apply_config(config);
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (! line.extruding(self) || line.dist_XY(self) <= 0.f)
            return;
        ++extrusions;
        for (const Vec2d point : {Vec2d(self.x(), self.y()), Vec2d(line.new_X(self), line.new_Y(self))})
            if (point.x() < outline.min.x() || point.x() > outline.max.x() || point.y() < outline.min.y() ||
                point.y() > outline.max.y())
                outside += line.raw() + "\n";
    });
    INFO(outside);
    CHECK(extrusions > 100);
    CHECK(outside.empty());
    // It is the pattern's area, far smaller than the bed less 25 mm.
    CHECK(outline.size().x() * outline.size().y() < 0.5 * 255. * 255.);

    // The first-layer area start G-code reads is the same box, before rounding out to whole millimetres.
    const size_t area_at = gcode.find("; AREA ");
    REQUIRE(area_at != std::string::npos);
    std::istringstream area(gcode.substr(area_at + 7, gcode.find('\n', area_at) - area_at - 7));
    double min_x = 0., min_y = 0., max_x = 0., max_y = 0.;
    REQUIRE(bool(area >> min_x >> min_y >> max_x >> max_y));
    CHECK(min_x >= outline.min.x());
    CHECK(min_y >= outline.min.y());
    CHECK(max_x <= outline.max.x());
    CHECK(max_y <= outline.max.y());
    CHECK(min_x < outline.min.x() + 1.);
    CHECK(max_y > outline.max.y() - 1.);
}

TEST_CASE("A long object name is shortened to a Marlin command Buddy reads whole", "[GCode][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", "marlin2"}, {"exclude_object", "1"}});
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{Test::cube(20.)}, print, model, config);
    // "M486 A" leaves 89 bytes for the name; the 89th and 90th are a two-byte "é", which is not cut in half.
    model.objects.front()->name = std::string(88, 'a') + "\xC3\xA9" + "bbbb";
    print.apply(model, config);

    const std::string gcode = Test::gcode(print);
    CHECK(gcode.find("\nM486 A" + std::string(88, 'a') + "\n") != std::string::npos);
}

// The outline written to EXCLUDE_OBJECT_DEFINE is simplified with exclude_object_tolerance. A larger value must
// leave fewer points, which keeps the exclude-object array small on printers that stall while parsing it.
TEST_CASE("A larger exclude object tolerance writes fewer outline points", "[GCode]")
{
    const auto slice_with_tolerance = [](const std::string &tolerance) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({{"gcode_flavor", "klipper"}, {"exclude_object", "1"},
                                       {"exclude_object_tolerance", tolerance}});
        // Default facet angle (2 degrees): 180 hull points, well inside either tolerance.
        return Test::slice({make_cylinder(20., 5.)}, config);
    };
    // Points of the POLYGON=[[x,y],...] on the first EXCLUDE_OBJECT_DEFINE line.
    const auto polygon_points = [](const std::string &gcode) {
        const size_t define = gcode.find("EXCLUDE_OBJECT_DEFINE");
        REQUIRE(define != std::string::npos);
        const size_t begin = gcode.find("POLYGON=", define);
        REQUIRE(begin != std::string::npos);
        const std::string polygon = gcode.substr(begin, gcode.find('\n', begin) - begin);
        size_t points = 1;
        for (size_t pos = polygon.find("],["); pos != std::string::npos; pos = polygon.find("],[", pos + 1))
            ++points;
        return points;
    };

    const size_t fine   = polygon_points(slice_with_tolerance("0.1"));
    const size_t coarse = polygon_points(slice_with_tolerance("0.4"));
    INFO("points at 0.1 mm: " << fine << ", at 0.4 mm: " << coarse);
    CHECK(coarse >= 4);
    CHECK(coarse < fine);
}

// Existing profiles must keep writing the outlines they wrote when the tolerance was a constant 0.1 mm.
TEST_CASE("The exclude object tolerance defaults to the former fixed 0.1 mm", "[GCode]")
{
    CHECK_THAT(DynamicPrintConfig::full_print_config().opt_float("exclude_object_tolerance"),
               Catch::Matchers::WithinAbs(0.1, 1e-9));
}

TEST_CASE("The filament flow ratio scales the extruded length once", "[GCode]")
{
    // Retraction off, so every positive relative E move is extrusion and scales with the ratio.
    auto extruded_length = [](double flow_ratio) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({ { "use_relative_e_distances", "1" }, { "retraction_length", "0" }, { "wipe", "0" } });
        config.set_key_value("filament_flow_ratio", new ConfigOptionFloatsNullable{ flow_ratio });
        double total = 0.;
        GCodeReader reader;
        reader.parse_buffer(Test::slice({ Test::cube(20) }, config),
                            [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
                                if ((line.cmd_is("G1") || line.cmd_is("G2") || line.cmd_is("G3")) && line.has_e() && line.e() > 0.f)
                                    total += line.e();
                            });
        return total;
    };

    const double full = extruded_length(1.);
    REQUIRE(full > 0.);
    CHECK_THAT(extruded_length(0.9) / full, Catch::Matchers::WithinRel(0.9, 1e-3));
}

// The filament option is hidden when the printer lacks chamber control, but it keeps its stored value,
// so the printer option has to gate the chamber commands on its own.
TEST_CASE("Chamber temperature commands are written only when the printer supports chamber control", "[GCode]")
{
    const bool printer_supports = GENERATE(false, true);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "support_chamber_temp_control", printer_supports ? "1" : "0" },
                                    { "activate_chamber_temp_control", "1" },
                                    { "chamber_temperature", "50" },
                                    { "machine_start_gcode", "" },
                                    { "machine_end_gcode", "" } });
    const std::string gcode = Test::slice({ Test::cube(20) }, config);

    DYNAMIC_SECTION("printer supports chamber control: " << printer_supports) {
        CHECK((gcode.find("M191 S50") != std::string::npos) == printer_supports);
        CHECK((gcode.find("M141 S0") != std::string::npos) == printer_supports);
    }
}

// Firmwares read the compatibility header lines (Anycubic's GoKlipper heats the bed with
// first_layer_bed_temperature), so they must describe the filament the plate prints, not filament 1.
TEST_CASE("The G-code header names the first layer temperatures of the filament the plate prints", "[GCode]")
{
    const std::string formula = GENERATE("by_first_filament", "by_highest_temp");
    DYNAMIC_SECTION("bed_temperature_formula " << formula) {
        // Filament 1: bed 60, nozzle 200. Filament 2: bed 100, nozzle 250. Everything prints with filament 2.
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"bed_temperature_formula", formula},
            // Authored 1..n as PresetBundle writes it; the all-1s default collapses every per-filament value
            // to filament 1.
            {"filament_self_index", "1,2"},
            {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
            {"enable_prime_tower", 0},
            {"nozzle_temperature_initial_layer", "200,250"},
            {"nozzle_temperature", "200,250"},
            {"supertack_plate_temp_initial_layer", "60,100"},
            {"cool_plate_temp_initial_layer", "60,100"},
            {"textured_cool_plate_temp_initial_layer", "60,100"},
            {"eng_plate_temp_initial_layer", "60,100"},
            {"hot_plate_temp_initial_layer", "60,100"},
            {"textured_plate_temp_initial_layer", "60,100"},
            {"sparse_infill_filament_id", 2},
            {"internal_solid_filament_id", 2},
            {"top_surface_filament_id", 2},
            {"bottom_surface_filament_id", 2},
            {"outer_wall_filament_id", 2},
            {"inner_wall_filament_id", 2},
            {"skirt_loops", 0},
            {"brim_type", "no_brim"},
        });
        const std::string gcode = Test::slice({Test::cube(20)}, config);

        const auto header_value = [&gcode](const std::string& key) {
            const std::string token = "; " + key + " = ";
            const size_t pos = gcode.find(token);
            REQUIRE(pos != std::string::npos);
            return std::stoi(gcode.substr(pos + token.size()));
        };
        CHECK(header_value("first_layer_bed_temperature") == 100);
        CHECK(header_value("first_layer_temperature") == 250);
    }
}

// Tinman: a K2 Plus showed "167 hours" for an 11-hour rest of a print (2026-12-30). Its Moonraker looks for one of the
// names below in the file's first 512 KB, and without one reads no print time.
TEST_CASE("The G-code header is recognized by the Moonraker on Creality printers", "[GCode][Regression]")
{
    const std::string host_type = GENERATE("crealityprint", "octoprint", "moonraker");
    CAPTURE(host_type);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "host_type", host_type } });
    const std::string gcode  = Test::slice({ Test::cube(20) }, config);
    const std::string header = gcode.substr(0, gcode.find("; HEADER_BLOCK_END"));
    INFO(header);
    REQUIRE(header.size() < gcode.size());

    bool recognized = false;
    for (const char *name : { "PrusaSlicer\\s(.*)\\son", "SuperSlicer\\s(.*)\\son", "SliCR-3D\\s(.*)\\son", "BambuStudio[^ ]*\\s(.*)\\n", "A3dp-Slicer\\s(.*)\\son" })
        recognized |= std::regex_search(header, std::regex(name));
    CHECK(recognized == (host_type == "crealityprint"));

    // The real generator stays first, and there is one print time to read at each end of the file.
    CHECK(header.find("; generated by Tinman ") == header.find("; generated by "));
    CHECK(header.find("; generated by OrcaSlicer") != std::string::npos);
    CHECK(header.find("generated by BambuStudio") == std::string::npos);
    CHECK(header.find("; estimated printing time (normal mode) = ") != std::string::npos);
    CHECK(gcode.find("; estimated printing time (normal mode) = ", header.size()) != std::string::npos);
}

// Tinman: the K2's Moonraker takes the first number after "filament used [mm] =" as the print's whole length. It read 0
// for a print from slot 2 (2026-12-31).
TEST_CASE("The first filament length in the G-code is the whole print's for Creality printers", "[GCode][Regression]")
{
    const std::string host_type = GENERATE("crealityprint", "octoprint");
    CAPTURE(host_type);
    const DynamicPrintConfig config = Test::multifilament_config(2, {
        { "host_type", host_type },
        { "enable_prime_tower", 0 },
        { "sparse_infill_filament_id", 2 },
        { "internal_solid_filament_id", 2 },
        { "top_surface_filament_id", 2 },
        { "bottom_surface_filament_id", 2 },
        { "outer_wall_filament_id", 2 },
        { "inner_wall_filament_id", 2 },
    });
    Print print;
    Test::init_and_process_print({ Test::cube(20) }, print, config);
    const std::string gcode  = Test::gcode(print);
    const std::string footer = gcode.substr(gcode.find("; CONFIG_BLOCK_END"));
    INFO(footer);

    // The pattern of its metadata.py.
    std::smatch length;
    REQUIRE(std::regex_search(footer, length, std::regex("filament\\sused\\s\\[mm\\]\\s=\\s(\\d+\\.\\d*)")));
    const double total = print.print_statistics().total_used_filament;
    REQUIRE(total > 0.);
    CHECK_THAT(std::stod(length[1]), Catch::Matchers::WithinAbs(host_type == "crealityprint" ? total : 0., 0.006));
    // The lengths per filament stay as they were.
    CHECK(footer.find("\n; filament used [mm] = 0.00, ") != std::string::npos);
}

// Printing by object reassigns the initial filament to each object's first filament while it emits the objects, so
// the header must still name the filament the print starts with: the firmware heats the bed for the first object.
TEST_CASE("The G-code header names the first object's filament when printing by object", "[GCode]")
{
    // Filament 1: bed 60, nozzle 200. Filament 2: bed 100, nozzle 250. Object 1 prints with filament 2, object 2
    // with filament 1.
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"print_sequence", "by object"},
        {"bed_temperature_formula", "by_first_filament"},
        {"filament_self_index", "1,2"},
        {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"enable_prime_tower", 0},
        {"nozzle_temperature_initial_layer", "200,250"},
        {"nozzle_temperature", "200,250"},
        {"supertack_plate_temp_initial_layer", "60,100"},
        {"cool_plate_temp_initial_layer", "60,100"},
        {"textured_cool_plate_temp_initial_layer", "60,100"},
        {"eng_plate_temp_initial_layer", "60,100"},
        {"hot_plate_temp_initial_layer", "60,100"},
        {"textured_plate_temp_initial_layer", "60,100"},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    const std::string gcode = Test::slice_with_object_overrides({Test::cube(20), Test::cube(20)}, config,
                                                                {{{"extruder", "2"}}, {{"extruder", "1"}}});

    // Filament 2 starts and filament 1 follows, so the last object's filament differs from the first one's.
    const size_t first_t1 = gcode.find("\nT1");
    const size_t first_t0 = gcode.find("\nT0");
    REQUIRE(first_t1 != std::string::npos);
    REQUIRE(first_t0 != std::string::npos);
    REQUIRE(first_t1 < first_t0);

    const auto header_value = [&gcode](const std::string& key) {
        const std::string token = "; " + key + " = ";
        const size_t pos = gcode.find(token);
        REQUIRE(pos != std::string::npos);
        return std::stoi(gcode.substr(pos + token.size()));
    };
    CHECK(header_value("first_layer_bed_temperature") == 100);
    CHECK(header_value("first_layer_temperature") == 250);
}

// A filament that starts above the first layer, such as a support interface, never touches the bed. Heating the
// bed to its temperature would soften the filament the part stands on, so only first layer filaments count.
TEST_CASE("The highest temperature bed formula ignores filaments that start above the first layer", "[GCode]")
{
    // Filament 1: bed 65 on the first layer, 60 after it. Filament 2: bed 100. A 30 mm cap on a 10 mm tall stem prints
    // with filament 1 and is supported from the bed, the support with filament 1 and its interface under the cap
    // with filament 2.
    TriangleMesh mesh = make_cube(10, 10, 10);
    mesh.translate(10, 10, 0);
    TriangleMesh cap = make_cube(30, 30, 2);
    cap.translate(0, 0, 10);
    mesh.merge(cap);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"bed_temperature_formula", "by_highest_temp"},
        {"enable_prime_tower", 0},
        {"enable_support", 1},
        {"support_filament", 1},
        {"support_interface_filament", 2},
        {"supertack_plate_temp_initial_layer", "65,100"},
        {"cool_plate_temp_initial_layer", "65,100"},
        {"textured_cool_plate_temp_initial_layer", "65,100"},
        {"eng_plate_temp_initial_layer", "65,100"},
        {"hot_plate_temp_initial_layer", "65,100"},
        {"textured_plate_temp_initial_layer", "65,100"},
        {"supertack_plate_temp", "60,100"},
        {"cool_plate_temp", "60,100"},
        {"textured_cool_plate_temp", "60,100"},
        {"eng_plate_temp", "60,100"},
        {"hot_plate_temp", "60,100"},
        {"textured_plate_temp", "60,100"},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    const std::string gcode = Test::slice({mesh}, config);
    REQUIRE(gcode.find("\nT1") != std::string::npos);

    std::vector<int> bed_temps;
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);)
        if (line.rfind("M140 S", 0) == 0 || line.rfind("M190 S", 0) == 0)
            bed_temps.push_back(std::stoi(line.substr(6)));
    INFO("bed temperatures: " << Catch::Detail::stringify(bed_temps));
    REQUIRE_FALSE(bed_temps.empty());
    CHECK(bed_temps.front() == 65);
    CHECK(std::find(bed_temps.begin(), bed_temps.end(), 60) != bed_temps.end());
    CHECK(std::find(bed_temps.begin(), bed_temps.end(), 100) == bed_temps.end());
}

TEST_CASE("Object label comments number each object and copy with or without exclude object", "[GCode]")
{
    // repetier has no exclude-object commands, so set_object_info() writes nothing for it.
    // BBL printers write M624/M625 skip blocks whatever exclude_object is set to.
    const auto [flavor, exclude_object, bbl] = GENERATE(table<std::string, std::string, bool>({
        {"marlin2", "0", false},
        {"klipper", "0", false},
        {"klipper", "1", false},
        {"repetier", "1", false},
        {"marlin2", "0", true},
    }));
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", flavor}, {"exclude_object", exclude_object}, {"gcode_label_objects", "1"}});
    Print print;
    print.is_BBL_printer() = bbl;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{Test::cube(20.), Test::cube(20.)}, print, model, config, nullptr, false, 2);
    arrange_objects(model, BoundingBox{Point::new_scale(0., 0.), Point::new_scale(500., 500.)},
                    ArrangeParams{scaled(min_object_distance(config))});
    print.apply(model, config);

    const std::string gcode = Test::gcode(print);
    INFO(flavor << ", exclude_object " << exclude_object << ", BBL " << bbl);
    for (const char *label : {"id:0 copy 0", "id:0 copy 1", "id:1 copy 0", "id:1 copy 1"}) {
        INFO(label);
        CHECK(gcode.find("; printing object object.stl " + std::string(label) + "\n") != std::string::npos);
    }
    if (bbl)
        for (const PrintObject *object : print.objects())
            for (const PrintInstance &instance : object->instances()) {
                const std::string label_id = std::to_string(instance.model_instance->get_labeled_id());
                INFO("label id " << label_id);
                CHECK(gcode.find("; start printing object, unique label id: " + label_id + "\nM624 ") != std::string::npos);
                CHECK(gcode.find("; stop printing object, unique label id: " + label_id + "\nM625\n") != std::string::npos);
            }
}

TEST_CASE("Sparse infill only arc fitting emits arcs in the sparse infill alone", "[GCode]")
{
    const auto arcs_per_type = [](const char *arc_fitting) {
        // 360 facets keep the walls and the concentric infill within the resolution of a circle, so both fit arcs.
        const std::string gcode = Test::slice({ make_cylinder(25.0, 10.0, 2.0 * PI / 360.0) }, {
            { "enable_arc_fitting",    arc_fitting },
            { "sparse_infill_pattern", "concentric" },
            { "sparse_infill_density", "20%" },
            { "z_hop",                 "0" },
        });
        std::map<std::string, size_t> arcs;
        std::istringstream input(gcode);
        std::string line, type;
        while (std::getline(input, line)) {
            if (line.rfind(";TYPE:", 0) == 0)
                type = line.substr(6);
            else if (line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0)
                ++arcs[type];
        }
        return arcs;
    };

    CHECK(arcs_per_type("enabled").count("Outer wall") == 1);

    const std::map<std::string, size_t> sparse_only = arcs_per_type("sparse_infill");
    CHECK(sparse_only.count("Sparse infill") == 1);
    for (const auto &[type, count] : sparse_only) {
        INFO(type << ": " << count << " arcs");
        CHECK(type == "Sparse infill");
    }

    CHECK(arcs_per_type("disabled").empty());
}

// The highest feedrate, in mm/s, of the sparse infill each tool extrudes.
static std::map<int, double> max_sparse_infill_speed_per_tool(const std::string &gcode)
{
    std::map<int, double> speeds;
    int  tool      = 0;
    bool in_sparse = false;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string cmd(line.cmd());
        if (cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit((unsigned char) cmd[1]))
            tool = std::stoi(cmd.substr(1));
        else if (cmd.empty() && line.comment().substr(0, 5) == "TYPE:")
            in_sparse = line.comment().substr(5) == "Sparse infill";
        else if (in_sparse && line.extruding(self) && line.dist_XY(self) > 0)
            speeds[tool] = std::max(speeds[tool], line.new_F(self) / 60.);
    });
    return speeds;
}

// Slice a 20 mm cube with sparse infill at 100 mm/s and return its fastest sparse infill move, in mm/s.
static double max_sparse_infill_speed(const std::string &pattern, const char *max_volumetric, const char *infill_cap,
                                      const char *crossing_cap)
{
    const std::map<int, double> speeds = max_sparse_infill_speed_per_tool(Test::slice({ Test::cube(20) }, {
        { "sparse_infill_pattern",              pattern },
        { "sparse_infill_density",              "20%" },
        { "sparse_infill_speed",                "100" },
        { "filament_max_volumetric_speed",      max_volumetric },
        { "slow_down_for_layer_cooling",        "0" },
        { "filament_infill_max_speed",          infill_cap },
        { "filament_infill_max_crossing_speed", crossing_cap },
    }));
    REQUIRE(speeds.size() == 1);
    return speeds.begin()->second;
}

// filament_infill_max_speed caps patterns whose lines don't cross within a layer, and
// filament_infill_max_crossing_speed those that do; 0 leaves the infill at its own speed.
TEST_CASE("Filament infill speed caps follow whether the sparse infill pattern crosses itself", "[GCode]")
{
    auto [pattern, crossing] = GENERATE(table<std::string, bool>({
        {"rectilinear", false}, {"gyroid", false}, {"honeycomb", false}, {"lightning", false},
        {"grid", true}, {"triangles", true}, {"tri-hexagon", true}, {"cubic", true},
        {"quartercubic", true}, {"adaptivecubic", true},
    }));
    CAPTURE(pattern);
    using Catch::Matchers::WithinAbs;
    CHECK_THAT(max_sparse_infill_speed(pattern, "100", "0", "0"), WithinAbs(100., 0.1));
    CHECK_THAT(max_sparse_infill_speed(pattern, "100", "40", "0"), WithinAbs(crossing ? 100. : 40., 0.1));
    CHECK_THAT(max_sparse_infill_speed(pattern, "100", "0", "30"), WithinAbs(crossing ? 30. : 100., 0.1));
}

// The lower of the filament's volumetric limit and its infill cap wins.
TEST_CASE("Filament infill speed caps combine with the max volumetric speed", "[GCode]")
{
    using Catch::Matchers::WithinAbs;
    // 2 mm³/s holds this infill to about 24 mm/s.
    const double volumetric_limited = max_sparse_infill_speed("rectilinear", "2", "0", "0");
    CHECK(volumetric_limited < 30.);
    CHECK_THAT(max_sparse_infill_speed("rectilinear", "2", "40", "40"), WithinAbs(volumetric_limited, 0.1));
    CHECK_THAT(max_sparse_infill_speed("rectilinear", "2", "10", "10"), WithinAbs(10., 0.1));
}

// On a two-tool printer each filament keeps its own cap: capping one leaves the other's infill at full speed.
TEST_CASE("Filament infill speed caps apply to the filament printing the infill", "[GCode]")
{
    const int capped = GENERATE(1, 2);
    CAPTURE(capped);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"nozzle_diameter", "0.4,0.4"},
        {"printer_extruder_id", "1,2"},
        {"printer_extruder_variant", "Direct Drive Standard,Direct Drive Standard"},
        {"extruder_printable_height", "0,0"},
        {"filament_self_index", "1,2"},
        {"single_extruder_multi_material", 0},
        {"enable_prime_tower", 0},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        {"sparse_infill_pattern", "grid"},
        {"sparse_infill_density", "20%"},
        {"sparse_infill_speed", "100"},
        {"filament_max_volumetric_speed", "100"},
        {"slow_down_for_layer_cooling", "0"},
        {"filament_infill_max_crossing_speed", capped == 1 ? "30,0" : "0,30"},
    });
    Test::size_flush_to_nozzles(config);
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", 1}}, {{"extruder", 2}}};
    Test::init_print({Test::cube(20), Test::cube(20)}, print, model, config, &overrides);

    const std::map<int, double> speeds = max_sparse_infill_speed_per_tool(Test::gcode(print));
    REQUIRE(speeds.size() == 2);
    using Catch::Matchers::WithinAbs;
    CHECK_THAT(speeds.at(0), WithinAbs(capped == 1 ? 30. : 100., 0.1));
    CHECK_THAT(speeds.at(1), WithinAbs(capped == 2 ? 30. : 100., 0.1));
}

TEST_CASE("Exported moves use the decimal places selected by the G-code precision option, and supports use the standard ones", "[GCode]")
{
    const bool high_precision = GENERATE(false, true);
    CAPTURE(high_precision);
    // The pressure equalizer rewrites moves after the writer has formatted them.
    const std::string gcode = Test::slice({ Test::TestMesh::overhang }, {
        { "high_precision_gcode",                high_precision },
        { "max_volumetric_extrusion_rate_slope", 10 },
        { "enable_support",                      1 },
        { "use_relative_e_distances",            1 },
    });

    // Trailing zeros are not written, so the longest fraction per axis shows the precision in use.
    // Only the extrusions of a support are counted apart: its travels that change Z, and the travel to the object
    // path after it, keep the precision of the option.
    std::map<char, size_t> max_decimals;
    std::map<char, size_t> max_support_decimals;
    size_t support_extrusions = 0;
    bool in_support = false;
    std::istringstream input(gcode);
    std::string line;
    while (std::getline(input, line)) {
        if (line.rfind(";TYPE:", 0) == 0)
            in_support = line.rfind(";TYPE:Support", 0) == 0;
        if (line.rfind("G1 ", 0) != 0 && line.rfind("G2 ", 0) != 0 && line.rfind("G3 ", 0) != 0)
            continue;
        std::istringstream words(line.substr(0, line.find(';')));
        std::string word;
        words >> word;
        std::map<char, std::string> values;
        while (words >> word)
            values[word.front()] = word.substr(1);
        // With relative E distances, a positive E on an XY move is an extrusion.
        const bool extrusion = (values.count('X') || values.count('Y')) && values.count('E') && values['E'].front() != '-';
        const bool support_extrusion = in_support && extrusion;
        support_extrusions += support_extrusion;
        for (const auto &[axis, value] : values) {
            const size_t point = value.find('.');
            size_t &decimals = (support_extrusion ? max_support_decimals : max_decimals)[axis];
            decimals = std::max(decimals, point == std::string::npos ? size_t(0) : value.size() - point - 1);
        }
    }

    const size_t xyz_decimals = high_precision ? 4 : 3;
    const size_t e_decimals   = high_precision ? 6 : 5;
    CHECK(max_decimals['X'] == xyz_decimals);
    CHECK(max_decimals['Y'] == xyz_decimals);
    CHECK(max_decimals['Z'] <= xyz_decimals);
    CHECK(max_decimals['E'] == e_decimals);
    CHECK(max_decimals['F'] <= 3);
    // Supports are removed after printing, so they keep the standard precision.
    REQUIRE(support_extrusions > 0);
    CHECK(max_support_decimals['X'] == 3);
    CHECK(max_support_decimals['Y'] == 3);
    CHECK(max_support_decimals['E'] == 5);
}

TEST_CASE("An exported G-code's settings load back as the settings it was sliced with", "[GCode]")
{
    // Two filaments, so the config block carries the flush matrix already multiplied by flush_multiplier.
    const double file_multiplier = GENERATE(0.5, 0.);
    // The config block leaves prime_volume_mode out, so the receiver's choice has to survive the load.
    const PrimeVolumeMode mode = GENERATE(PrimeVolumeMode::pvmDefault, PrimeVolumeMode::pvmFast);
    CAPTURE(file_multiplier, int(mode));
    const DynamicPrintConfig config = Test::multifilament_config(2, {
        { "flush_multiplier", std::to_string(file_multiplier) },
        { "printable_area", "0x0,250x0,250x210,0x210" },
        { "printable_height", "180" },
    });
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{ Test::cube(20.) }, print, model, config, nullptr, false);
    ScopedTemporaryFile file(".gcode");
    {
        std::ofstream os(file.string(), std::ios::binary);
        os << Test::gcode(print);
        REQUIRE(os.good());
    }

    PresetBundle bundle;
    bundle.project_config.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode")->value = mode;
    const std::vector<double> fast_multiplier = bundle.project_config.option<ConfigOptionFloats>("flush_multiplier_fast")->values;
    ConfigSubstitutions substitutions;
    bundle.load_config_model(file.string(), bundle.config_from_gcode(file.string(), ForwardCompatibilitySubstitutionRule::Enable, substitutions));

    const DynamicPrintConfig &printer = bundle.printers.get_edited_preset().config;
    CHECK(printer.opt_serialize("printable_area") == config.opt_serialize("printable_area"));
    CHECK_THAT(printer.opt_float("printable_height"), Catch::Matchers::WithinAbs(180., 1e-6));
    // The multipliers stay with the project after the file is closed and scale every table the app recalculates,
    // so they are the file's own and, for Fast mode, which the block leaves out, the receiver's.
    const std::vector<double> &multiplier = bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values;
    const std::vector<double> &fast_after = bundle.project_config.option<ConfigOptionFloats>("flush_multiplier_fast")->values;
    REQUIRE(multiplier.size() == 1);
    REQUIRE(fast_multiplier.size() == 1);
    REQUIRE(fast_after.size() == 1);
    CHECK_THAT(multiplier[0], Catch::Matchers::WithinAbs(file_multiplier, 1e-9));
    CHECK_THAT(fast_after[0], Catch::Matchers::WithinAbs(fast_multiplier[0], 1e-9));
    // The purge between the two filaments is what the slice used: 280 at the file's multiplier.
    const std::vector<double> &matrix = bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values;
    REQUIRE(matrix.size() == 4);
    const double slicing_multiplier = mode == PrimeVolumeMode::pvmFast ? fast_after[0] : multiplier[0];
    CHECK_THAT(matrix[1] * slicing_multiplier, Catch::Matchers::WithinAbs(280. * file_multiplier, 1e-6));
    CHECK(bundle.project_config.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode")->value == mode);
}

TEST_CASE("Z hop follows the lift settings of the filament printing", "[GCode]")
{
    // One nozzle, two filaments. Filament 2 overrides one lift setting; filament 1 keeps the printer's default,
    // which lifts on every layer.
    auto [key, value] = GENERATE(table<std::string, std::string>({
        {"filament_retract_lift_above", "nil,1"},             // only lift Z above 1 mm
        {"filament_retract_lift_enforce", "nil,Bottom Only"}, // only lift on the first layer
    }));
    const int filament = GENERATE(1, 2);
    CAPTURE(key, filament);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        // each filament its own variant column, as in a real preset
        {"filament_self_index", "1,2"},
        {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"z_hop", "0.6"},
        {key, value},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"enable_prime_tower", 0},
    });
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides(2, {{"extruder", std::to_string(filament)}});
    // Two objects, so every layer travels between them with a retraction.
    Test::init_print({Test::cube(20), Test::cube(20)}, print, model, config, &overrides);

    // The heights of the layers with a move that lifts Z above the layer.
    std::set<double>   lift_layers;
    double             layer_z = 0.;
    std::istringstream lines(Test::gcode(print));
    std::string        line;
    const std::regex   z_word(R"(\bZ([-0-9.]+))");
    while (std::getline(lines, line)) {
        if (line.rfind(";Z:", 0) == 0) {
            layer_z = std::stod(line.substr(3));
            continue;
        }
        // Skip the start G-code, which lifts the nozzle before the first layer.
        if (layer_z <= 0. || (line.rfind("G1 ", 0) != 0 && line.rfind("G0 ", 0) != 0))
            continue;
        const std::string move = line.substr(0, line.find(';'));
        std::smatch       match;
        if (std::regex_search(move, match, z_word) && std::stod(match[1]) > layer_z + 0.3)
            lift_layers.insert(layer_z);
    }

    REQUIRE_FALSE(lift_layers.empty());
    const double first = *lift_layers.begin();
    const double last  = *lift_layers.rbegin();
    if (filament == 1) {
        CHECK(first < 0.2 + EPSILON);
        CHECK(last > 1.);
    } else if (key == "filament_retract_lift_above")
        CHECK(first > 1. - EPSILON);
    else
        CHECK(last < 0.2 + EPSILON);
}

namespace {
// An acceleration that no other move of the test print uses (bridges run at 50% of the outer wall's 500).
constexpr int short_acceleration = 275;

struct TravelAccelerations
{
    std::vector<std::pair<float, int>> travels; // XY length of each travel move, and the travel acceleration it runs at
    std::set<int> while_extruding;              // travel accelerations in force during extrusion moves
    float         print_time = 0.f;
};

// Slice a 20 mm cube with two walls. Each layer travels a short way from the inner wall to the outer wall.
TravelAccelerations slice_travel_accelerations(const std::string &flavor, const std::string &travel_acceleration,
                                               const std::string &short_travel)
{
    Print print;
    Model model;
    Test::init_print({Test::cube(20)}, print, model, {
        {"gcode_flavor", flavor},
        {"wall_loops", "2"},
        {"default_acceleration", "1000"},
        {"outer_wall_acceleration", "500"},
        {"travel_acceleration", travel_acceleration},
        {"machine_max_acceleration_extruding", "20000"},
        {"machine_max_acceleration_travel", "20000"},
        {"machine_max_acceleration_x", "20000"},
        {"machine_max_acceleration_y", "20000"},
        {"retraction_minimum_travel", "2"},
        {"short_travel_acceleration", short_travel},
    });
    GCodeProcessorResult result;
    const std::string    gcode = Test::gcode(print, &result);

    // Marlin 2 keeps a travel acceleration of its own (M204 T); Klipper has one acceleration for every move.
    TravelAccelerations out;
    int acceleration = 0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        float value;
        if (line.cmd_is("M204") && line.has_value('T', value))
            acceleration = int(value);
        else if (line.cmd_is("SET_VELOCITY_LIMIT")) {
            const size_t pos = line.raw().find(" ACCEL=");
            if (pos != std::string::npos)
                acceleration = std::stoi(line.raw().substr(pos + 7));
        } else if (line.extruding(self))
            out.while_extruding.insert(acceleration);
        else if (line.travel() && line.dist_XY(self) > 0.f)
            out.travels.emplace_back(line.dist_XY(self), acceleration);
    });
    out.print_time = result.print_statistics.modes[size_t(PrintEstimatedStatistics::ETimeMode::Normal)].time;
    return out;
}
} // namespace

// Ported from OrcaSlicer #17949. With lifts enforced on top surfaces only, nothing lifts before a top surface is
// printed. The role of the last fill decides it, and the first travel of the print comes before any fill, so that
// role must start empty rather than hold whatever was in memory. On glibc the test fills new memory with the byte of
// a top solid infill role, so a missing initial value always shows.
TEST_CASE("A lift enforced on top surfaces only never lifts before the first top surface", "[GCode][Regression]")
{
    DynamicPrintConfig config = Test::multifilament_config(1, {
        {"filament_retract_lift_enforce", "Top Only"},
        {"z_hop", "0.6"},
        {"retraction_length", "1"},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
    });
#if defined(__GLIBC__)
    mallopt(M_PERTURB, int(erTopSolidInfill) ^ 0xff);
#endif
    Print print;
    Model model;
    // Two objects, so the first layer travels between them with a retraction.
    Test::init_print({Test::cube(20), Test::cube(20)}, print, model, config);
    const std::string gcode = Test::gcode(print);
#if defined(__GLIBC__)
    mallopt(M_PERTURB, 0);
#endif

    double             layer_z = 0.;
    size_t             first_layer_lifts = 0;
    std::istringstream lines(gcode);
    std::string        line;
    const std::regex   z_word(R"(\bZ([-0-9.]+))");
    while (std::getline(lines, line)) {
        if (line.rfind(";Z:", 0) == 0) {
            layer_z = std::stod(line.substr(3));
            continue;
        }
        if (layer_z <= 0. || layer_z > 0.2 + EPSILON || (line.rfind("G1 ", 0) != 0 && line.rfind("G0 ", 0) != 0))
            continue;
        const std::string move = line.substr(0, line.find(';'));
        std::smatch       match;
        first_layer_lifts += std::regex_search(move, match, z_word) && std::stod(match[1]) > layer_z + 0.3;
    }
    CHECK(layer_z > 0.2); // the print has more than the first layer
    CHECK(first_layer_lifts == 0);
}

TEST_CASE("A short travel to an outer wall uses the short travel acceleration", "[GCode]")
{
    const std::string flavor = GENERATE("marlin2", "klipper");
    CAPTURE(flavor);
    const TravelAccelerations on  = slice_travel_accelerations(flavor, "3000", std::to_string(short_acceleration));
    const TravelAccelerations off = slice_travel_accelerations(flavor, "3000", "0");

    // Travels shorter than retraction_minimum_travel (2 mm) may run at the short travel acceleration; longer ones
    // keep the travel acceleration.
    size_t short_travels = 0, long_travels = 0;
    for (const auto &[length, acceleration] : on.travels) {
        CAPTURE(length);
        if (acceleration == short_acceleration) {
            ++short_travels;
            CHECK(length < 2.f);
        } else if (length >= 2.f && acceleration == 3000)
            ++long_travels;
    }
    CHECK(short_travels > 0);
    CHECK(long_travels > 0);
    // It is set back before the next extrusion, so moves that are not travels to an extrusion don't inherit it either.
    CHECK(on.while_extruding.count(short_acceleration) == 0);
    // The time estimate follows the lower acceleration.
    CHECK(on.print_time > off.print_time);

    // At 0 the option is off.
    CHECK(std::none_of(off.travels.begin(), off.travels.end(),
                       [](const auto &travel) { return travel.second == short_acceleration; }));
}

TEST_CASE("The short travel acceleration is not used without a travel acceleration", "[GCode]")
{
    // Nothing would set the travel acceleration back after a short travel.
    const std::string flavor = GENERATE("marlin2", "klipper");
    CAPTURE(flavor);
    const TravelAccelerations sliced = slice_travel_accelerations(flavor, "0", std::to_string(short_acceleration));
    REQUIRE_FALSE(sliced.travels.empty());
    CHECK(std::none_of(sliced.travels.begin(), sliced.travels.end(),
                       [](const auto &travel) { return travel.second == short_acceleration; }));
}

TEST_CASE("The travel to the next object keeps the height a filament change lifted to", "[GCode][Regression]")
{
    const int    cube_size         = 20;
    const double z_hop             = 0.4;
    const int    change_gcode_lift = GENERATE(3, 0);
    CAPTURE(change_gcode_lift);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        { "z_hop",                 z_hop },
        { "enable_prime_tower",    0 },
        { "print_sequence",        "by object" },
        { "skirt_loops",           0 },
        { "brim_type",             "no_brim" },
        { "change_filament_gcode", "G1 Z{max_layer_z + " + std::to_string(change_gcode_lift) + "} ; filament change lift" },
    });
    const std::string gcode = Test::slice_with_object_overrides({ Test::cube(cube_size), Test::cube(cube_size) }, config,
        { {}, { { "extruder", "2" } } });

    // Track the Z written between the last filament change and the first XY move after it.
    double z_before_travel = -1.;
    bool   travelled       = true;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (!line.cmd_is("G1"))
            return;
        if (line.comment().find("filament change lift") != std::string_view::npos) {
            z_before_travel = -1.;
            travelled       = false;
        } else if (!travelled) {
            if (line.has_x() || line.has_y())
                travelled = true;
            else if (line.has_z())
                z_before_travel = line.z();
        }
    });
    REQUIRE(travelled);
    CHECK(z_before_travel >= cube_size + std::max<double>(change_gcode_lift, z_hop) - EPSILON);
}

// A temperature tower re-targets the hotend at every layer. On a multi-tool printer that
// command has to name the tool printing the tower: a bare M104 goes to whichever tool the
// firmware considers active, which the first-layer M109 right before it already addresses by
// tool index. A single-tool printer keeps the bare form.
TEST_CASE("The temperature tower steps the temperature of the tool printing it", "[GCode][Calib]")
{
    const bool multi_tool = GENERATE(false, true);
    DYNAMIC_SECTION((multi_tool ? "two direct drive tools, the tower on the second one (filament 2 -> T1)" : "one tool")) {
        DynamicPrintConfig config = multi_tool ?
            Test::multifilament_config(2, {
                {"nozzle_diameter", "0.4,0.4"},
                {"printer_extruder_id", "1,2"},
                {"printer_extruder_variant", "Direct Drive Standard,Direct Drive Standard"},
                {"extruder_printable_height", "0,0"},
                {"filament_self_index", "1,2"},
                {"single_extruder_multi_material", 0},
                {"enable_prime_tower", 0},
                {"nozzle_temperature_initial_layer", "230,230"},
                {"nozzle_temperature", "230,230"},
            }) :
            DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({
            {"skirt_loops", 0},
            {"brim_type", "no_brim"},
            // Without the end G-code's heater-off M104 S0, every temperature command after the
            // first layer change is the tower's.
            {"machine_end_gcode", ""},
        });
        if (multi_tool)
            Test::size_flush_to_nozzles(config);

        const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", multi_tool ? 2 : 1}}};
        Print print;
        Model model;
        // A 20 mm cube at the default 0.2 mm layer height is 100 layers, more than ten per band.
        Test::init_print({Test::cube(20)}, print, model, config, &overrides);
        Calib_Params params;
        params.mode  = CalibMode::Calib_Temp_Tower;
        params.start = 230;
        params.end   = 190;
        params.step  = 5;
        print.set_calib_params(params);
        const std::string gcode = Test::gcode(print);

        const size_t layers_begin = gcode.find(";LAYER_CHANGE");
        REQUIRE(layers_begin != std::string::npos);
        const std::regex      temperature_command(R"(^M10[49] S(\d+)(?: T(\d+))?)");
        std::set<int>         temperatures;
        std::set<std::string> tools;
        std::istringstream    stream(gcode.substr(layers_begin));
        for (std::string line; std::getline(stream, line);) {
            std::smatch m;
            if (!std::regex_search(line, m, temperature_command))
                continue;
            temperatures.insert(std::stoi(m[1]));
            tools.insert(m[2].matched ? m[2].str() : "none");
        }
        // Every 5 degree band from the start to the end temperature, and nothing else.
        CHECK(temperatures == std::set<int>{190, 195, 200, 205, 210, 215, 220, 225, 230});
        CHECK(tools == std::set<std::string>{multi_tool ? "1" : "none"});
    }
}

// An extruding move of one layer: its feature (";TYPE:" tag), its ends, its feed rate and the acceleration set before it.
struct LayerMove
{
    std::string type;
    Vec2d       a, b;
    double      f;
    double      acceleration;
};

static std::vector<LayerMove> moves_at_z(const std::string &gcode, double z)
{
    std::vector<LayerMove> moves;
    std::string            type;
    float                  acceleration = 0.f;
    GCodeReader            parser;
    parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.raw().rfind(";TYPE:", 0) == 0)
            type = line.raw().substr(6);
        else if (line.cmd_is("M204"))
            line.has_value('S', acceleration);
        else if (line.extruding(self) && line.dist_XY(self) > EPSILON && std::abs(self.z() - z) < 0.01)
            moves.push_back({ type, Vec2d(self.x(), self.y()), Vec2d(line.new_X(self), line.new_Y(self)), line.new_F(self), acceleration });
    });
    return moves;
}

// The lowest X of the moves given: the left edge of the layer.
static double left_edge(const std::vector<LayerMove> &moves)
{
    double x = DBL_MAX;
    for (const LayerMove &move : moves)
        x = std::min({ x, move.a.x(), move.b.x() });
    return x;
}

TEST_CASE("Speed and acceleration over a support interface slow down only the object layer resting on it", "[GCode]")
{
    // A 30 x 20 mm shelf, 2 mm thick, on a 10 mm wide pedestal: the 20 mm it overhangs rest on support whose
    // top Z distance is 0, so the shelf's first layer, 10.0 to 10.2 mm, is printed directly on the support.
    TriangleMesh shelf = make_cube(30, 20, 2);
    shelf.translate(0, 0, 10);
    TriangleMesh mesh = make_cube(10, 20, 10.5);
    mesh.merge(shelf);
    const auto slice = [&mesh](const char *speed, const char *acceleration) {
        return Test::slice({ mesh }, {
            { "enable_support",                      1 },
            { "support_top_z_distance",              0 },
            { "layer_height",                        0.2 },
            { "initial_layer_print_height",          0.2 },
            { "filament_max_volumetric_speed",       "50" },
            { "slow_down_for_layer_cooling",         "0" },
            { "default_acceleration",                "1000" },
            { "over_support_interface_speed",        speed },
            { "over_support_interface_acceleration", acceleration },
        });
    };
    const auto object_moves = [](const std::string &gcode, double z) {
        std::vector<LayerMove> moves = moves_at_z(gcode, z);
        moves.erase(std::remove_if(moves.begin(), moves.end(), [](const LayerMove &m) { return m.type.find("Support") != std::string::npos; }),
                    moves.end());
        return moves;
    };
    const auto is_at = [](double value, double expected) { return std::abs(value - expected) < 0.5; };

    const std::string            limited = slice("7", "123");
    const std::vector<LayerMove> moves   = object_moves(limited, 10.2);
    REQUIRE(! moves.empty());
    // The support starts 10.35 mm right of the shelf's left edge (the pedestal and the XY distance), and a cut moves by
    // less than a line width when a short piece joins its neighbour.
    const double x0            = left_edge(moves);
    size_t       over_support  = 0;
    size_t       over_pedestal = 0;
    for (const LayerMove &move : moves) {
        INFO(move.type << " (" << move.a.transpose() << ") - (" << move.b.transpose() << ") F" << move.f << " accel " << move.acceleration);
        const double a = move.a.x() - x0;
        const double b = move.b.x() - x0;
        if (a + b > 2. * 11.) {
            ++ over_support;
            CHECK_THAT(move.f, Catch::Matchers::WithinAbs(7. * 60., 0.5));
            CHECK_THAT(move.acceleration, Catch::Matchers::WithinAbs(123., 0.5));
        } else if (std::max(a, b) < 9.5) {
            ++ over_pedestal;
            CHECK(move.f > 7. * 60. + 0.5);
            CHECK(move.acceleration > 123.5);
        }
    }
    CHECK(over_support > 0);
    CHECK(over_pedestal > 0);
    // The walls are limited as well as the bottom surface, which is one path across the edge of the support, cut there.
    CHECK(std::any_of(moves.begin(), moves.end(), [&](const LayerMove &m) { return m.type.find("wall") != std::string::npos && is_at(m.f, 7. * 60.); }));
    CHECK(std::any_of(moves.begin(), moves.end(), [&](const LayerMove &m) { return m.type == "Bottom surface" && is_at(m.f, 7. * 60.); }));
    CHECK(std::any_of(moves.begin(), moves.end(), [&](const LayerMove &m) { return m.type == "Bottom surface" && m.f > 7. * 60. + 0.5; }));

    // The layer above rests on the shelf, not on the support.
    for (const LayerMove &move : object_moves(limited, 10.4))
        CHECK(! is_at(move.f, 7. * 60.));

    // At 0 nothing is limited.
    for (const LayerMove &move : object_moves(slice("0", "0"), 10.2)) {
        CHECK(! is_at(move.f, 7. * 60.));
        CHECK(! is_at(move.acceleration, 123.));
    }
}

TEST_CASE("Speed over bridges slows down the internal solid infill printed directly above a bridge", "[GCode]")
{
    // A 50 x 10 mm deck, 3 mm thick, on two 15 mm wide pillars: it bridges the 20 mm between them from 5.0 to
    // 5.2 mm, and the internal solid infill from 5.2 to 5.4 mm lies on that bridge.
    TriangleMesh mesh   = make_cube(15, 10, 5.5);
    TriangleMesh pillar = make_cube(15, 10, 5.5);
    pillar.translate(35, 0, 0);
    TriangleMesh deck = make_cube(50, 10, 3);
    deck.translate(0, 0, 5);
    mesh.merge(pillar);
    mesh.merge(deck);
    const auto slice = [&mesh](const char *over_bridge_speed) {
        return Test::slice({ mesh }, {
            { "layer_height",                  0.2 },
            { "initial_layer_print_height",    0.2 },
            { "bottom_shell_layers",           3 },
            { "internal_solid_infill_speed",   "100" },
            { "filament_max_volumetric_speed", "50" },
            { "slow_down_for_layer_cooling",   "0" },
            { "over_bridge_speed",             over_bridge_speed },
        });
    };
    const auto is_at = [](const LayerMove &move, double f) { return std::abs(move.f - f) < 0.5; };

    // 9 mm/s, or 9% of the 100 mm/s internal solid infill speed.
    const std::string            limited = slice(GENERATE("9", "9%"));
    const std::vector<LayerMove> moves   = moves_at_z(limited, 5.4);
    REQUIRE(! moves.empty());
    const double x0          = left_edge(moves);
    size_t       over_bridge = 0;
    for (const LayerMove &move : moves) {
        INFO(move.type << " (" << move.a.transpose() << ") - (" << move.b.transpose() << ") F" << move.f);
        if (move.type != "Internal solid infill")
            CHECK(! is_at(move, 9. * 60.));
        else if (std::min(move.a.x(), move.b.x()) >= x0 + 18. && std::max(move.a.x(), move.b.x()) <= x0 + 32.) {
            ++ over_bridge;
            CHECK(is_at(move, 9. * 60.));
        }
    }
    CHECK(over_bridge > 0);

    // The layer above rests on solid infill, not on the bridge.
    for (const LayerMove &move : moves_at_z(limited, 5.6))
        CHECK(! is_at(move, 9. * 60.));

    // At 0 nothing is limited.
    for (const LayerMove &move : moves_at_z(slice("0"), 5.4))
        CHECK(! is_at(move, 9. * 60.));
}
