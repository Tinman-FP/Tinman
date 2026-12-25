#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <string>
#include <utility>
#include <vector>
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include <cstddef>
#include "libslic3r/libslic3r.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/Layer.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include "test_helpers.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Arrange.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ModelArrange.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/Support/TreeSupportCommon.hpp"

using namespace Slic3r::Test;
using namespace Slic3r;

namespace {

// The upper plate overhangs both the lower plate and open air, so branches land on the model and on
// the bed in the same slice.
TriangleMesh two_tier_mesh()
{
    TriangleMesh lower  = make_cube(30, 30, 3);
    TriangleMesh column = make_cube(8, 8, 15);
    TriangleMesh upper  = make_cube(50, 50, 3);
    // Each part overlaps the one below rather than resting on it; a coplanar join slices ambiguously.
    column.translate(11.f, 11.f, 2.f);
    upper.translate(-10.f, -10.f, 16.f);
    TriangleMesh mesh = lower;
    mesh.merge(column);
    mesh.merge(upper);
    return mesh;
}

TriangleMesh scaled(TestMesh id, float scale)
{
    TriangleMesh mesh = Slic3r::Test::mesh(id);
    mesh.scale(scale);
    return mesh;
}

// `extra` is applied last, so a caller can add or override any key.
void slice_with_tree_support(const TriangleMesh &mesh, Slic3r::Print &print, const char *style,
                             int threshold_angle = 30, int build_plate_only = 0, int raft_layers = 0,
                             std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra = {})
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",              1 },
        { "support_type",                "tree(auto)" },
        { "support_style",               style },
        { "support_on_build_plate_only", build_plate_only },
        { "support_threshold_angle",     threshold_angle },
        { "raft_layers",                 raft_layers },
        { "layer_height",                0.2 },
    });
    config.set_deserialize_strict(extra);
    Slic3r::Test::init_and_process_print({ mesh }, print, config);
}

Points support_points(const Slic3r::Print &print)
{
    Points points;
    for (const SupportLayer *layer : print.objects().front()->support_layers())
        layer->support_fills.collect_points(points);
    return points;
}

size_t support_point_count(const TriangleMesh &mesh, const char *style, int threshold_angle = 30,
                           int build_plate_only = 0)
{
    Slic3r::Print print;
    slice_with_tree_support(mesh, print, style, threshold_angle, build_plate_only);
    return support_points(print).size();
}

// Index of the first differing point, or the common length when they match. An index keeps a
// failure readable; comparing the vectors themselves dumps thousands of points.
size_t first_difference(const Points &a, const Points &b)
{
    const size_t common = std::min(a.size(), b.size());
    for (size_t i = 0; i < common; ++i)
        if (a[i] != b[i])
            return i;
    return common;
}

// Slice `mesh` twice and require an identical support point sequence. Point counts and total
// length are order insensitive, so the sequence is what a reordering shows up in.
void sliced_twice_matches(const TriangleMesh &mesh, int build_plate_only, const char *style = "tree_slim",
                          std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra = {})
{
    Slic3r::Print first_print, second_print;
    slice_with_tree_support(mesh, first_print, style, 30, build_plate_only, 0, extra);
    slice_with_tree_support(mesh, second_print, style, 30, build_plate_only, 0, extra);
    const Points first  = support_points(first_print);
    const Points second = support_points(second_print);
    REQUIRE(first.size() > 1000); // without support the comparison below passes vacuously
    REQUIRE(second.size() == first.size());
    REQUIRE(first_difference(first, second) == first.size());
}

} // namespace

TEST_CASE("Tree support is generated for an overhang and not for a plain cube", "[TreeSupport]")
{
    REQUIRE(support_point_count(scaled(TestMesh::overhang, 2.f), "tree_slim") > 1000);
    REQUIRE(support_point_count(Slic3r::Test::cube(20), "tree_slim") == 0);
}

