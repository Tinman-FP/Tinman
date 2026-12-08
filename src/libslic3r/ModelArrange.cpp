#include "ModelArrange.hpp"

#include <cstddef>
#include <cmath>
#include <limits>
#include <array>
#include <vector>
#include <algorithm>
#include <iterator>
#include <libslic3r/Model.hpp>
#include <libslic3r/Geometry/ConvexHull.hpp>
#include <libslic3r/Print.hpp>
#include "Arrange.hpp"
#include <utility>
#include "Config.hpp"
#include <set>
#include <string>
#include "Point.hpp"
#include "PrintConfig.hpp"
#include "BoundingBox.hpp"
#include "Geometry.hpp"
#include "ExPolygon.hpp"
#include "Polygon.hpp"
#include "libslic3r.h"

namespace Slic3r {

arrangement::ArrangePolygons get_arrange_polys(const Model &model, ModelInstancePtrs &instances)
{
    size_t count = 0;
    for (auto obj : model.objects) count += obj->instances.size();

    ArrangePolygons input;
    input.reserve(count);
    instances.clear(); instances.reserve(count);
    ArrangePolygon ap;
    for (ModelObject *mo : model.objects)
        for (ModelInstance *minst : mo->instances) {
            minst->get_arrange_polygon(&ap);
            // ModelInstance::get_arrange_polygon leaves bed_idx at its UNARRANGED
            // default; seed it to bed 0 (as get_instance_arrange_poly does) so the
            // nester treats the item as placeable instead of returning it unplaced.
            ap.bed_idx = 0;
            input.emplace_back(ap);
            instances.emplace_back(minst);
        }

    return input;
}

bool apply_arrange_polys(ArrangePolygons &input, ModelInstancePtrs &instances, VirtualBedFn vfn)
{
    bool ret = true;

    for(size_t i = 0; i < input.size(); ++i) {
        if (input[i].bed_idx != 0) { ret = false; if (vfn) vfn(input[i]); }
        if (input[i].bed_idx >= 0)
            instances[i]->apply_arrange_result(input[i].translation.cast<double>(),
                                               input[i].rotation);
    }

    return ret;
}

Slic3r::arrangement::ArrangePolygon get_arrange_poly(const Model &model)
{
    ArrangePolygon ap;
    Points &apts = ap.poly.contour.points;
    for (const ModelObject *mo : model.objects)
        for (const ModelInstance *minst : mo->instances) {
            ArrangePolygon obj_ap;
            minst->get_arrange_polygon(&obj_ap);
            ap.poly.contour.rotate(obj_ap.rotation);
            ap.poly.contour.translate(obj_ap.translation.x(), obj_ap.translation.y());
            const Points &pts = obj_ap.poly.contour.points;
            std::copy(pts.begin(), pts.end(), std::back_inserter(apts));
        }

    apts = std::move(Geometry::convex_hull(apts).points);
    return ap;
}

void duplicate(Model &model, Slic3r::arrangement::ArrangePolygons &copies, VirtualBedFn vfn)
{
    for (ModelObject *o : model.objects) {
        // make a copy of the pointers in order to avoid recursion when appending their copies
        ModelInstancePtrs instances = o->instances;
        o->instances.clear();
        for (const ModelInstance *i : instances) {
            for (arrangement::ArrangePolygon &ap : copies) {
                if (ap.bed_idx != 0) vfn(ap);
                ModelInstance *instance = o->add_instance(*i);
                Vec2d pos = unscale(ap.translation);
                instance->set_offset(instance->get_offset() + to_3d(pos, 0.));
            }
        }
        o->invalidate_bounding_box();
    }
}

void duplicate_objects(Model &model, size_t copies_num)
{
    for (ModelObject *o : model.objects) {
        // make a copy of the pointers in order to avoid recursion when appending their copies
        ModelInstancePtrs instances = o->instances;
        for (const ModelInstance *i : instances)
            for (size_t k = 2; k <= copies_num; ++ k)
                o->add_instance(*i);
    }
}

// Set up arrange polygon for a ModelInstance and Wipe tower
template<class T>
arrangement::ArrangePolygon get_arrange_poly(T obj, const Slic3r::DynamicPrintConfig& config)
{
    ArrangePolygon ap = obj.get_arrange_polygon(config);
    //BBS: always set bed_idx to 0 to use original transforms with no bed_idx
    //if this object is not arranged, it can keep the original transforms
    //ap.bed_idx        = ap.translation.x() / bed_stride_x(plater);
    ap.bed_idx = 0;
    ap.setter = [obj](const ArrangePolygon& p) {
        if (p.is_arranged()) {
            Vec2d t = p.translation.cast<double>();
            //BBS: change to sudoku-style computation, do it in partplate list
            //t.x() += p.bed_idx * bed_stride(plater);
            //t.x() += col * bed_stride_x(plater);
            //t.y() -= row * bed_stride_y(plater);
            T{ obj }.apply_arrange_result(t, p.rotation, p.itemid);
        }
    };

    return ap;
}

template<>
arrangement::ArrangePolygon get_arrange_poly(ModelInstance* inst, const Slic3r::DynamicPrintConfig& config)
{
    return get_arrange_poly(PtrWrapper{ inst },config);
}

// Tinman: whether TreeSupport will hold up part of an instance. It will where a face points down more
// steeply than the support threshold (+5 degrees; 60 degrees from horizontal on the automatic threshold)
// above the first layer, and under a sharp tail: a point lower than all round it, where part of the model
// starts in mid-air. A support enforcer, painted support or a negative volume, whose cut faces this check
// cannot see, count too.
static bool instance_has_overhang(const ModelObject &obj, const ModelInstance &instance, int threshold_deg, double first_layer_height)
{
    const double max_slope = threshold_deg > 0 ? std::min(threshold_deg + 5., 89.) : 60.;
    const float  max_nz    = float(-std::cos(Geometry::deg2rad(max_slope)));
    for (const ModelVolume *volume : obj.volumes) {
        if (volume->is_support_enforcer() || volume->is_negative_volume() || !volume->supported_facets.empty())
            return true;
        if (!volume->is_model_part())
            continue;
        const Transform3f           m    = (instance.get_matrix() * volume->get_matrix()).cast<float>();
        const float                 sign = m.linear().determinant() < 0.f ? -1.f : 1.f; // a mirror flips the winding
        const indexed_triangle_set &its  = volume->mesh().its;
        std::vector<Vec3f>          points(its.vertices.size());
        for (size_t i = 0; i < points.size(); ++i)
            points[i] = m * its.vertices[i];
        // How far the corners next to each corner rise above it, and whether a face down from it meets it.
        std::vector<float> rise(points.size(), std::numeric_limits<float>::max());
        std::vector<bool>  below(points.size(), false);
        for (const stl_triangle_vertex_indices &face : its.indices) {
            const Vec3f &a = points[face(0)], &b = points[face(1)], &c = points[face(2)];
            const Vec3f  normal = sign * (b - a).cross(c - a);
            if (normal.z() < max_nz * normal.norm() && std::max({a.z(), b.z(), c.z()}) > first_layer_height)
                return true;
            for (int k = 0; k < 3; ++k) {
                const float z = points[face(k)].z();
                rise[face(k)] = std::min(rise[face(k)], std::min(points[face((k + 1) % 3)].z(), points[face((k + 2) % 3)].z()) - z);
                if (normal.z() < 0.f)
                    below[face(k)] = true;
            }
        }
        for (size_t i = 0; i < points.size(); ++i)
            if (below[i] && rise[i] > float(EPSILON) && rise[i] < std::numeric_limits<float>::max() && points[i].z() > first_layer_height)
                return true;
    }
    return false;
}

// Tinman: whether TreeSupport will hold up part of an instance, looked up once per object and rotation.
static bool instance_needs_support(ModelObject &obj, const ModelInstance &instance, const DynamicPrintConfig &config, OverhangLookup *overhangs)
{
    // Support forced on the first layers, or a tilted bed, which turns walls into overhangs.
    const auto *enforced = obj.get_config_value<ConfigOptionInt>(config, "enforce_support_layers");
    const auto *tilt_x   = config.option<ConfigOptionFloat>("build_plate_tilt_x");
    const auto *tilt_y   = config.option<ConfigOptionFloat>("build_plate_tilt_y");
    if ((enforced != nullptr && enforced->value > 0) || (tilt_x != nullptr && tilt_x->value != 0.) || (tilt_y != nullptr && tilt_y->value != 0.))
        return true;
    const auto *threshold   = obj.get_config_value<ConfigOptionInt>(config, "support_threshold_angle");
    const auto *first_layer = config.option<ConfigOptionFloat>("initial_layer_print_height");
    auto        check       = [&]() {
        return instance_has_overhang(obj, instance, threshold != nullptr ? threshold->value : 0, first_layer != nullptr ? first_layer->value : 0.2);
    };
    if (overhangs == nullptr)
        return check();
    // Moving an instance across the bed changes nothing; turning, scaling or lifting it may.
    const Transform3d     &m = instance.get_matrix();
    std::array<double, 10> key{};
    for (int i = 0; i < 9; ++i)
        key[i] = m.linear()(i % 3, i / 3);
    key[9]                    = m.translation().z();
    const auto [it, inserted] = overhangs->seen.try_emplace({&obj, key}, false);
    if (inserted)
        it->second = check();
    return it->second;
}

// Tinman: how far an object's first-layer tree support can reach past its convex outline, the arrange
// polygon. A branch of radius r keeps a collision radius plus the XY distance off the model, so its centre
// stays that far outside the outline at most. r widens towards the bed by the diameter angle, here over
// the part's whole height.
// - Slim, strong and hybrid (TreeSupport::draw_circles()): r is at most 10 mm (MAX_BRANCH_RADIUS) and the
//   collision radius is r. The first layer is a disc of r + the tree brim width, or with the automatic brim
//   r + 0.5 * height / r but at least r + 2 and at most 12 mm (MAX_BRANCH_RADIUS_FIRST_LAYER). Hybrid
//   grows bases that touch its normal-support part by the first-layer expansion.
// - Organic, which every other style means for tree support (generate_tree_support_3D()): the base is at
//   least 3.75 mm, its collision radius rounds up by as much as half again (TreeModelVolumes::ceilRadius),
//   and generate_raft_base() grows the first layer by the first-layer expansion.
// One more millimetre covers a moving branch's stretched outline. Measured with the CORE One L settings
// (2026-12), 12 / 40 / 100 mm parts reach 7.3 / 14.1 / 22.3 mm (hybrid) and 8.7 / 13.1 / 26.1 mm
// (organic); these bounds give 12.1 / 18.6 / 26.8 and 14.2 / 16.1 / 29.2.
static double tree_support_reach(ModelObject &obj, const DynamicPrintConfig &config, double height)
{
    auto value = [&](const char *key) {
        const auto *opt = obj.get_config_value<ConfigOptionFloat>(config, key);
        return opt != nullptr ? opt->value : 0.;
    };
    const auto  *style_opt = obj.get_config_value<ConfigOptionEnum<SupportMaterialStyle>>(config, "support_style");
    const auto   style     = style_opt != nullptr ? style_opt->value : smsDefault;
    const double xy        = std::max(value("support_object_xy_distance"), value("support_object_first_layer_gap"));
    const double expansion = value("raft_first_layer_expansion");
    const double widening  = std::tan(Geometry::deg2rad(std::clamp(value("tree_support_branch_diameter_angle"), 0., 45.)));
    if (style != smsTreeSlim && style != smsTreeStrong && style != smsTreeHybrid) {
        const double r = std::max(3.75, value("tree_support_branch_diameter_organic") / 2. + height * widening);
        return xy + 1.5 * r + r + expansion + 1.;
    }
    const double base      = std::max(0.4, value("tree_support_branch_diameter") / 2.);
    const double r         = std::min(10., base + std::max(0., height - base) * widening);
    const auto  *auto_brim = obj.get_config_value<ConfigOptionBool>(config, "tree_support_auto_brim");
    const double disc      = auto_brim == nullptr || auto_brim->value ? std::max(r + 2., std::min(r + 0.5 * height / r, 12.)) :
                                                                        r + value("tree_support_brim_width");
    return xy + r + disc + (style == smsTreeHybrid ? expansion : 0.) + 1.;
}

ArrangePolygon get_instance_arrange_poly(ModelInstance* instance, const Slic3r::DynamicPrintConfig& config, OverhangLookup *overhangs)
{
    ArrangePolygon ap = get_arrange_poly(PtrWrapper{ instance }, config);

    //BBS: add temperature information
    if (config.has("curr_bed_type")) {
        ap.bed_temp = 0;
        ap.first_bed_temp = 0;
        BedType curr_bed_type = config.opt_enum<BedType>("curr_bed_type");

        const ConfigOptionInts* bed_opt = config.option<ConfigOptionInts>(get_bed_temp_key(curr_bed_type));
        if (bed_opt != nullptr)
            ap.bed_temp = bed_opt->get_at(ap.extrude_ids.front()-1);

        const ConfigOptionInts* bed_opt_1st_layer = config.option<ConfigOptionInts>(get_bed_temp_1st_layer_key(curr_bed_type));
        if (bed_opt_1st_layer != nullptr)
            ap.first_bed_temp = bed_opt_1st_layer->get_at(ap.extrude_ids.front()-1);
    }

    if (config.has("nozzle_temperature")) //get the print temperature
        ap.print_temp = config.opt_int("nozzle_temperature", ap.extrude_ids.front() - 1);
    if (config.has("nozzle_temperature_initial_layer")) //get the nozzle_temperature_initial_layer
        ap.first_print_temp = config.opt_int("nozzle_temperature_initial_layer", ap.extrude_ids.front() - 1);

    if (config.has("temperature_vitrification")) {
        ap.vitrify_temp = config.opt_int("temperature_vitrification", ap.extrude_ids.front() - 1);
    }

    // get filament temp types
    auto* filament_types_opt = dynamic_cast<const ConfigOptionStrings*>(config.option("filament_type"));
    if (filament_types_opt) {
        std::set<int> filament_temp_types;
        for (auto i : ap.extrude_ids) {
            std::string type_str = filament_types_opt->get_at(i-1);
            int temp_type = Print::get_filament_temp_type(type_str);
            filament_temp_types.insert(temp_type);
        }
        ap.filament_temp_type = Print::get_compatible_filament_type(filament_temp_types);
    }

    // get brim width
    auto obj = instance->get_object();

    ap.brim_width = 1.0;
    // For by-layer printing, need to shrink bed a little, so the support won't go outside bed.
    // We set it to 5mm because that's how much a normal support will grow by default.
    // normal support 5mm, other support 22mm, no support 0mm
    auto supp_type_ptr = obj->get_config_value<ConfigOptionBool>(config, "enable_support");
    auto support_type_ptr = obj->get_config_value<ConfigOptionEnum<SupportType>>(config, "support_type");
    auto support_type = support_type_ptr->value;
    auto enable_support = supp_type_ptr->getBool();
    int support_int = support_type_ptr->getInt();

    if (enable_support && (support_type == stNormalAuto || support_type == stNormal))
        ap.brim_width = 6.0;
    else if (enable_support) {
        ap.brim_width = 24.0; // 2*MAX_BRANCH_RADIUS_FIRST_LAYER
        ap.has_tree_support = true;
    }

    const BoundingBoxf3 bbox = obj->instance_convex_hull_bounding_box(instance);
    ap.height = bbox.size().z();
    ap.z_min = bbox.min.z();
    ap.z_max = bbox.max.z();
    ap.has_z_range = bbox.defined;
    ap.name = obj->name;

    // Tinman: the first layer's reach past the outline, for auto spacing beside tree support (see
    // auto_inflation() in Arrange.cpp). On a raft the first layer is the raft, and every part keeps the
    // old fixed 12 mm beside tree support.
    const auto *raft = obj->get_config_value<ConfigOptionInt>(config, "raft_layers");
    if (raft != nullptr && raft->value > 0) {
        ap.tree_support_reach = 12.;
        return ap;
    }
    const auto *brim_type = obj->get_config_value<ConfigOptionEnum<BrimType>>(config, "brim_type");
    const auto *brim      = obj->get_config_value<ConfigOptionFloat>(config, "brim_width");
    const auto *brim_gap  = obj->get_config_value<ConfigOptionFloat>(config, "brim_object_gap");
    if (brim_type != nullptr && brim_type->value != btNoBrim && brim_type->value != btInnerOnly && brim != nullptr)
        ap.brim_extent = brim->value + (brim_gap != nullptr ? brim_gap->value : 0.);
    if (ap.has_tree_support && (overhangs == nullptr || overhangs->wanted) && instance_needs_support(*obj, *instance, config, overhangs))
        ap.tree_support_reach = tree_support_reach(*obj, config, std::max(0., bbox.max.z()));
    return ap;
}

} // namespace Slic3r
