#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "test_utils.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Format/3mf.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/Zipper.hpp"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using nlohmann::json;

namespace {

// A PrusaSlicer 3.x project as its writer lays it out (PrusaSlicer 3.0.0-alpha15, Model3mf.cpp and PrusaFile.cpp):
// one unnamed object per mesh, one object per part naming its mesh, one object per PrusaSlicer object whose components
// carry the part matrices, and build items carrying the instance matrices. Ids follow in that order from 1.
struct Prusa3Project
{
    struct Mesh
    {
        indexed_triangle_set     its;
        std::vector<std::string> mmu; // legacy slic3rpe:mmu_segmentation per triangle
    };
    struct Part
    {
        size_t      mesh;
        std::string name;
    };
    struct Object
    {
        std::string                                 name;
        std::vector<std::pair<size_t, Transform3d>> parts;
    };
    std::vector<Mesh>                           meshes;
    std::vector<Part>                           parts;
    std::vector<Object>                         objects;
    std::vector<std::pair<size_t, Transform3d>> build;
    json                                        project = json::object();
    json                                        facets  = json::array();
    bool                                        with_project = true;

    int mesh_id(size_t i) const { return int(i) + 1; }
    int part_id(size_t i) const { return int(meshes.size() + i) + 1; }
    int object_id(size_t i) const { return int(meshes.size() + parts.size() + i) + 1; }

    static std::string matrix(const Transform3d &t)
    {
        std::ostringstream out;
        out.precision(17);
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 3; ++r)
                out << (c + r > 0 ? " " : "") << t(r, c);
        return out.str();
    }

    std::string model_xml() const
    {
        std::ostringstream xml;
        xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<model unit=\"millimeter\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" "
               "xmlns:slic3rpe=\"http://schemas.slic3r.org/3mf/2017/06\">\n"
               " <metadata name=\"Application\">PrusaSlicer-3.0.0-alpha15</metadata>\n <resources>\n";
        for (size_t i = 0; i < meshes.size(); ++i) {
            xml << "  <object id=\"" << mesh_id(i) << "\" >\n   <mesh>\n    <vertices>\n";
            for (const Vec3f &v : meshes[i].its.vertices)
                xml << "     <vertex x=\"" << v.x() << "\" y=\"" << v.y() << "\" z=\"" << v.z() << "\"/>\n";
            xml << "    </vertices>\n    <triangles>\n";
            for (size_t t = 0; t < meshes[i].its.indices.size(); ++t) {
                const Vec3i32 &f = meshes[i].its.indices[t];
                xml << "     <triangle v1=\"" << f[0] << "\" v2=\"" << f[1] << "\" v3=\"" << f[2] << "\"";
                if (t < meshes[i].mmu.size() && !meshes[i].mmu[t].empty())
                    xml << " slic3rpe:mmu_segmentation=\"" << meshes[i].mmu[t] << "\"";
                xml << "/>\n";
            }
            xml << "    </triangles>\n   </mesh>\n  </object>\n";
        }
        for (size_t i = 0; i < parts.size(); ++i)
            xml << "  <object id=\"" << part_id(i) << "\" name=\"" << parts[i].name << "\" >\n   <components>\n    <component objectid=\""
                << mesh_id(parts[i].mesh) << "\"/>\n   </components>\n  </object>\n";
        for (size_t i = 0; i < objects.size(); ++i) {
            xml << "  <object id=\"" << object_id(i) << "\" name=\"" << objects[i].name << "\" >\n   <components>\n";
            for (const auto &[part, transform] : objects[i].parts)
                xml << "    <component objectid=\"" << part_id(part) << "\" transform=\"" << matrix(transform) << "\"/>\n";
            xml << "   </components>\n  </object>\n";
        }
        xml << " </resources>\n <build>\n";
        for (const auto &[object, transform] : build)
            xml << "  <item objectid=\"" << object_id(object) << "\" transform=\"" << matrix(transform) << "\"/>\n";
        xml << " </build>\n</model>\n";
        return xml.str();
    }