TEST_CASE("Restricting tree support to the build plate changes what is generated", "[TreeSupport]")
{
    const TriangleMesh mesh = two_tier_mesh();
    const size_t anywhere    = support_point_count(mesh, "tree_slim", 30, 0);
    const size_t plate_only  = support_point_count(mesh, "tree_slim", 30, 1);
    REQUIRE(anywhere > 1000);
    REQUIRE(plate_only > 1000);
    // The upper plate overhangs the lower one, so some branches would land on the model.
    REQUIRE(plate_only != anywhere);
}

TEST_CASE("Tree support layers rise monotonically within the layer height limits", "[TreeSupport]")
{
    Slic3r::Print print;
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), print, "tree_slim");
    const double nozzle = print.config().nozzle_diameter.values.front();

    size_t checked = 0;
    double previous = 0;
    bool   previous_was_adjacent = false;
    for (const SupportLayer *layer : print.objects().front()->support_layers()) {
        if (layer->print_z <= 0 || layer->height <= 0) {
            // Layers with no nodes are left at zero. Skipping one leaves a hole, so the next pair
            // spans more than one layer and its gap says nothing about the layer height limit.
            previous_was_adjacent = false;
            continue;
        }
        if (previous > 0) {
            CAPTURE(previous, layer->print_z);
            REQUIRE(layer->print_z > previous);
            if (previous_was_adjacent)
                REQUIRE(layer->print_z - previous <= nozzle + EPSILON);
        }
        previous = layer->print_z;
        previous_was_adjacent = true;
        ++checked;
    }
    REQUIRE(checked > 10);
}

TEST_CASE("A raft is still generated under tree support", "[TreeSupport]")
{
    // The mesh supports itself, so a layer count alone passes with no raft at all.
    Slic3r::Print rafted, unrafted;
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), rafted, "tree_slim", 30, 0, 3);
    slice_with_tree_support(scaled(TestMesh::overhang, 2.f), unrafted, "tree_slim", 30, 0, 0);
    const PrintObject *rafted_object   = rafted.objects().front();
    const PrintObject *unrafted_object = unrafted.objects().front();
    REQUIRE(rafted_object->support_layers().size() > unrafted_object->support_layers().size());
    // The raft goes under the object.
    REQUIRE(rafted_object->layers().front()->print_z > unrafted_object->layers().front()->print_z);
}

// drop_nodes() decides the node merges and spawns the next layer's nodes in parallel. Every one of
// those decisions has to be applied in a fixed order, or the same model gives different branches on
// each slice.
TEST_CASE("Tree support toolpaths do not depend on thread scheduling", "[TreeSupport][Regression]")
{
    // Scaled up so that a layer holds enough nodes for the parallel range to be split. At stock
    // size it stays in one chunk and the order never varies.
    SECTION("overhang")            { sliced_twice_matches(scaled(TestMesh::overhang, 2.f), 0); }
    SECTION("bridge with hole")    { sliced_twice_matches(scaled(TestMesh::bridge_with_hole, 3.f), 0); }
    // Dropping every branch that cannot reach the bed leaves the survivors dense enough that the
    // neighbour merge fires in bulk.
    SECTION("on the build plate")  { sliced_twice_matches(scaled(TestMesh::overhang, 4.f), 1); }
    // Branches resting on the model are what put nodes in a part group other than 0, which is the
    // only way to reach the prune in the second pass. tree_hybrid additionally builds polygon
    // nodes, so it is the only style that exercises the overhang merge.
    SECTION("resting on the model") { sliced_twice_matches(two_tier_mesh(), 0); }
    SECTION("hybrid on the model")  { sliced_twice_matches(two_tier_mesh(), 0, "tree_hybrid"); }
}

// Prim breaks equal-distance ties by heap address. A 1 mm branch diameter puts neighbours close
// enough to tie, and an explicit line width pins max_move_dist, so the moved tie winner reaches
// the support toolpaths.
TEST_CASE("Tree support toolpaths do not depend on the MST tie order", "[TreeSupport][Regression]")
{
    sliced_twice_matches(two_tier_mesh(), 0, "tree_hybrid", {
        { "tree_support_branch_diameter", 1.0 },
        { "tree_support_branch_distance", 5.0 },
        { "tree_support_branch_angle",    40 },
        { "support_line_width",           0.4 },
    });
}

