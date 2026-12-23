#include "RocketMasks.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/miniz_extension.hpp"

#include <admesh/stl.h>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/log/trivial.hpp>
#include <miniz.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

constexpr const char *ROCKET_PROJECT_FILE = "Metadata/aura_project_data.json";

// The project's meshes are binary STL, gzip-compressed and base64-encoded. Empty when the text isn't one.
indexed_triangle_set decode_mesh(const std::string &text)
{
    namespace base64 = boost::beast::detail::base64;
    std::vector<unsigned char> gzip(base64::decoded_size(text.size()));
    gzip.resize(base64::decode(gzip.data(), text.data(), text.size()).first);

    // A gzip header without optional fields, the deflate data, then the CRC and the size of the contents.
    constexpr size_t header = 10, trailer = 8;
    if (gzip.size() <= header + trailer || gzip[0] != 0x1f || gzip[1] != 0x8b || gzip[2] != 8 || gzip[3] != 0)
        return {};
    std::uint32_t size = 0;
    std::memcpy(&size, gzip.data() + gzip.size() - 4, sizeof(size));
    // Deflate shrinks data to 1/1032 at best, so a larger size is a damaged file.
    constexpr size_t stl_header = 84, stl_facet = 50;
    if (size < stl_header || size / 1032 > gzip.size())
        return {};
    std::vector<char> stl(size);
    if (tinfl_decompress_mem_to_mem(stl.data(), stl.size(), gzip.data() + header, gzip.size() - header - trailer, 0) != stl.size())
        return {};

    std::uint32_t facets = 0;
    std::memcpy(&facets, stl.data() + 80, sizeof(facets));
    if (facets == 0 || (stl.size() - stl_header) / stl_facet < facets)
        return {};
    indexed_triangle_set its;
    its.vertices.reserve(size_t(facets) * 3);
    its.indices.reserve(facets);
    for (size_t i = 0; i < facets; ++i) {
        const int first = int(its.vertices.size());
        for (size_t corner = 0; corner < 3; ++corner) {
            float xyz[3];
            // Each facet starts with its normal.
            std::memcpy(xyz, stl.data() + stl_header + i * stl_facet + (corner + 1) * sizeof(xyz), sizeof(xyz));
            its.vertices.emplace_back(xyz[0], xyz[1], xyz[2]);
        }
        its.indices.emplace_back(first, first + 1, first + 2);
    }
    its_merge_vertices(its);
    return its;
}

nlohmann::json read_project(const std::string &path)
{
    nlohmann::json project;
    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!open_zip_reader(&archive, path))
        return project;
    const int index = mz_zip_reader_locate_file(&archive, ROCKET_PROJECT_FILE, nullptr, 0);
    if (index >= 0) {
        size_t size = 0;
        if (void *data = mz_zip_reader_extract_to_heap(&archive, mz_uint(index), &size, 0); data != nullptr) {
            const char *text = static_cast<const char *>(data);
            project          = nlohmann::json::parse(text, text + size, nullptr, false);
            mz_free(data);
        }
    }
    close_zip_reader(&archive);
    return project;
}

} // namespace

size_t add_rocket_no_fiber_masks(const std::string &path, Model &model)
{
    size_t               added = 0;
    const nlohmann::json project = read_project(path);
    if (!project.is_object() || !project.contains("parts"))
        return added;

    std::vector<ModelObject *> objects = model.objects;
    try {
        for (const nlohmann::json &part : project.at("parts")) {
            if (!part.value("isMasksEnabled", false) || !part.contains("maskParts"))
                continue;
            // The masks share the coordinates of the part's own mesh. Loading centres that mesh in its object,
            // so the object is the one with a mesh of the same size, and the two centres give the shift.
            const indexed_triangle_set part_mesh = decode_mesh(part.at("model").get<std::string>());
            if (part_mesh.indices.empty())
                continue;
            const BoundingBoxf3 part_box = TriangleMesh(part_mesh).bounding_box();
            BoundingBoxf3       object_box;
            const auto object = std::find_if(objects.begin(), objects.end(), [&](const ModelObject *candidate) {
                if (candidate->volumes.size() != 1)
                    return false;
                object_box = candidate->volumes.front()->mesh().transformed_bounding_box(candidate->volumes.front()->get_matrix());
                return (object_box.size() - part_box.size()).cwiseAbs().maxCoeff() < 0.01;
            });
            if (object == objects.end()) {
                BOOST_LOG_TRIVIAL(warning) << "Rocket project: no object matches a part with masks, so its masks are left out";
                continue;
            }
            const Vec3d shift = object_box.center() - part_box.center();
            for (const nlohmann::json &mask : part.at("maskParts")) {
                if (mask.value("generateFiberPerimeters", true) || mask.value("generateFiberInfill", true)) {
                    BOOST_LOG_TRIVIAL(info) << "Rocket project: a mask with fiber settings of its own is left out";
                    continue;
                }
                indexed_triangle_set its = decode_mesh(mask.at("model").get<std::string>());
                if (its.indices.empty())
                    continue;
                its_translate(its, shift.cast<float>());
                ModelVolume *modifier = (*object)->add_volume(TriangleMesh(std::move(its)), ModelVolumeType::PARAMETER_MODIFIER);
                modifier->name        = mask.value("name", std::string("No fiber"));
                modifier->config.set_key_value("fiber_exclude", new ConfigOptionBool(true));
                ++added;
            }
            objects.erase(object);
        }
    } catch (const nlohmann::json::exception &error) {
        BOOST_LOG_TRIVIAL(warning) << "Rocket project: the masks can't be read: " << error.what();
    }
    return added;
}

} // namespace Slic3r
