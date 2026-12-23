#include <catch2/catch_test_macros.hpp>

#include "test_utils.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/Zipper.hpp"

#include <admesh/stl.h>
#include <boost/beast/core/detail/base64.hpp>
#include <miniz.h>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using nlohmann::json;

namespace {

indexed_triangle_set box(const Vec3f &min, const Vec3f &max)
{
    const Vec3f          size = max - min;
    indexed_triangle_set its  = its_make_cube(size.x(), size.y(), size.z());
    its_translate(its, min);
    return its;
}

// A mesh as the project stores it: binary STL, gzip, base64.
std::string encoded_mesh(const indexed_triangle_set &its)
{
    const auto bytes = [](std::string &out, const auto &value) { out.append(reinterpret_cast<const char *>(&value), sizeof(value)); };
    std::string stl(80, ' ');
    bytes(stl, std::uint32_t(its.indices.size()));
    for (const stl_triangle_vertex_indices &facet : its.indices) {
        stl.append(12, '\0');
        for (int i = 0; i < 3; ++i)
            for (int axis = 0; axis < 3; ++axis)
                bytes(stl, its.vertices[facet[i]][axis]);
        stl.append(2, '\0');
    }

    size_t      size    = 0;
    void       *deflate = tdefl_compress_mem_to_heap(stl.data(), stl.size(), &size, TDEFL_DEFAULT_MAX_PROBES);
    std::string gzip("\x1f\x8b\x08\0\0\0\0\0\0\x0a", 10);
    gzip.append(static_cast<const char *>(deflate), size);
    mz_free(deflate);
    bytes(gzip, std::uint32_t(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char *>(stl.data()), stl.size())));
    bytes(gzip, std::uint32_t(stl.size()));

    namespace base64 = boost::beast::detail::base64;
    std::string text(base64::encoded_size(gzip.size()), '\0');
    text.resize(base64::encode(text.data(), gzip.data(), gzip.size()));
    return text;
}

json mask(const char *name, const std::string &mesh, bool fiber_walls, bool fiber_infill)
{
    return { { "name", name }, { "model", mesh }, { "generateFiberPerimeters", fiber_walls }, { "generateFiberInfill", fiber_infill } };
}

json part(const indexed_triangle_set &its, json masks, bool masks_enabled = true)
{
    return { { "model", encoded_mesh(its) }, { "isMasksEnabled", masks_enabled }, { "maskParts", std::move(masks) } };
}

void write_project(const std::string &path, const std::vector<indexed_triangle_set> &meshes, const std::string &project)
{
    std::ostringstream objects, build;
    for (size_t i = 0; i < meshes.size(); ++i) {
        objects << "<object id=\"" << i + 1 << "\" type=\"model\" name=\"Part\"><mesh><vertices>";
        for (const Vec3f &v : meshes[i].vertices)
            objects << "<vertex x=\"" << v.x() << "\" y=\"" << v.y() << "\" z=\"" << v.z() << "\"/>";
        objects << "</vertices><triangles>";
        for (const stl_triangle_vertex_indices &f : meshes[i].indices)
            objects << "<triangle v1=\"" << f[0] << "\" v2=\"" << f[1] << "\" v3=\"" << f[2] << "\"/>";
        objects << "</triangles></mesh></object>";
        build << "<item objectid=\"" << i + 1 << "\"/>";
    }
    const auto add = [](Zipper &zipper, const std::string &name, const std::string &data) { zipper.add_entry(name, data.data(), data.size()); };
    Zipper     zipper(path);
    add(zipper, "[Content_Types].xml",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/></Types>");
    add(zipper, "_rels/.rels",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Target=\"/3D/3dmodel.model\" Id=\"rel-1\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/></Relationships>");
    add(zipper, "3D/3dmodel.model",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<model unit=\"millimeter\" xml:lang=\"en-US\" "
        "xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\"><resources>" + objects.str() + "</resources><build>" + build.str() + "</build></model>");
    add(zipper, "Metadata/aura_project_data.json", project);
    zipper.finalize();
}

Model load(const std::string &path)
{
    DynamicPrintConfig        config;
    ConfigSubstitutionContext substitutions{ ForwardCompatibilitySubstitutionRule::Enable };
    En3mfType                 type = En3mfType::From_BBS;
    PlateDataPtrs             plates;
    std::vector<Preset *>     presets;
    Semver                    version;
    Model                     model = Model::read_from_archive(path, &config, &substitutions, type, LoadStrategy::LoadModel, &plates, &presets, &version);
    release_PlateData_list(plates);
    CHECK(type == En3mfType::From_Other);
    return model;
}

BoundingBoxf3 box_in_object(const ModelVolume &volume) { return volume.mesh().transformed_bounding_box(volume.get_matrix()); }

} // namespace

TEST_CASE("A Rocket project's masks without fibre load as No fiber modifiers where the project has them", "[Rocket3mf]")
{
    // Two parts away from the origin, listed in the project in the other order.
    const indexed_triangle_set bar    = box({ 80.f, 130.f, 0.f }, { 200.f, 175.f, 6.f });
    const indexed_triangle_set plate  = box({ 10.f, 10.f, 0.f }, { 60.f, 50.f, 4.f });
    const std::string          blade  = encoded_mesh(box({ 80.f, 131.f, 0.f }, { 110.f, 174.f, 6.f }));
    // The file starts with a byte order mark, as Rocket writes it.
    const std::string project = "\xEF\xBB\xBF" + json{ { "parts", { part(plate, json::array({ mask("off", blade, false, false) }), false),
                                                                    part(bar, json::array({ mask("Blade", blade, false, false),
                                                                                            mask("walls only", blade, true, false),
                                                                                            mask("damaged", "AAAA", false, false) })) } } }.dump();
    ScopedTemporaryFile file(".3mf");
    write_project(file.string(), { bar, plate }, project);

    const Model model = load(file.string());
    REQUIRE(model.objects.size() == 2);
    CHECK(model.objects[1]->volumes.size() == 1);
    const ModelObject &object = *model.objects[0];
    REQUIRE(object.volumes.size() == 2);
    const ModelVolume &modifier = *object.volumes[1];
    CHECK(modifier.is_modifier());
    CHECK(modifier.name == "Blade");
    CHECK(modifier.config.get().opt_bool("fiber_exclude"));
    CHECK(modifier.mesh().its.vertices.size() == 8);
    const BoundingBoxf3 part_box = box_in_object(*object.volumes[0]), mask_box = box_in_object(modifier);
    CHECK((mask_box.min - part_box.min).isApprox(Vec3d(0., 1., 0.), 1e-3));
    CHECK((mask_box.max - part_box.min).isApprox(Vec3d(30., 44., 6.), 1e-3));
}

TEST_CASE("A Rocket project with unreadable data still loads its models", "[Rocket3mf]")
{
    const indexed_triangle_set bar = box({ 0.f, 0.f, 0.f }, { 100.f, 40.f, 6.f });
    const json                 valid = { { "parts", { part(bar, json::array({ json{ { "name", "no mesh" }, { "generateFiberPerimeters", false }, { "generateFiberInfill", false } } })) } } };
    for (const std::string &project : { std::string("not json"), std::string("[]"), std::string(R"({"parts":3})"), std::string(R"({"parts":[{"isMasksEnabled":"yes"}]})"), valid.dump() }) {
        ScopedTemporaryFile file(".3mf");
        write_project(file.string(), { bar }, project);
        const Model model = load(file.string());
        REQUIRE(model.objects.size() == 1);
        CHECK(model.objects.front()->volumes.size() == 1);
    }
}