// PrusaSlicer 3.0.0-alpha11 (#9601): an organic trunk aims for a base no wider than half the height of
// its highest tip, so short trees under a low overhang no longer widen into each other.
TEST_CASE("Organic trunks under a low overhang aim for a base of half their height", "[TreeSupport]")
{
    using TreeSupport3D::LayerIndex;
    const TreeSupport3D::TreeSupportSettings config(TreeSupport3D::TreeSupportMeshGroupSettings{}, SlicingParameters{});
    REQUIRE(config.layer_start_bp_radius > 5);

    // A tip ten layers above the plate.
    const LayerIndex low_tip = 10;
    CHECK(config.recommendedMinRadius(0, low_tip) <= low_tip * config.layer_height / 2 + 1);
    CHECK(config.recommendedMinRadius(0, low_tip) < config.recommendedMinRadius(0));

    // A tip high enough for the full base keeps the old aim, give or take the rounding to whole layers.
    const auto high_tip = LayerIndex(2 * config.bp_radius / config.layer_height + 1);
    for (const LayerIndex layer : { 0, 5, config.layer_start_bp_radius - 1 }) {
        CAPTURE(layer);
        CHECK(std::abs(config.recommendedMinRadius(layer, high_tip - layer) - config.recommendedMinRadius(layer)) <=
              config.bp_radius_increase_per_layer);
    }
    CHECK(config.recommendedMinRadius(config.layer_start_bp_radius, high_tip) == 0);
}

// Tinman: auto spacing beside tree support (get_instance_arrange_poly() and auto_inflation()).
namespace {

using Catch::Matchers::WithinRel;
using arrangement::ArrangeParams;
using arrangement::ArrangePolygon;
using arrangement::ArrangePolygons;

// A cap on a stem over a base of the same size. The cap overhangs the base on every side, so its
// branches leave the part and come down to the bed outside its outline, as under the SV08 tensioner
// seats' roofs.
TriangleMesh capital(float height)
{
    TriangleMesh base = make_cube(40, 40, 4);
    TriangleMesh stem = make_cube(10, 10, height);
    TriangleMesh cap  = make_cube(40, 40, 4);
    stem.translate(15.f, 15.f, 0.f);
    cap.translate(0.f, 0.f, height - 4.f);
    base.merge(stem);
    base.merge(cap);
    return base;
}

// The support and brim of the CORE One L jobs that met on layer 0 (2026-12), on a 300 mm bed.
DynamicPrintConfig arrange_tree_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_support",                       1 },
        { "support_type",                         "tree(auto)" },
        { "support_style",                        "tree_hybrid" },
        { "support_threshold_angle",              30 },
        { "tree_support_branch_diameter",         3 },
        { "tree_support_branch_diameter_organic", 2 },
        { "tree_support_branch_diameter_angle",   5 },
        { "tree_support_auto_brim",               1 },
        { "support_object_xy_distance",           0.3 },
        { "support_object_first_layer_gap",       0.2 },
        { "raft_first_layer_expansion",           3.5 },
        { "tree_support_wall_count",              2 },
        { "support_base_pattern",                 "rectilinear" },
        { "support_base_pattern_spacing",         2 },
        { "support_top_z_distance",               0.25 },
        { "support_interface_spacing",            0.2 },
        { "support_line_width",                   0.4 },
        { "line_width",                           0.45 },
        { "initial_layer_line_width",             0.5 },
        { "brim_type",                            "outer_only" },
        { "brim_width",                           5 },
        { "brim_object_gap",                      0.1 },
        { "layer_height",                         0.2 },
        { "initial_layer_print_height",           0.2 },
        { "printable_area",                       "0x0,300x0,300x300,0x300" },
        { "skirt_loops",                          0 },
    });
    return config;
}

ModelInstance *add_part(Model &model, TriangleMesh &&mesh)
{
    ModelObject *object = model.add_object();
    object->name        = "part" + std::to_string(model.objects.size());
    object->add_volume(std::move(mesh));
    ModelInstance *instance = object->add_instance();
    object->ensure_on_bed();
    return instance;
}

