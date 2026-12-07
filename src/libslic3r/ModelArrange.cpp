#include "ModelArrange.hpp"

#include <cstddef>
#include <cmath>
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

// Tinman: whether an instance will get support. It does if a part of it faces down more steeply than
// the support threshold allows (with a margin; 60 degrees from horizontal for the automatic threshold)
// above the first layer, or if it has a support enforcer, painted support or a negative volume, whose
// cut faces this check cannot see.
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
        for (const stl_triangle_vertex_indices &face : its.indices) {
            const Vec3f a = m * its.vertices[face(0)], b = m * its.vertices[face(1)], c = m * its.vertices[face(2)];
            if (std::max({a.z(), b.z(), c.z()}) <= first_layer_height)
                continue; // on the bed
            const Vec3f normal = sign * (b - a).cross(c - a);
            if (normal.z() < max_nz * normal.norm())
                return true;
        }
    }
    return false;
}

// Tinman: how far an object's first-layer tree support can reach past its convex outline.
// TreeSupport keeps a branch of radius r at least r plus the XY distance from the model, so a branch's
// centre stays within that of the outline, and draws it on the first layer with its brim: a disc of up
// to 12 mm radius with the automatic brim (MAX_BRANCH_RADIUS_FIRST_LAYER), r + the brim width otherwise.
// r grows from the branch radius towards the bed by the diameter angle, at most 10 mm (MAX_BRANCH_RADIUS)
// except on organic trees, whose base is 3.75 mm or more. One more millimetre covers a moving branch's
// stretched disc and rounding.
static double tree_support_reach(ModelObject &obj, const DynamicPrintConfig &config, double height)
{
    auto value = [&](const char *key) {
        const auto *opt = obj.get_config_value<ConfigOptionFloat>(config, key);
        return opt != nullptr ? opt->value : 0.;
    };
    const auto  *style    = obj.get_config_value<ConfigOptionEnum<SupportMaterialStyle>>(config, "support_style");
    const bool   organic  = style == nullptr || style->value == smsDefault || style->value == smsTreeOrganic;
    const double diameter = std::max(value("tree_support_branch_diameter"), value("tree_support_branch_diameter_organic"));
    const double base     = std::max(0.4, diameter / 2.);
    const double angle    = Geometry::deg2rad(std::clamp(value("tree_support_branch_diameter_angle"), 0., 45.));
    double       r        = base + std::max(0., height - base) * std::tan(angle);
    r                     = organic ? std::max(r, 3.75) : std::min(r, 10.);
    const auto  *auto_brim          = obj.get_config_value<ConfigOptionBool>(config, "tree_support_auto_brim");
    const double first_layer_radius = auto_brim == nullptr || auto_brim->value ? std::max(12., r + 2.) :
                                                                                 r + value("tree_support_brim_width");
    const double xy = std::max(value("support_object_xy_distance"), value("support_object_first_layer_gap"));
    return xy + r + first_layer_radius + 1.;
}

ArrangePolygon get_instance_arrange_poly(ModelInstance* instance, const Slic3r::DynamicPrintConfig& config)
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

    // Tinman: the first layer's reach past the outline, for auto spacing beside tree support. On a raft
    // the first layer is the raft, so tree support keeps the old fixed allowance there.
    const auto *raft = obj->get_config_value<ConfigOptionInt>(config, "raft_layers");
    if (raft != nullptr && raft->value > 0) {
        if (ap.has_tree_support)
            ap.tree_support_reach = ap.brim_width / 2;
        return ap;
    }
    const auto *brim_type = obj->get_config_value<ConfigOptionEnum<BrimType>>(config, "brim_type");
    const auto *brim      = obj->get_config_value<ConfigOptionFloat>(config, "brim_width");
    const auto *brim_gap  = obj->get_config_value<ConfigOptionFloat>(config, "brim_object_gap");
    if (brim_type != nullptr && brim_type->value != btNoBrim && brim_type->value != btInnerOnly && brim != nullptr)
        ap.brim_extent = brim->value + (brim_gap != nullptr ? brim_gap->value : 0.);
    if (ap.has_tree_support) {
        const auto *threshold   = obj->get_config_value<ConfigOptionInt>(config, "support_threshold_angle");
        const auto *first_layer = config.option<ConfigOptionFloat>("initial_layer_print_height");
        if (instance_has_overhang(*obj, *instance, threshold != nullptr ? threshold->value : 0,
                                  first_layer != nullptr ? first_layer->value : 0.2))
            ap.tree_support_reach = tree_support_reach(*obj, config, std::max(0., bbox.max.z()));
    }
    return ap;
}

} // namespace Slic3r