    void write(const std::string &path) const
    {
        auto add = [](Zipper &zipper, const std::string &name, const std::string &data) { zipper.add_entry(name, data.data(), data.size()); };
        Zipper zipper(path);
        add(zipper, "[Content_Types].xml",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
            "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
            "<Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/></Types>");
        add(zipper, "_rels/.rels",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
            "<Relationship Target=\"/3D/3dmodel.model\" Id=\"rel-1\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/></Relationships>");
        add(zipper, "3D/3dmodel.model", model_xml());
        if (with_project)
            add(zipper, "Metadata/PrusaSlicer3_project.json", project.dump(1));
        if (!facets.empty())
            add(zipper, "Metadata/Slic3r_facets_annotation.json", facets.dump(1));
        zipper.finalize();
    }
};

indexed_triangle_set centered_cube(double x, double y, double z)
{
    indexed_triangle_set its = its_make_cube(x, y, z);
    for (Vec3f &v : its.vertices)
        v -= Vec3f(float(x / 2), float(y / 2), float(z / 2));
    return its;
}

Transform3d translation(double x, double y, double z)
{
    Transform3d t = Transform3d::Identity();
    t.translation() = Vec3d(x, y, z);
    return t;
}

// A mirror along X, a quarter turn about Z with exact terms, then a move.
Transform3d mirrored_quarter_turn(double x, double y, double z)
{
    Transform3d t = translation(x, y, z);
    t.linear() << 0., -1., 0., -1., 0., 0., 0., 0., 1.;
    return t;
}

json single_bed_containers()
{
    return json::array({ { { "beds", json::array({ { { "position_x", 0. }, { "position_y", 0. }, { "wipe_tower", nullptr }, { "custom_gcode", nullptr } } }) },
                           { "configuration",
                             { { "printer_settings", { { "bed_shape", json::array({ { 0, 0 }, { 250, 0 }, { 250, 210 }, { 0, 210 } }) } } },
                               { "print_settings", { { "layer_height", 0.2 } } } } } } });
}

struct Loaded
{
    Model         model;
    PlateDataPtrs plates;
    En3mfType     type = En3mfType::From_BBS;
    ~Loaded() { release_PlateData_list(plates); }
};

// Opens the project as the GUI does.
void load_as_gui(const std::string &path, Loaded &loaded)
{
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    loaded.model = Model::read_from_archive(path, &config, &substitutions, loaded.type, LoadStrategy::LoadModel, &loaded.plates);
}

bool same_matrix(const Transform3d &a, const Transform3d &b) { return a.matrix().isApprox(b.matrix(), 1e-9); }

} // namespace