// How far `support` reaches past `outline`, in mm.
double reach_past(const Polygons &support, const ExPolygon &outline)
{
    double reach = 0.;
    for (const Polygon &polygon : support)
        for (const Point &point : polygon.points) {
            if (outline.contains(point))
                continue;
            double distance = std::numeric_limits<double>::max();
            for (const Line &line : outline.contour.lines())
                distance = std::min(distance, line.distance_to(point));
            reach = std::max(reach, unscaled(distance));
        }
    return reach;
}

} // namespace

TEST_CASE("Arrange sizes a part's tree support by its overhang, height and style", "[TreeSupport][Arrange]")
{
    DynamicPrintConfig config = arrange_tree_config();
    Model              model;
    ModelInstance     *block = add_part(model, make_cube(20, 20, 20));
    ModelInstance     *tall  = add_part(model, capital(40.f));
    ModelInstance     *low   = add_part(model, capital(12.f));
    auto reach = [&config](ModelInstance *instance) { return get_instance_arrange_poly(instance, config).tree_support_reach; };

    // A block has nothing to support, so only its brim reaches past it, mirrored or not; taller parts
    // grow wider branches.
    CHECK(reach(block) == 0.);
    CHECK_THAT(get_instance_arrange_poly(block, config).brim_extent, WithinRel(5.1, 1e-9));
    block->set_mirror(Vec3d(-1., 1., 1.)); // turns the faces' winding round, not the way they face
    CHECK(reach(block) == 0.);
    CHECK(reach(low) > 0.);
    CHECK(reach(low) < reach(tall));

    SECTION("hybrid grows its first layer by the first-layer expansion, slim does not")
    {
        const double hybrid = reach(tall);
        config.set_deserialize_strict({ { "raft_first_layer_expansion", 0 } });
        CHECK_THAT(hybrid - reach(tall), WithinRel(3.5, 1e-9));
        config.set_deserialize_strict({ { "support_style", "tree_slim" } });
        const double slim = reach(tall);
        config.set_deserialize_strict({ { "raft_first_layer_expansion", 3.5 } });
        CHECK(reach(tall) == slim);
    }
    SECTION("organic, the default style, grows by the expansion and draws no brim disc")
    {
        for (const char *style : { "organic", "default" }) {
            INFO("support_style " << style);
            config.set_deserialize_strict({ { "support_style", style } });
            const double organic = reach(tall);
            config.set_deserialize_strict({ { "tree_support_auto_brim", 0 }, { "tree_support_brim_width", 10 } });
            CHECK(reach(tall) == organic);
            config.set_deserialize_strict({ { "raft_first_layer_expansion", 0 } });
            CHECK_THAT(organic - reach(tall), WithinRel(3.5, 1e-9));
            config.set_deserialize_strict({ { "tree_support_auto_brim", 1 }, { "raft_first_layer_expansion", 3.5 } });
        }
    }
    SECTION("support forced on the first layers or a tilted bed counts as an overhang")
    {
        config.set_deserialize_strict({ { "enforce_support_layers", 3 } });
        CHECK(reach(block) > 0.);
        config.set_deserialize_strict({ { "enforce_support_layers", 0 }, { "build_plate_tilt_x", 10 } });
        CHECK(reach(block) > 0.);
    }
    SECTION("a sharp tail counts as an overhang")
    {
        // A steep cone hanging tip down beside a block: no face is shallow enough to count, but the
        // tip starts in mid-air.
        TriangleMesh part = make_cube(20, 20, 40);
        TriangleMesh cone = make_cone(5, 20);
        cone.rotate_x(float(PI));
        cone.translate(22.f, 10.f, 39.f);
        part.merge(cone);
        CHECK(reach(add_part(model, std::move(part))) > 0.);
    }
}

