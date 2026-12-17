#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cmath>
#include <cstddef>
#include <string>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

using namespace Slic3r;

namespace {

// Paints the top face of `volume` with filament 2 and its bottom face with filament 3.
void paint_top_and_bottom(ModelVolume &volume)
{
    const TriangleMesh  &mesh = volume.mesh();
    const BoundingBoxf3  bbox = mesh.bounding_box();
    TriangleSelector     selector(mesh);
    for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
        bool top = true, bottom = true;
        for (int j = 0; j < 3; ++j) {
            const double z = mesh.its.vertices[mesh.its.indices[i][j]].z();
            top    = top && std::abs(z - bbox.max.z()) < EPSILON;
            bottom = bottom && std::abs(z - bbox.min.z()) < EPSILON;
        }
        if (top)
            selector.set_facet(i, EnforcerBlockerType::Extruder2);
        else if (bottom)
            selector.set_facet(i, EnforcerBlockerType::Extruder3);
    }
    REQUIRE(volume.mmu_segmentation_facets.set(selector));
}

// Paints the +X side of `volume` with filament 2.
void paint_max_x_side(ModelVolume &volume)
{
    const TriangleMesh  &mesh = volume.mesh();
    const BoundingBoxf3  bbox = mesh.bounding_box();
    TriangleSelector     selector(mesh);
    for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
        bool side = true;
        for (int j = 0; j < 3; ++j)
            side = side && std::abs(mesh.its.vertices[mesh.its.indices[i][j]].x() - bbox.max.x()) < EPSILON;
        if (side)
            selector.set_facet(i, EnforcerBlockerType::Extruder2);
    }
    REQUIRE(volume.mmu_segmentation_facets.set(selector));
}

struct MiddleLayerExtents
{
    BoundingBox outline; // the whole object
    BoundingBox hole;
    BoundingBox painted; // the filament 2 band
};

// Slices a 20 mm cube with a 10 mm square hole, its +X side painted with filament 2 in a 2 mm band,
// and measures its middle layer.
MiddleLayerExtents slice_painted_cube_with_hole(double contour_compensation, double hole_compensation)
{
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"mmu_segmented_region_max_width", "2"},
        {"xy_contour_compensation", std::to_string(contour_compensation)},
        {"xy_hole_compensation", std::to_string(hole_compensation)},
        {"gcode_comments", "1"}, // Match init_print so the second apply changes only the model.
    });

    Print print;
    Model model;
    Test::init_print({Test::TestMesh::cube_with_hole}, print, model, config);
    paint_max_x_side(*model.objects.front()->volumes.front());
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() > 10);
    const Layer &layer = *object.layers()[object.layers().size() / 2];

    REQUIRE(layer.lslices.size() == 1);
    REQUIRE(layer.lslices.front().holes.size() == 1);
    MiddleLayerExtents out;
    out.outline = get_extents(layer.lslices.front().contour);
    out.hole    = get_extents(layer.lslices.front().holes.front());
    for (const LayerRegion *region : layer.regions())
        if (region->region().config().outer_wall_filament_id.value == 2)
            out.painted.merge(get_extents(region->slices.surfaces));
    REQUIRE(out.painted.defined);
    return out;
}

size_t layers_with_filament(const PrintObject &object, int filament_id)
{
    size_t count = 0;
    for (const Layer *layer : object.layers())
        for (const LayerRegion *region : layer->regions())
            if (region->region().config().outer_wall_filament_id.value == filament_id && !region->slices.empty()) {
                ++count;
                break;
            }
    return count;
}

} // namespace

TEST_CASE("Painted top and bottom surfaces color their paint penetration layers", "[MultiMaterialSegmentation]")
{
    // 0 follows the shell layers; other values apply as set, below or above the shell.
    const auto [top_penetration, bottom_penetration, expected_top, expected_bottom] =
        GENERATE(table<int, int, size_t, size_t>({{0, 0, 5, 4}, {2, 3, 2, 3}, {7, 6, 7, 6}}));
    CAPTURE(top_penetration, bottom_penetration);

    // A 4 mm cube at 0.2 mm layers has 20 layers, enough to keep the top and bottom bands apart.
    DynamicPrintConfig config = Test::multifilament_config(3, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"top_shell_layers", "5"},
        {"bottom_shell_layers", "4"},
        {"top_color_penetration_layers", std::to_string(top_penetration)},
        {"bottom_color_penetration_layers", std::to_string(bottom_penetration)},
        {"gcode_comments", "1"}, // Match init_print so the second apply changes only the model.
    });

    Print print;
    Model model;
    Test::init_print({TriangleMesh(its_make_cube(20, 20, 4))}, print, model, config);
    paint_top_and_bottom(*model.objects.front()->volumes.front());
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);

    CHECK(layers_with_filament(object, 2) == expected_top);
    CHECK(layers_with_filament(object, 3) == expected_bottom);
}

TEST_CASE("XY compensation applies to painted objects and keeps the colour borders", "[MultiMaterialSegmentation]")
{
    const auto [contour, hole] = GENERATE(table<double, double>({
        {0.2, 0.}, {-0.2, 0.}, {0., 0.2}, {0., -0.2}, {0.2, 0.1}, {-0.1, 0.2}, {0.1, -0.1}}));
    CAPTURE(contour, hole);

    const MiddleLayerExtents plain       = slice_painted_cube_with_hole(0., 0.);
    const MiddleLayerExtents compensated = slice_painted_cube_with_hole(contour, hole);
    const coord_t            tolerance   = scaled(0.01);

    // The outline moves out by the contour value on every side, and the hole by the hole value.
    CHECK(std::abs(compensated.outline.size().x() - (plain.outline.size().x() + 2 * scaled(contour))) <= tolerance);
    CHECK(std::abs(compensated.outline.size().y() - (plain.outline.size().y() + 2 * scaled(contour))) <= tolerance);
    CHECK(std::abs(compensated.hole.size().x() - (plain.hole.size().x() + 2 * scaled(hole))) <= tolerance);
    CHECK(std::abs(compensated.hole.size().y() - (plain.hole.size().y() + 2 * scaled(hole))) <= tolerance);

    // The painted band follows the outside, but its border with filament 1 stays where it was.
    CHECK(std::abs(compensated.painted.max.x() - (plain.painted.max.x() + scaled(contour))) <= tolerance);
    CHECK(std::abs(compensated.painted.min.x() - plain.painted.min.x()) <= tolerance);
}