TEST_CASE("A PrusaSlicer 3 object keeps its parts, their types, names and matrices, and its settings", "[Prusa3mf]")
{
    Prusa3Project fixture;
    fixture.meshes = { { centered_cube(20, 20, 10), {} }, { centered_cube(4, 4, 4), {} }, { its_make_cube(6, 6, 6), {} } };
    // The modifier and the blocker share one mesh, which PrusaSlicer stores once.
    fixture.parts   = { { 0, "Body" }, { 1, "Infill modifier" }, { 1, "Blocker" }, { 2, "Hole" } };
    fixture.objects = { { "Bracket", { { 0, Transform3d::Identity() }, { 1, translation(5, 0, 2) }, { 2, mirrored_quarter_turn(-5, 0, 0) }, { 3, translation(0, 5, 0) } } } };
    fixture.build   = { { 0, translation(100, 80, 5) } };
    fixture.project = {
        { "objects",
          json::array({ { { "id", fixture.object_id(0) },
                          { "volumes",
                            json::array({ { { "id", fixture.part_id(0) }, { "type", "ModelPart" }, { "volume_settings", { { "extruder", 2 } } } },
                                          { { "id", fixture.part_id(1) },
                                            { "type", "ParameterModifier" },
                                            { "volume_settings",
                                              { { "fill_density", { { "value", 40 }, { "is_percent", true } } }, { "perimeters", 5 }, { "fill_pattern", "gyroid" } } } },
                                          { { "id", fixture.part_id(2) }, { "type", "SupportBlocker" }, { "mirror", "x" } },
                                          { { "id", fixture.part_id(3) }, { "type", "NegativeVolume" } } }) },
                          { "object_settings",
                            { { "layer_height", 0.15 },
                              { "perimeters", 3 },
                              { "top_solid_layers", 6 },
                              { "support_material", true },
                              { "support_material_auto", false },
                              { "ironing", true },
                              { "ironing_type", "topmost" },
                              { "seam_position", "rear" },
                              { "extrusion_width", { { "value", 110 }, { "is_percent", true } } },
                              { "support_material_xy_spacing", { { "value", 60 }, { "is_percent", true } } },
                              { "infill_speed", 120 },
                              { "no_such_setting", 3 } } },
                          { "layerHeightProfile", json::array({ { 0, 0.1 }, { 5, 0.1 }, { 5.1, 0.2 }, { 10, 0.2 } }) },
                          { "ranges",
                            json::array({ { { "zRange", { 2, 4 } }, { "configuration", { { "perimeters", 4 } } } },
                                          { { "zRange", { 6, 8 } }, { "configuration", json::object() } } }) } } }) },
        { "config_containers", single_bed_containers() } };
    ScopedTemporaryFile file(".3mf");
    fixture.write(file.string());
    REQUIRE(is_prusa3_project_3mf(file.string()));

    Loaded loaded;
    load_as_gui(file.string(), loaded);
    CHECK(loaded.type == En3mfType::From_Prusa);
    REQUIRE(loaded.model.objects.size() == 1);
    const ModelObject &object = *loaded.model.objects.front();
    CHECK(object.name == "Bracket");
    REQUIRE(object.instances.size() == 1);
    CHECK(object.instances.front()->get_offset().isApprox(Vec3d(100, 80, 5)));

    REQUIRE(object.volumes.size() == 4);
    const std::vector<std::string>     names = { "Body", "Infill modifier", "Blocker", "Hole" };
    const std::vector<ModelVolumeType> types = { ModelVolumeType::MODEL_PART, ModelVolumeType::PARAMETER_MODIFIER, ModelVolumeType::SUPPORT_BLOCKER,
                                                 ModelVolumeType::NEGATIVE_VOLUME };
    for (size_t i = 0; i < names.size(); ++i) {
        CHECK(object.volumes[i]->name == names[i]);
        CHECK(object.volumes[i]->type() == types[i]);
    }
    CHECK(same_matrix(object.volumes[0]->get_matrix(), Transform3d::Identity()));
    CHECK(same_matrix(object.volumes[1]->get_matrix(), translation(5, 0, 2)));
    // PrusaSlicer's "mirror" key only records the axes for its UI; the matrix carries the mirroring.
    CHECK(same_matrix(object.volumes[2]->get_matrix(), mirrored_quarter_turn(-5, 0, 0)));
    CHECK(object.volumes[2]->get_transformation().is_left_handed());
    // A mesh off its own centre is centred like any loaded part and still lands where PrusaSlicer put it.
    const BoundingBoxf3 hole = object.volumes[3]->mesh().transformed_bounding_box(object.volumes[3]->get_matrix());
    CHECK(hole.min.isApprox(Vec3d(0, 5, 0)));
    CHECK(hole.max.isApprox(Vec3d(6, 11, 6)));

    // Object settings under their Tinman names; percentages of millimetre settings, speeds and unknown keys are skipped.
    const DynamicPrintConfig &settings = object.config.get();
    CHECK(settings.opt_int("wall_loops") == 3);
    CHECK(settings.opt_int("top_shell_layers") == 6);
    CHECK_THAT(settings.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.15, 1e-9));
    CHECK(settings.opt_bool("enable_support"));
    CHECK(settings.opt_enum<SupportType>("support_type") == stNormal);
    CHECK(settings.opt_enum<IroningType>("ironing_type") == IroningType::TopmostOnly);
    CHECK(settings.opt_enum<SeamPosition>("seam_position") == spRear);
    const auto *line_width = settings.option<ConfigOptionFloatOrPercent>("line_width");
    REQUIRE(line_width != nullptr);
    CHECK(line_width->percent);
    CHECK_THAT(line_width->value, Catch::Matchers::WithinAbs(110., 1e-9));
    CHECK_FALSE(settings.has("support_object_xy_distance"));
    CHECK_FALSE(settings.has("sparse_infill_speed"));
    CHECK_FALSE(settings.has("no_such_setting"));
    CHECK(settings.keys().size() == 8);

    // Part settings.
    CHECK(object.volumes[0]->config.opt_int("extruder") == 2);
    const DynamicPrintConfig &modifier = object.volumes[1]->config.get();
    CHECK_THAT(modifier.opt_float("sparse_infill_density"), Catch::Matchers::WithinAbs(40., 1e-9));
    CHECK(modifier.opt_int("wall_loops") == 5);
    CHECK(modifier.opt_enum<InfillPattern>("sparse_infill_pattern") == ipGyroid);

    // Variable layer height and layer ranges; a range without a layer height takes the object's.
    const std::vector<coordf_t> profile = object.layer_height_profile.get();
    const std::vector<coordf_t> expected_profile = { 0, 0.1, 5, 0.1, 5.1, 0.2, 10, 0.2 };
    REQUIRE(profile.size() == expected_profile.size());
    for (size_t i = 0; i < profile.size(); ++i)
        CHECK_THAT(profile[i], Catch::Matchers::WithinAbs(expected_profile[i], 1e-9));
    REQUIRE(object.layer_config_ranges.size() == 2);
    const ModelConfig &first_range = object.layer_config_ranges.at({ 2., 4. });
    CHECK(first_range.opt_int("wall_loops") == 4);
    CHECK_THAT(first_range.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.15, 1e-9));
    CHECK(first_range.opt_int("extruder") == 0);
    const ModelConfig &second_range = object.layer_config_ranges.at({ 6., 8. });
    CHECK_THAT(second_range.opt_float("layer_height"), Catch::Matchers::WithinAbs(0.15, 1e-9));
    CHECK(second_range.opt_int("extruder") == 0);

    // A single bed is the first plate, and the object keeps its place on it.
    REQUIRE(loaded.plates.size() == 1);
    CHECK(loaded.plates.front()->objects_and_instances == std::vector<std::pair<int, int>>{ { 0, 0 } });
}