TEST_CASE("Arrange looks for overhangs when auto spacing uses them, once per rotation", "[TreeSupport][Arrange]")
{
    const DynamicPrintConfig config = arrange_tree_config();
    Model                    model;
    ModelInstance           *first  = add_part(model, capital(40.f));
    ModelObject             *object = first->get_object();
    ModelInstance           *moved  = object->add_instance(*first);
    ModelInstance           *turned = object->add_instance(*first);
    moved->set_offset(moved->get_offset() + Vec3d(60., 0., 0.));
    turned->set_rotation(Z, PI / 2.);

    OverhangLookup by_layer = overhang_lookup(ArrangeParams{});
    CHECK(get_instance_arrange_poly(first, config, &by_layer).tree_support_reach > 0.);
    CHECK(get_instance_arrange_poly(moved, config, &by_layer).tree_support_reach > 0.);
    CHECK(by_layer.seen.size() == 1);
    CHECK(get_instance_arrange_poly(turned, config, &by_layer).tree_support_reach > 0.);
    CHECK(by_layer.seen.size() == 2);

    // A set spacing or printing by object never reads it.
    ArrangeParams by_object;
    by_object.is_seq_print = true;
    for (const ArrangeParams &params : { ArrangeParams{ Slic3r::scaled(10.) }, by_object }) {
        OverhangLookup unused = overhang_lookup(params);
        CHECK(get_instance_arrange_poly(first, config, &unused).tree_support_reach == 0.);
        CHECK(unused.seen.empty());
    }
}

TEST_CASE("Arrange keeps its old allowances for normal support, no support and a raft", "[TreeSupport][Arrange]")
{
    DynamicPrintConfig config = arrange_tree_config();
    Model              model;
    ModelInstance     *part = add_part(model, capital(40.f));

    SECTION("normal support")
    {
        config.set_deserialize_strict({ { "support_type", "normal(auto)" } });
        const ArrangePolygon ap = get_instance_arrange_poly(part, config);
        CHECK_FALSE(ap.has_tree_support);
        CHECK(ap.brim_width == 6.);
        CHECK(ap.tree_support_reach == 0.);
    }
    SECTION("no support")
    {
        config.set_deserialize_strict({ { "enable_support", 0 } });
        const ArrangePolygon ap = get_instance_arrange_poly(part, config);
        CHECK_FALSE(ap.has_tree_support);
        CHECK(ap.brim_width == 1.);
        CHECK(ap.tree_support_reach == 0.);
    }
    SECTION("on a raft every part keeps 12 mm beside tree support")
    {
        config.set_deserialize_strict({ { "raft_layers", 3 } });
        const ArrangePolygon tree = get_instance_arrange_poly(part, config);
        CHECK(tree.has_tree_support);
        CHECK(tree.tree_support_reach == 12.);
        CHECK(tree.brim_extent == 0.);
        config.set_deserialize_strict({ { "enable_support", 0 } });
        CHECK(get_instance_arrange_poly(part, config).tree_support_reach == 12.);
    }
}