TEST_CASE("Objects on the second PrusaSlicer 3 bed go to the second plate with that bed's custom G-code", "[Prusa3mf]")
{
    Prusa3Project fixture;
    fixture.meshes  = { { centered_cube(10, 10, 10), {} }, { centered_cube(8, 8, 8), {} } };
    fixture.parts   = { { 0, "Left" }, { 1, "Right" } };
    fixture.objects = { { "On bed 1", { { 0, Transform3d::Identity() } } }, { "On bed 2", { { 1, Transform3d::Identity() } } } };
    // PrusaSlicer lays the second bed out 275 mm to the right of the first.
    fixture.build = { { 0, translation(125, 105, 5) }, { 1, translation(275 + 60, 50, 4) } };
    json containers = single_bed_containers();
    containers[0]["beds"].push_back(
        { { "position_x", 275. },
          { "position_y", 0. },
          { "wipe_tower", nullptr },
          { "custom_gcode",
            { { "mode", 1 },
              { "gcodes",
                json::array({ { { "gcode", { { "type", 0 }, { "print_z", 2.0 }, { "extruder", 1 }, { "color", "#FF0000" }, { "extra", "" } } } },
                              { { "gcode", { { "type", 1 }, { "print_z", 3.0 }, { "extruder", 1 }, { "color", "" }, { "extra", "Insert magnets" } } } } }) } } } });
    fixture.project = { { "objects", json::array({ { { "id", fixture.object_id(0) } },
                                                   { { "id", fixture.object_id(1) }, { "instances", json::array({ { { "ord", 1 }, { "printable", false } } }) } } }) },
                        { "config_containers", containers } };
    ScopedTemporaryFile file(".3mf");
    fixture.write(file.string());

    Loaded loaded;
    load_as_gui(file.string(), loaded);
    REQUIRE(loaded.model.objects.size() == 2);
    const ModelObject &left = *loaded.model.objects[0], &right = *loaded.model.objects[1];
    CHECK(left.name == "On bed 1");
    CHECK(right.name == "On bed 2");
    CHECK(left.instances.front()->get_offset().isApprox(Vec3d(125, 105, 5)));
    CHECK(left.instances.front()->printable);
    // Positions are on the bed's own coordinates, ready for the plate's origin.
    CHECK(right.instances.front()->get_offset().isApprox(Vec3d(60, 50, 4)));
    CHECK_FALSE(right.instances.front()->printable);

    REQUIRE(loaded.plates.size() == 2);
    CHECK(loaded.plates[0]->plate_index == 0);
    CHECK(loaded.plates[0]->objects_and_instances == std::vector<std::pair<int, int>>{ { 0, 0 } });
    CHECK(loaded.plates[1]->plate_index == 1);
    CHECK(loaded.plates[1]->objects_and_instances == std::vector<std::pair<int, int>>{ { 1, 0 } });

    CHECK(loaded.model.plates_custom_gcodes.count(0) == 0);
    REQUIRE(loaded.model.plates_custom_gcodes.count(1) == 1);
    const CustomGCode::Info &gcodes = loaded.model.plates_custom_gcodes.at(1);
    CHECK(gcodes.mode == CustomGCode::SingleExtruder);
    REQUIRE(gcodes.gcodes.size() == 2);
    CHECK(gcodes.gcodes[0].type == CustomGCode::ColorChange);
    CHECK_THAT(gcodes.gcodes[0].print_z, Catch::Matchers::WithinAbs(2.0, 1e-9));
    CHECK(gcodes.gcodes[0].extruder == 1);
    CHECK(gcodes.gcodes[0].color == "#FF0000");
    CHECK(gcodes.gcodes[1].type == CustomGCode::PausePrint);
    CHECK(gcodes.gcodes[1].extra == "Insert magnets");

    // The CLI and reload from disk read the same objects; only the GUI places them on plates.
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    struct Plates
    {
        PlateDataPtrs list;
        ~Plates() { release_PlateData_list(list); }
    } file_plates;
    bool        is_bbs    = true;
    const Model from_file = Model::read_from_file(file.string(), &config, &substitutions, LoadStrategy::LoadModel, &file_plates.list, nullptr, &is_bbs);
    CHECK_FALSE(is_bbs);
    CHECK(file_plates.list.empty());
    REQUIRE(from_file.objects.size() == loaded.model.objects.size());
    for (size_t i = 0; i < from_file.objects.size(); ++i) {
        const ModelObject &a = *from_file.objects[i], &b = *loaded.model.objects[i];
        CHECK(a.name == b.name);
        REQUIRE(a.volumes.size() == b.volumes.size());
        CHECK(a.volumes.front()->name == b.volumes.front()->name);
        CHECK(same_matrix(a.volumes.front()->get_matrix(), b.volumes.front()->get_matrix()));
        CHECK(same_matrix(a.instances.front()->get_matrix(), b.instances.front()->get_matrix()));
    }
}