// Auto spacing kept a fixed 12 mm a side for tree support, and tall parts' first-layer branches reached
// past it into each other (SV08 C3 Z upgrade on the CORE One L, 2026-12-06: "Conflicts of G-code paths
// ... layer 0"). Two capitals and a plate, arranged with Spacing 0 as the arrange job does.
TEST_CASE("Auto-arranged tree supports keep clear of their neighbours on the first layer", "[TreeSupport][Arrange]")
{
    const char *style = GENERATE("tree_hybrid", "organic");
    INFO("support_style " << style);
    DynamicPrintConfig config = arrange_tree_config();
    config.set_deserialize_strict({ { "support_style", style } });
    Model                    model;
    add_part(model, capital(40.f));
    add_part(model, capital(40.f));
    add_part(model, make_cube(40, 40, 3));

    ArrangePolygons items;
    for (ModelObject *object : model.objects)
        items.push_back(get_instance_arrange_poly(object->instances.front(), config));
    ArrangeParams params;
    params.progressind = [](unsigned, std::string) {};
    arrangement::update_arrange_params(params, &config, items);
    arrangement::update_selected_items_inflation(items, &config, params);
    arrangement::arrange(items, {}, get_shrink_bedpts(&config, params), params);
    for (ArrangePolygon &ap : items) {
        REQUIRE(ap.bed_idx == 0);
        ap.apply();
    }

    Slic3r::Print print;
    for (ModelObject *object : model.objects)
        print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();

    CHECK_FALSE(print.get_conflict_result().has_value());

    // Each part's first layer where it stands: the part, its support and its brim. The print holds its
    // own copy of the model, with the same object ids.
    auto index_of = [&model](const ModelObject *copy) {
        const auto it = std::find_if(model.objects.begin(), model.objects.end(),
                                     [copy](const ModelObject *mo) { return mo->id() == copy->id(); });
        REQUIRE(it != model.objects.end());
        return size_t(it - model.objects.begin());
    };
    std::vector<ExPolygons> first_layer(model.objects.size());
    size_t                  capitals = 0;
    for (const PrintObject *object : print.objects())
        for (const PrintInstance &instance : object->instances()) {
            const size_t idx  = index_of(instance.model_instance->get_object());
            ExPolygons   part = object->layers().front()->lslices;
            Polygons     support;
            if (!object->support_layers().empty() && object->support_layers().front()->print_z < 0.2 + EPSILON)
                support = object->support_layers().front()->support_fills.polygons_covered_by_width();
            for (ExPolygon &expoly : part)
                expoly.translate(instance.shift);
            for (Polygon &polygon : support)
                polygon.translate(instance.shift);
            if (idx < 2) {
                // A capital: its branches come down outside its outline, further than the old 12 mm.
                const double reach = reach_past(support, items[idx].transformed_poly());
                INFO("capital support reaches " << reach << " mm past its outline");
                CHECK(reach > 12.);
                CHECK(reach <= items[idx].tree_support_reach);
                ++capitals;
            }
            first_layer[idx] = union_ex(part, support);
            REQUIRE_FALSE(first_layer[idx].empty());
        }
    REQUIRE(capitals == 2);
    // Brims are kept per object, already where the instance stands.
    for (const PrintObject *object : print.objects())
        append(first_layer[index_of(object->model_object())], union_ex(print.get_brimMap()[object->id()].polygons_covered_by_width()));
    for (size_t a = 0; a < first_layer.size(); ++a)
        for (size_t b = a + 1; b < first_layer.size(); ++b) {
            INFO("parts " << a << " and " << b);
            CHECK(intersection_ex(first_layer[a], first_layer[b]).empty());
        }
}

// Hybrid tree support grows its first layer by raft_first_layer_expansion after the support was clipped to
// the bed, so the grown footprint must be clipped again.
TEST_CASE("Hybrid tree support first layer expansion stays on the bed", "[TreeSupport][Regression]")
{
    const double bed_max_x = 56.;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "printable_area",             "0x0,56x0,56x100,0x100" },
        { "enable_support",             1 },
        { "support_type",               "tree(auto)" },
        { "support_style",              "tree_hybrid" },
        { "raft_layers",                0 },
        { "raft_first_layer_expansion", 5 },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
    });
    // A block with a ledge that overhangs to 2 mm from the bed's right edge, closer than the expansion.
    TriangleMesh block = make_cube(20, 40, 8);
    TriangleMesh ledge = make_cube(9.1, 40, 1.9);
    block.translate(25.f, 30.f, 0.f);
    // The ledge overlaps the block rather than touching it; a coplanar join slices ambiguously.
    ledge.translate(44.9f, 30.f, 6.f);
    block.merge(ledge);

    Slic3r::Print print;
    Slic3r::Model model;
    Slic3r::Test::init_print(std::vector<TriangleMesh>{ std::move(block) }, print, model, config, nullptr, false);
    print.process();

    const PrintObject *object = print.objects().front();
    REQUIRE(!object->support_layers().empty());
    Points first_layer;
    object->support_layers().front()->support_fills.collect_points(first_layer);
    REQUIRE(!first_layer.empty());
    const Point shift = object->instances().front().shift;
    double max_x = 0.;
    for (const Point &pt : first_layer)
        max_x = std::max(max_x, unscale<double>(pt.x() + shift.x()));
    // Without the expansion the support stops near the ledge's edge at 54 mm, so this shows the expansion ran.
    REQUIRE(max_x > 55.);
    CHECK(max_x <= bed_max_x);
}