TEST_CASE("PrusaSlicer 3 painting of versions 1 and 2 loads in Tinman's encoding", "[Prusa3mf]")
{
    Prusa3Project fixture;
    // The second mesh carries only the legacy colour attribute that PrusaSlicer also writes for version 1 painting.
    fixture.meshes  = { { centered_cube(10, 10, 10), {} }, { centered_cube(5, 5, 5), { "8" } } };
    fixture.parts   = { { 0, "Painted" }, { 1, "Legacy colour" } };
    fixture.objects = { { "Painting", { { 0, Transform3d::Identity() }, { 1, translation(10, 0, 0) } } } };
    fixture.build   = { { 0, translation(50, 50, 5) } };
    fixture.project = { { "objects", json::array({ { { "id", fixture.object_id(0) } } }) }, { "config_containers", single_bed_containers() } };
    auto painted = [](std::vector<std::pair<int, std::string>> triangles) {
        json out = json::array();
        for (const auto &[triangle, dividing] : triangles)
            out.push_back({ { "triangle", triangle }, { "dividing", dividing } });
        return out;
    };
    // Version 2 strings, written as PrusaSlicer 3 does: the last digit is the first nibble; "C" leads a state of 3 or
    // more, and "E" then two nibbles, low first, hold (state - 17).
    fixture.facets = json::array({ { { "id", fixture.part_id(0) },
                                     { "mmSegmentationFacets", painted({ { 0, "03EC" },      // state 20
                                                                         { 1, "403EC1" },    // split in two: state 20 and state 1
                                                                         { 2, "00EC" },      // state 17
                                                                         { 3, "17EC" },      // state 40, past Tinman's last filament
                                                                         { 4, "2C" } }) },   // state 5, as in version 1
                                     { "mmSegmentationFacetsVersion", 2 },
                                     { "supportedFacets", painted({ { 5, "4" } }) },        // enforcer
                                     { "seamFacets", painted({ { 6, "8" } }) },             // blocker
                                     { "seamFacetsVersion", 1 },
                                     { "fuzzySkinFacets", painted({ { 7, "4" } }) },
                                     { "fuzzySkinFacetsVersion", 3 } } });
    ScopedTemporaryFile file(".3mf");
    fixture.write(file.string());

    Model                     model;
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    REQUIRE(load_3mf(file.string().c_str(), config, substitutions, &model, false));
    REQUIRE(model.objects.size() == 1);
    REQUIRE(model.objects.front()->volumes.size() == 2);
    const ModelVolume &volume = *model.objects.front()->volumes[0];

    // Tinman writes states 3..17 as "C" and (state - 3), and from 18 as "C", "F" and (state - 18).
    const FacetsAnnotation &colour = volume.mmu_segmentation_facets;
    CHECK(colour.get_triangle_as_string(0) == "2FC");
    CHECK(colour.get_triangle_as_string(1) == "42FC1");
    CHECK(colour.get_triangle_as_string(2) == "EC");
    CHECK(colour.get_triangle_as_string(3) == "0");
    CHECK(colour.get_triangle_as_string(4) == "2C");
    CHECK(colour.get_data().used_states[20]);
    CHECK(colour.get_data().used_states[17]);
    CHECK(colour.get_data().used_states[5]);
    CHECK(volume.supported_facets.get_triangle_as_string(5) == "4");
    CHECK(volume.seam_facets.get_triangle_as_string(6) == "8");
    // A painting version Tinman can't read is left out.
    CHECK(volume.fuzzy_skin_facets.empty());

    CHECK(model.objects.front()->volumes[1]->mmu_segmentation_facets.get_triangle_as_string(0) == "8");
}

TEST_CASE("Only a 3MF with a PrusaSlicer 3 project file takes the PrusaSlicer 3 path", "[Prusa3mf]")
{
    Prusa3Project fixture;
    fixture.meshes       = { { centered_cube(10, 10, 10), {} } };
    fixture.parts        = { { 0, "Part" } };
    fixture.objects      = { { "Object", { { 0, Transform3d::Identity() } } } };
    fixture.build        = { { 0, translation(50, 50, 5) } };
    fixture.with_project = false;
    ScopedTemporaryFile file(".3mf");
    fixture.write(file.string());
    CHECK_FALSE(is_prusa3_project_3mf(file.string()));

    // A PrusaSlicer 2.x project, as Tinman writes one, has no project file either.
    Model model;
    model.add_object()->add_volume(make_cube(10, 10, 10));
    model.objects.front()->add_instance();
    DynamicPrintConfig  config = DynamicPrintConfig::full_print_config();
    ScopedTemporaryFile old_file(".3mf");
    REQUIRE(store_3mf(old_file.string().c_str(), &model, &config, false));
    CHECK_FALSE(is_prusa3_project_3mf(old_file.string()));
}
