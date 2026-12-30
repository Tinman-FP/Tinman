#include "calib.hpp"
#include "GCode/BeltKinematics.hpp"
#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "Polygon.hpp"
#include "Triangulation.hpp"
#include "admesh/stl.h"
#include "Config.hpp"
#include "Extruder.hpp"
#include "FibreSeekMaterials.hpp"
#include "Flow.hpp"
#include "GCodeWriter.hpp"
#include "GCode/GCodeProcessor.hpp"
#include "CustomGCode.hpp"
#include "Model.hpp"
#include "GCode.hpp"
#include "PrintConfig.hpp"
#include <algorithm>
#include <iterator>
#include "Point.hpp"
#include "TriangleMesh.hpp"
#include "TriangleMeshSlicer.hpp"
#include "TriangleSelector.hpp"
#include "libslic3r.h"
#include <cmath>
#include <string>
#include <sstream>
#include <math.h>
#include <iomanip>
#include <vector>
#include <cstddef>
#include <memory>
#include <utility>
#include "clonable_ptr.hpp"
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r {

// Saved by name, not number, so a calibration Orca adds upstream can't shift the saved ones.
static const std::pair<CalibMode, const char *> calib_mode_names[] = {
    {CalibMode::Calib_PA_Line, "pa_line"},
    {CalibMode::Calib_PA_Pattern, "pa_pattern"},
    {CalibMode::Calib_PA_Tower, "pa_tower"},
    {CalibMode::Calib_Auto_PA_Line, "auto_pa_line"},
    {CalibMode::Calib_Flow_Rate, "flow_rate"},
    {CalibMode::Calib_Temp_Tower, "temp_tower"},
    {CalibMode::Calib_Vol_speed_Tower, "volumetric_speed_tower"},
    {CalibMode::Calib_VFA_Tower, "vfa_tower"},
    {CalibMode::Calib_Retraction_tower, "retraction_tower"},
    {CalibMode::Calib_Input_shaping_freq, "input_shaping_frequency"},
    {CalibMode::Calib_Input_shaping_damp, "input_shaping_damping"},
    {CalibMode::Calib_Cornering, "cornering"},
    {CalibMode::Calib_Adaptive_PA_Check, "adaptive_pa_check"},
};

std::string calib_params_to_json(const Calib_Params &params)
{
    const auto named = std::find_if(std::begin(calib_mode_names), std::end(calib_mode_names),
                                    [&params](const auto &entry) { return entry.first == params.mode; });
    if (named == std::end(calib_mode_names))
        return {};
    nlohmann::json j;
    j["mode"]                = named->second;
    j["extruder_id"]         = params.extruder_id;
    j["start"]               = params.start;
    j["end"]                 = params.end;
    j["step"]                = params.step;
    j["print_numbers"]       = params.print_numbers;
    j["freq_start_x"]        = params.freqStartX;
    j["freq_end_x"]          = params.freqEndX;
    j["freq_start_y"]        = params.freqStartY;
    j["freq_end_y"]          = params.freqEndY;
    j["test_model"]          = params.test_model;
    j["shaper_type"]         = params.shaper_type;
    j["accelerations"]       = params.accelerations;
    j["speeds"]              = params.speeds;
    j["vfa_layer_height"]    = params.vfa_layer_height;
    j["nozzle_based_resize"] = params.nozzle_based_resize;
    return j.dump();
}

bool calib_params_from_json(const std::string &json, Calib_Params &params)
{
    const nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
    if (!j.is_object() || !j.contains("mode") || !j["mode"].is_string())
        return false;
    const std::string mode = j["mode"].get<std::string>();
    const auto named = std::find_if(std::begin(calib_mode_names), std::end(calib_mode_names),
                                    [&mode](const auto &entry) { return mode == entry.second; });
    if (named == std::end(calib_mode_names))
        return false;
    Calib_Params read;
    read.mode = named->first;
    try {
        read.extruder_id         = j.value("extruder_id", read.extruder_id);
        read.start               = j.value("start", read.start);
        read.end                 = j.value("end", read.end);
        read.step                = j.value("step", read.step);
        read.print_numbers       = j.value("print_numbers", read.print_numbers);
        read.freqStartX          = j.value("freq_start_x", read.freqStartX);
        read.freqEndX            = j.value("freq_end_x", read.freqEndX);
        read.freqStartY          = j.value("freq_start_y", read.freqStartY);
        read.freqEndY            = j.value("freq_end_y", read.freqEndY);
        read.test_model          = j.value("test_model", read.test_model);
        read.shaper_type         = j.value("shaper_type", read.shaper_type);
        read.accelerations       = j.value("accelerations", read.accelerations);
        read.speeds              = j.value("speeds", read.speeds);
        read.vfa_layer_height    = j.value("vfa_layer_height", read.vfa_layer_height);
        read.nozzle_based_resize = j.value("nozzle_based_resize", read.nozzle_based_resize);
    } catch (const nlohmann::json::exception &) {
        return false;
    }
    params = read;
    return true;
}

int calibration_step_count(double start, double end, double step)
{
    if (!std::isfinite(start) || !std::isfinite(end) || !std::isfinite(step) || step <= 0.)
        throw std::invalid_argument("Calibration requires a finite range and positive step");
    const double intervals = std::abs(end - start) / step;
    if (!std::isfinite(intervals) || intervals > std::numeric_limits<int>::max() - 1.)
        throw std::invalid_argument("Calibration has too many steps");
    return static_cast<int>(std::floor(intervals + 1e-5)) + 1;
}

float calibration_value_for_layer(float start, float end, float step, int layer_index, unsigned layer_count)
{
    if (layer_index <= 0 || layer_count <= 1)
        return start;
    if (step > 0.f) {
        const int bands = calibration_step_count(start, end, step);
        // Divide by the layer count, not count - 1, to keep all 25-layer VFA blocks aligned.
        const int band = static_cast<int>(std::min<double>(bands - 1,
            std::floor(static_cast<double>(layer_index) * bands / layer_count)));
        return std::clamp(start + (end >= start ? 1.f : -1.f) * band * step,
                          std::min(start, end), std::max(start, end));
    }
    // Preserve the existing continuous calibration ramp's first two layers.
    if (layer_index <= 1)
        return start;
    const float ratio = std::min(1.f, layer_index / (layer_count - 1.f));
    return start + ratio * (end - start);
}

// Tinman: the band used to come from the layer's top, floor(z - 0.4). z is a sum of layer heights, so a top at
// 1.4, 2.4 … mm fell either side of the boundary, giving 4- and 6-layer bands (INDX report, 2026-11-21).
double retraction_tower_length(double start, double step, double z, double layer_height)
{
    return start + std::floor(std::max(0.0, z - 0.5 * layer_height - 0.4)) * step;
}

// Tinman: nothing on the printed tower showed where a band starts (the model's one-layer 0.3 mm jog at each band's
// last layer can't be seen), so it was graded by measuring a photo against the G-code (K2 Plus report, 2026-12-07).
// The notches sit on the pillars' outer sides, so they show in the silhouette of a front or back photo and stay
// clear of the strings between the pillars.
std::vector<RetractionTowerMark> retraction_tower_marks(double tower_height)
{
    std::vector<RetractionTowerMark> marks;
    for (int band = 1; 0.4 + band < tower_height - EPSILON; ++band)
        marks.push_back({0.4 + band, band, band % 5 == 0 ? 1. : 0.6});
    return marks;
}

bool add_retraction_tower_marks(ModelObject &tower)
{
    const indexed_triangle_set parts = tower.raw_indexed_triangle_set();
    if (parts.indices.empty())
        return false;
    const BoundingBoxf3 bbox = bounding_box(parts);
    // The pillars where their wall is plain: the middle of the first band above the base.
    const ExPolygons pillars = slice_mesh_ex(parts, {float(bbox.min.z() + 0.8)}).front();
    if (pillars.size() != 2) {
        BOOST_LOG_TRIVIAL(warning) << "Retraction tower: found " << pillars.size() << " pillars instead of 2, so no band marks";
        return false;
    }
    BoundingBoxf boxes[2];
    for (int i = 0; i < 2; ++i) {
        const BoundingBox extents = get_extents(pillars[i]);
        boxes[i]                  = BoundingBoxf(unscale(extents.min), unscale(extents.max));
    }
    const Vec2d apart = boxes[1].center() - boxes[0].center();
    // Along the axis the pillars stand apart on, each is marked on its far side; the notch spans it across the other.
    const int axis   = std::abs(apart.x()) >= std::abs(apart.y()) ? 0 : 1;
    const int across = 1 - axis;
    // Reaching this far outside the wall, the notches cut it cleanly.
    const double margin = 0.5;

    indexed_triangle_set marks;
    for (int i = 0; i < 2; ++i) {
        const double outward = (i == 1) == (apart[axis] > 0.) ? 1. : -1.;
        const double wall    = outward > 0. ? boxes[i].max[axis] : boxes[i].min[axis];
        for (const RetractionTowerMark &mark : retraction_tower_marks(bbox.size().z())) {
            // Profile points (depth into the wall, height above the band start), swept across the pillar.
            std::vector<Vec3f> points;
            for (const double side : {boxes[i].min[across] - margin, boxes[i].max[across] + margin})
                for (const Vec2d &p : {Vec2d(-margin, 0.), Vec2d(mark.depth, 0.), Vec2d(0., mark.depth), Vec2d(-margin, mark.depth)}) {
                    Vec3d point;
                    point[axis]   = wall - outward * p.x();
                    point[across] = side;
                    point.z()     = bbox.min.z() + mark.z + p.y();
                    points.emplace_back(point.cast<float>());
                }
            its_merge(marks, its_convex_hull(points));
        }
    }
    if (marks.indices.empty())
        return false;

    // The seam placer counts a negative volume in its visibility, so the marks would pull the aligned seam off the
    // ridge the model keeps it on, facing the other pillar, and onto the notched side: every travel the test strings
    // on would get longer. Painting that ridge as a seam enforcer keeps the seam where the plain tower has it.
    const Vec2d toward[2] = {apart.normalized(), -apart.normalized()};
    Vec2d       ridge[2];
    for (int i = 0; i < 2; ++i) {
        double reach = -std::numeric_limits<double>::max();
        for (const Point &point : pillars[i].contour.points)
            if (const double along = unscale(point).dot(toward[i]); along > reach) {
                reach    = along;
                ridge[i] = unscale(point);
            }
    }
    for (ModelVolume *part : tower.volumes) {
        if (!part->is_model_part())
            continue;
        const Transform3d           matrix = part->get_matrix();
        const indexed_triangle_set &its    = part->mesh().its;
        TriangleSelector            selector(part->mesh());
        bool                        painted = false;
        for (int facet = 0; facet < int(its.indices.size()); ++facet) {
            Vec3d corners[3];
            for (int k = 0; k < 3; ++k)
                corners[k] = matrix * its.vertices[its.indices[facet][k]].cast<double>();
            const Vec2d centre = ((corners[0] + corners[1] + corners[2]) / 3.).head<2>();
            const Vec2d normal = (corners[1] - corners[0]).cross(corners[2] - corners[0]).normalized().head<2>();
            for (int i = 0; i < 2; ++i)
                if ((centre - ridge[i]).norm() < 0.4 && normal.dot(toward[i]) > 0.5) {
                    selector.set_facet(facet, EnforcerBlockerType::ENFORCER);
                    painted = true;
                }
        }
        if (painted)
            part->seam_facets.set(selector);
    }

    ModelVolume *volume = tower.add_volume(TriangleMesh(std::move(marks)), ModelVolumeType::NEGATIVE_VOLUME);
    volume->name        = "Band marks";
    return true;
}

// Tinman: calibrations used to set their own brim on the object, so a profile's 30 mm brim for a warping
// material printed as 5 mm on the temperature tower and as 6 mm ears on the PA tower (CORE One L reports,
// 2026-11-21 and 2026-11-23).
CalibrationBrim calibration_brim(BrimType calib_type, double calib_width, const DynamicPrintConfig &print_config)
{
    const auto *type  = print_config.option<ConfigOptionEnum<BrimType>>("brim_type");
    const auto *width = print_config.option<ConfigOptionFloat>("brim_width");
    if (type == nullptr || width == nullptr || width->value <= calib_width)
        return {calib_type, calib_width};
    switch (type->value) {
    case btOuterOnly:
    case btOuterAndInner:
        return {(type->value == btOuterAndInner || calib_type == btOuterAndInner) ? btOuterAndInner : btOuterOnly, width->value};
    case btEar:
    case btLeadingEdgeOnly: return {calib_type, width->value};
    // Auto brim sizes itself and ignores brim_width; painted, inner-only and no brim give no outer width.
    default: return {calib_type, calib_width};
    }
}

double cap_speed_at_max_volumetric_speed(double speed, double mm3_per_mm, double max_volumetric_speed)
{
    if (max_volumetric_speed <= 0. || mm3_per_mm <= 0. || speed * mm3_per_mm <= max_volumetric_speed)
        return speed;
    return std::floor(max_volumetric_speed / mm3_per_mm);
}

// Tinman: the calibrations change the filament open for editing, but their objects printed with filament 1. On the INDX
// and the K2 Plus the changes went into a filament the test didn't print with (reports, 2026-11-19 and 2026-11-23).
std::optional<size_t> calibration_filament_slot(const std::vector<std::string> &slot_presets, const std::string &edited_preset,
                                                int editor_slot)
{
    if (editor_slot >= 0 && size_t(editor_slot) < slot_presets.size() && slot_presets[editor_slot] == edited_preset)
        return size_t(editor_slot);
    const auto it = std::find(slot_presets.begin(), slot_presets.end(), edited_preset);
    if (it == slot_presets.end())
        return std::nullopt;
    return size_t(it - slot_presets.begin());
}

// Tinman: the chats tuning filaments built these tests by hand, because the Calibration menu had none
// of them (K2 Plus, Qidi Plus4, CORE One L and INDX reports, 2026-11-17 to 2026-11-25).
std::vector<TuningGuidePart> tuning_guide_parts(TuningGuideTest test, const BoundingBoxf &bed, const FullBedFirstLayerSetup &full_bed,
                                                double top_surface_speed)
{
    const std::string dir = "calib/tuning_guide/";
    const Vec2d       mid = bed.center();
    // Like every calibration object, a part prints without support whatever the profile says: the bridges and
    // overhangs of these tests are what they grade (Qidi Plus4 reports, 2026-11-25: its process has support on,
    // and the cooling plate needed it turned off by hand).
    auto part = [&mid](std::string file, std::string name, const Vec2d &from_mid = Vec2d::Zero()) {
        TuningGuidePart new_part{std::move(file), std::move(name), mid + from_mid, {}};
        new_part.settings.set_key_value("enable_support", new ConfigOptionBool(false));
        return new_part;
    };
    switch (test) {
    case TuningGuideTest::Benchy: return {part("handy_models/3DBenchy.drc", "3DBenchy")};
    case TuningGuideTest::FirstLayer: {
        // One square at the centre and, where the bed has room, one 20 mm in from each corner.
        constexpr double side = 40., inset = 20., gap = 5.;
        const std::string file = dir + "first_layer_square.stl";
        std::vector<TuningGuidePart> parts{part(file, "First layer - centre")};
        if (std::min(bed.size().x(), bed.size().y()) / 2. - side / 2. >= inset + side + gap) {
            const double left = bed.min.x() + inset + side / 2., right = bed.max.x() - inset - side / 2.;
            const double front = bed.min.y() + inset + side / 2., back = bed.max.y() - inset - side / 2.;
            parts.push_back(part(file, "First layer - front left", Vec2d(left, front) - mid));
            parts.push_back(part(file, "First layer - front right", Vec2d(right, front) - mid));
            parts.push_back(part(file, "First layer - back left", Vec2d(left, back) - mid));
            parts.push_back(part(file, "First layer - back right", Vec2d(right, back) - mid));
        }
        return parts;
    }
    case TuningGuideTest::FullBedFirstLayer: {
        // One layer over 95 % of the bed's area. Start G-code usually primes along the front or left edge, so
        // the slab keeps only the clearance at the back and right and leaves the spare room at the front and left.
        const Vec2d  clear = Vec2d::Constant(full_bed.edge_clearance);
        const Vec2d  size  = (bed.size() * std::sqrt(0.95)).cwiseMin(bed.size() - 2. * clear);
        BoundingBoxf slab(bed.max - clear - size, bed.max - clear);
        // An excluded area is cut off on the side that keeps the most of the slab.
        const auto kept = [](const BoundingBoxf &box) { return box.defined ? box.size().x() * box.size().y() : 0.; };
        for (const BoundingBoxf &excluded : full_bed.excluded) {
            const BoundingBoxf keep_out(excluded.min - clear, excluded.max + clear);
            if (kept(excluded) <= 0. || keep_out.min.x() >= slab.max.x() || keep_out.max.x() <= slab.min.x() ||
                keep_out.min.y() >= slab.max.y() || keep_out.max.y() <= slab.min.y())
                continue;
            BoundingBoxf cuts[] = {
                {Vec2d(keep_out.max.x(), slab.min.y()), slab.max}, {slab.min, Vec2d(keep_out.min.x(), slab.max.y())},
                {Vec2d(slab.min.x(), keep_out.max.y()), slab.max}, {slab.min, Vec2d(slab.max.x(), keep_out.min.y())}};
            const BoundingBoxf &best = *std::max_element(std::begin(cuts), std::end(cuts),
                                                         [&kept](const BoundingBoxf &a, const BoundingBoxf &b) { return kept(a) < kept(b); });
            if (kept(best) > 0.)
                slab = best;
        }
        TuningGuidePart full = part(dir + "first_layer_square.stl", "Full-bed first layer", slab.center() - mid);
        full.size = Vec3d(slab.size().x(), slab.size().y(), full_bed.first_layer_height);
        full.settings.set_key_value("brim_type", new ConfigOptionEnum<BrimType>(btNoBrim)); // a brim would run off the bed
        return {full};
    }
    case TuningGuideTest::BondCheck: return {part(dir + "bond_bars.stl", "Bond bars")};
    case TuningGuideTest::Cooling: return {part(dir + "cooling_and_bridges.stl", "Cooling and bridges")};
    // The same plate without the 70 degree fin: a stiff filament's failed fin left a tangle the nozzle struck (2026-12-19).
    case TuningGuideTest::CoolingTo65: return {part(dir + "cooling_and_bridges_to65.stl", "Cooling and bridges - fins to 65")};
    case TuningGuideTest::Dimensional: return {part(dir + "dims01_frames_and_holes.stl", "DIMS01 frames and holes")};
    case TuningGuideTest::Seams: return {part(dir + "seam_test.stl", "Seam test")};
    case TuningGuideTest::TopSurface: {
        // The guide's two rows, 24 mm apart; only the top-surface path differs between them.
        std::vector<TuningGuidePart> parts{part(dir + "top_surface_a.stl", "Top A - Monotonic Line", {0., 25.}),
                                           part(dir + "top_surface_b.stl", "Top B - Monotonic", {0., -25.})};
        parts[0].settings.set_key_value("top_surface_pattern", new ConfigOptionEnum<InfillPattern>(ipMonotonicLine));
        parts[1].settings.set_key_value("top_surface_pattern", new ConfigOptionEnum<InfillPattern>(ipMonotonic));
        return parts;
    }
    case TuningGuideTest::TopSurfaceSpeed: {
        // The same two rows with the process's own pattern: the back one at its speed, the front one at half of it. Both
        // speeds are set and named, so the project and the G-code say what each row printed at.
        const double speeds[] = {std::max(2., std::floor(top_surface_speed)), std::max(1., std::round(top_surface_speed / 2.))};
        std::vector<TuningGuidePart> parts;
        for (int row = 0; row < 2; ++row) {
            const std::string name = std::string(row == 0 ? "Top A - " : "Top B - ") + std::to_string(int(speeds[row])) + " mm/s";
            parts.push_back(part(dir + (row == 0 ? "top_surface_a.stl" : "top_surface_b.stl"), name, {0., row == 0 ? 25. : -25.}));
            // One value applies to every nozzle and variant.
            parts.back().settings.set_key_value("top_surface_speed", new ConfigOptionFloatsNullable({speeds[row]}));
        }
        return parts;
    }
    // The pieces are spread along Y, about 35 mm apart, so a wide brim can't fill another piece's holes.
    case TuningGuideTest::VAL01: return {part(dir + "val01_v2.stl", "VAL01 v2")};
    }
    return {};
}

double printed_top_surface_speed(double setting, double mm3_per_mm, double max_volumetric_speed)
{
    const bool limited = max_volumetric_speed > 0. && mm3_per_mm > 0.;
    if (setting <= 0.)
        return limited ? std::floor(max_volumetric_speed / mm3_per_mm) : 100.; // without a limit, the setting's default
    return cap_speed_at_max_volumetric_speed(setting, mm3_per_mm, max_volumetric_speed);
}

void resize_tuning_guide_part(ModelObject &object, const TuningGuidePart &part)
{
    if (part.size == Vec3d::Zero())
        return;
    // As ModelObject::scale_mesh_after_creation, along each axis, but each volume gets a new mesh and a new id, as in
    // the simplify gizmo: the 3D scene keeps drawing a volume whose id it already knows.
    const Vec3d scale = part.size.cwiseQuotient(object.raw_mesh_bounding_box().size());
    for (ModelVolume *volume : object.volumes) {
        TriangleMesh mesh = volume->mesh();
        mesh.scale(scale.cast<float>());
        volume->set_mesh(std::move(mesh));
        volume->calculate_convex_hull();
        volume->invalidate_convex_hull_2d();
        volume->set_new_unique_id();
        volume->set_offset(scale.cwiseProduct(volume->get_offset()));
    }
    object.invalidate_bounding_box();
    object.ensure_on_bed();
}

std::string flow_coupon_label(const std::string &object_name)
{
    const std::string prefix = "flowrate_";
    if (object_name.size() <= prefix.size() || object_name.compare(0, prefix.size(), prefix) != 0)
        return {};
    std::string label = object_name.substr(prefix.size());
    if (label.front() == 'm')
        label.front() = '-';
    // As engraved, without a leading zero: -.025, .01.
    const size_t first = label.front() == '-' ? 1 : 0;
    if (label.compare(first, 2, "0.") == 0)
        label.erase(first, 1);
    return label;
}

double flow_coupon_label_stroke(double nozzle_diameter, double coupon_scale)
{
    if (nozzle_diameter < calib_label_resize_nozzle_diameter - EPSILON || coupon_scale <= 0.)
        return 0.;
    return 1.5 * nozzle_diameter / coupon_scale;
}

ExPolygons segment_digits(const std::string &text, double stroke)
{
    // In strokes: a digit is 3.5 wide and 7 high, a one is just its bar, and a gap of one stroke follows each character.
    constexpr double height = 7., digit_width = 3.5, mid = height / 2.;
    // Each digit's segments: a at the top, b and c down its right side, d at the bottom, e and f up its left, g in the middle.
    static const char *const segments[] = {"abcdef", "bc", "abdeg", "abcdg", "bcfg", "acdfg", "acdefg", "abc", "abcdefg", "abcdfg"};
    Polygons rects;
    double   x    = 0.;
    auto     rect = [&rects, &x, stroke](double x0, double y0, double x1, double y1) {
        rects.push_back(Polygon{Point::new_scale((x + x0) * stroke, y0 * stroke), Point::new_scale((x + x1) * stroke, y0 * stroke),
                                Point::new_scale((x + x1) * stroke, y1 * stroke), Point::new_scale((x + x0) * stroke, y1 * stroke)});
    };
    for (const char c : text) {
        double width = 1.;
        if (c >= '0' && c <= '9') {
            width = c == '1' ? 1. : digit_width;
            for (const char *segment = segments[c - '0']; *segment != 0; ++segment) {
                switch (*segment) {
                case 'a': rect(0., height - 1., width, height); break;
                case 'b': rect(width - 1., mid - 0.5, width, height); break;
                case 'c': rect(width - 1., 0., width, mid + 0.5); break;
                case 'd': rect(0., 0., width, 1.); break;
                case 'e': rect(0., 0., 1., mid + 0.5); break;
                case 'f': rect(0., mid - 0.5, 1., height); break;
                default: rect(0., mid - 0.5, width, mid + 0.5); break; // g
                }
            }
        } else if (c == '-') {
            width = 2.5;
            rect(0., mid - 0.5, width, mid + 0.5);
        } else if (c == '.') {
            rect(0., 0., 1., 1.);
        } else
            return {};
        x += width + 1.;
    }
    ExPolygons  label  = union_ex(rects);
    const Point centre = get_extents(label).center();
    translate(label, Point(-centre.x(), -centre.y()));
    return label;
}

namespace {

// A flow coupon's tab, whose top carries a label engraved one level deep: the faces touching the engraving's floor and
// the tab's top round them make a patch whose only edge is the outline of the tab's top.
struct EngravedTab
{
    indexed_triangle_set mesh;        // the coupon without that patch
    float                floor_z{0.}; // the engraving's floor
    float                top_z{0.};   // the tab's top
    std::vector<int>     outline_ids; // the vertices of the patch's edge, counter-clockwise looking down
    Polygon              outline;
    Point                label_centre; // the old label's
};

// The tab of a mesh shaped like a flow coupon, or nothing for any other mesh.
std::optional<EngravedTab> find_engraved_tab(const indexed_triangle_set &its)
{
    constexpr float eps = 1e-4f;
    EngravedTab     tab;
    tab.mesh = its;
    its_merge_vertices(tab.mesh);
    if (tab.mesh.indices.empty())
        return std::nullopt;
    const std::vector<stl_vertex> &v       = tab.mesh.vertices;
    auto                           flat_up = [&v](const stl_triangle_vertex_indices &f) {
        return std::abs(v[f(1)].z() - v[f(0)].z()) < eps && std::abs(v[f(2)].z() - v[f(0)].z()) < eps &&
               (v[f(1)] - v[f(0)]).cross(v[f(2)] - v[f(0)]).z() > 0.f;
    };
    auto at = [&v](int i, float z) { return std::abs(v[i].z() - z) < eps; };

    // The engraving's floor and the tab's top: the two lowest heights above the bottom with faces looking up.
    float z_min = std::numeric_limits<float>::max();
    for (const stl_vertex &p : v)
        z_min = std::min(z_min, p.z());
    std::vector<float> up;
    for (const stl_triangle_vertex_indices &f : tab.mesh.indices)
        if (flat_up(f) && v[f(0)].z() > z_min + eps)
            up.push_back(v[f(0)].z());
    std::sort(up.begin(), up.end());
    up.erase(std::unique(up.begin(), up.end(), [](float a, float b) { return b - a < eps; }), up.end());
    if (up.size() < 2)
        return std::nullopt;
    tab.floor_z = up[0];
    tab.top_z   = up[1];

    std::vector<stl_triangle_vertex_indices> kept, patch;
    BoundingBoxf                             old_label;
    for (const stl_triangle_vertex_indices &f : tab.mesh.indices) {
        bool on_floor = false, in_engraving = true;
        for (int k = 0; k < 3; ++k) {
            on_floor     = on_floor || at(f(k), tab.floor_z);
            in_engraving = in_engraving && (at(f(k), tab.floor_z) || at(f(k), tab.top_z));
        }
        if (on_floor) {
            if (!in_engraving)
                return std::nullopt; // deeper than one level
            for (int k = 0; k < 3; ++k)
                if (at(f(k), tab.floor_z))
                    old_label.merge(Vec2d(v[f(k)].x(), v[f(k)].y()));
            patch.push_back(f);
        } else if (flat_up(f) && at(f(0), tab.top_z))
            patch.push_back(f);
        else
            kept.push_back(f);
    }
    if (!old_label.defined)
        return std::nullopt;
    tab.label_centre = Point::new_scale(old_label.center());

    // The patch's edges no other face of it shares: a single loop round the tab's top, looking up.
    std::set<std::pair<int, int>> edges;
    for (const stl_triangle_vertex_indices &f : patch)
        for (int k = 0; k < 3; ++k)
            edges.emplace(f(k), f((k + 1) % 3));
    std::map<int, int> next;
    for (const auto &[a, b] : edges)
        if (edges.count({b, a}) == 0 && !next.emplace(a, b).second)
            return std::nullopt;
    if (next.size() < 3)
        return std::nullopt;
    tab.outline_ids = {next.begin()->first};
    for (auto it = next.find(tab.outline_ids.back()); it->second != tab.outline_ids.front(); it = next.find(tab.outline_ids.back())) {
        tab.outline_ids.push_back(it->second);
        if (tab.outline_ids.size() > next.size() || next.count(tab.outline_ids.back()) == 0)
            return std::nullopt;
    }
    if (tab.outline_ids.size() != next.size())
        return std::nullopt;
    for (const int i : tab.outline_ids) {
        if (!at(i, tab.top_z))
            return std::nullopt;
        tab.outline.points.push_back(Point::new_scale(v[i].x(), v[i].y()));
    }
    if (!tab.outline.is_counter_clockwise())
        return std::nullopt;
    tab.mesh.indices = std::move(kept);
    return tab;
}

// The coupon with label engraved in its tab instead: the tab's top round the label, the label's floor a level down, and
// the walls between them. Nothing if that leaves the mesh open, or if the triangulation doesn't keep the outlines' points
// and edges: where constrained edges cross, CGAL adds a point and gives it no index.
std::optional<indexed_triangle_set> engrave(const EngravedTab &tab, const ExPolygons &label)
{
    indexed_triangle_set out      = tab.mesh;
    auto                 add_ring = [&out](const Polygon &ring, float z) {
        std::vector<int> ids;
        for (const Point &p : ring.points) {
            ids.push_back(int(out.vertices.size()));
            out.vertices.emplace_back(float(unscale_(p.x())), float(unscale_(p.y())), z);
        }
        return ids;
    };
    // Faces looking up over area; ids are the vertices of its points in to_points() order.
    auto add_area = [&out](const ExPolygon &area, const std::vector<int> &ids) {
        const Points                  points = to_points(area);
        std::set<std::pair<int, int>> edges;
        for (const Vec3i32 &t : Triangulation::triangulate(area)) {
            for (int k = 0; k < 3; ++k)
                if (t(k) < 0 || size_t(t(k)) >= points.size())
                    return false;
            const Vec2d a = points[t(0)].cast<double>(), b = points[t(1)].cast<double>(), c = points[t(2)].cast<double>();
            const Vec3i32 f = cross2(Vec2d(b - a), Vec2d(c - a)) > 0. ? t : Vec3i32(t(0), t(2), t(1));
            for (int k = 0; k < 3; ++k)
                edges.emplace(f(k), f((k + 1) % 3));
            out.indices.emplace_back(ids[f(0)], ids[f(1)], ids[f(2)]);
        }
        // Each outline's edges, with the area on their left, are edges of its faces.
        int first = 0;
        for (size_t r = 0; r <= area.holes.size(); ++r) {
            const Polygon &ring = r == 0 ? area.contour : area.holes[r - 1];
            for (size_t i = 0; i < ring.size(); ++i)
                if (edges.count({first + int(i), first + int((i + 1) % ring.size())}) == 0)
                    return false;
            first += int(ring.size());
        }
        return true;
    };
    auto reversed = [](std::vector<int> ids) {
        std::reverse(ids.begin(), ids.end());
        return ids;
    };
    ExPolygon        top(tab.outline);
    std::vector<int> top_ids(tab.outline_ids);
    for (const ExPolygon &glyph : label) {
        std::vector<int> floor_ids;
        for (size_t r = 0; r <= glyph.holes.size(); ++r) {
            const Polygon         &ring  = r == 0 ? glyph.contour : glyph.holes[r - 1];
            const std::vector<int> upper = add_ring(ring, tab.top_z), lower = add_ring(ring, tab.floor_z);
            floor_ids.insert(floor_ids.end(), lower.begin(), lower.end());
            // Walls facing into the engraving, which lies to the left of a contour and of a hole alike.
            for (size_t i = 0; i < ring.size(); ++i) {
                const size_t j = (i + 1) % ring.size();
                out.indices.emplace_back(lower[i], upper[i], upper[j]);
                out.indices.emplace_back(lower[i], upper[j], lower[j]);
            }
            // The glyph's outline is a hole in the tab's top; a hole in the glyph is an island of it.
            Polygon reversed_ring = ring;
            reversed_ring.reverse();
            if (r == 0) {
                top.holes.push_back(reversed_ring);
                const std::vector<int> ids = reversed(upper);
                top_ids.insert(top_ids.end(), ids.begin(), ids.end());
            } else if (!add_area(ExPolygon(reversed_ring), reversed(upper)))
                return std::nullopt;
        }
        if (!add_area(glyph, floor_ids))
            return std::nullopt;
    }
    if (!add_area(top, top_ids))
        return std::nullopt;

    its_compactify_vertices(out);
    if (its_num_open_edges(out) != 0)
        return std::nullopt;
    return out;
}

} // namespace

double engrave_flow_coupon_label(ModelObject &coupon, double stroke, double min_stroke)
{
    const std::string text = flow_coupon_label(coupon.name);
    if (stroke <= 0. || coupon.volumes.size() != 1 || segment_digits(text, stroke).empty())
        return 0.;
    ModelVolume &volume = *coupon.volumes.front();
    // New faces would leave the volume's painting on other triangles.
    if (volume.is_any_painted()) {
        BOOST_LOG_TRIVIAL(warning) << "Flow coupon " << coupon.name << " is painted, so its label stays as engraved";
        return 0.;
    }
    const std::optional<EngravedTab> tab = find_engraved_tab(volume.mesh().its);
    if (!tab)
        return 0.;
    // A label too long for its tab gets narrower strokes, down to min_stroke, and keeps a stroke from the tab's edge.
    min_stroke = min_stroke > 0. ? std::min(min_stroke, stroke) : stroke;
    for (double width = stroke;; width = std::max(min_stroke, width - stroke / 20.)) {
        ExPolygons label = segment_digits(text, width);
        translate(label, tab->label_centre);
        if (diff_ex(label, shrink(Polygons{tab->outline}, float(scale_(width)))).empty()) {
            std::optional<indexed_triangle_set> its = engrave(*tab, label);
            if (!its) {
                BOOST_LOG_TRIVIAL(warning) << "Flow coupon " << coupon.name << ": its label could not be engraved again, so it stays as it was";
                return 0.;
            }
            // As in resize_tuning_guide_part: a new id, or the 3D scene keeps drawing the old mesh.
            volume.set_mesh(TriangleMesh(std::move(*its)));
            volume.calculate_convex_hull();
            volume.invalidate_convex_hull_2d();
            volume.set_new_unique_id();
            coupon.invalidate_bounding_box();
            return width;
        }
        if (width <= min_stroke)
            break;
    }
    BOOST_LOG_TRIVIAL(warning) << "Flow coupon " << coupon.name << ": label " << text << " doesn't fit its tab in strokes "
                               << min_stroke << " mm wide, so it stays as engraved";
    return 0.;
}

float calibration_value_for_ratio(float start, float end, float step, float ratio)
{
    ratio = std::clamp(ratio, 0.f, 1.f);
    if (step > 0.f) {
        // Discrete equal-width bands; at ratio 1, ratio * bands == bands would index one band past the end.
        const int bands = calibration_step_count(start, end, step);
        const int band  = std::min(bands - 1, static_cast<int>(ratio * bands));
        return std::clamp(start + (end >= start ? 1.f : -1.f) * band * step, std::min(start, end), std::max(start, end));
    }
    return start + ratio * (end - start);
}

VfaCalibrationPlan plan_vfa_calibration(double nozzle, double line_width, double default_height,
    double min_height, double max_height, double max_volumetric_speed,
    double start, double end, double step, const std::vector<double>& candidate_heights)
{
    calibration_step_count(start, end, step);
    for (double value : {nozzle, line_width, default_height, min_height, max_height, max_volumetric_speed})
        if (!std::isfinite(value))
            throw std::invalid_argument("VFA settings must be finite");
    if (nozzle <= 0. || line_width <= 0. || default_height <= 0. || min_height < 0. ||
        max_height < 0. || max_volumetric_speed < 0. || start <= 0. || end < start + step)
        throw std::invalid_argument("Invalid VFA settings");
    const double upper_height = std::min(nozzle, max_height > 0. ? max_height : nozzle);
    if (min_height > upper_height)
        throw std::invalid_argument("Invalid VFA layer height limits");
    const double height = std::clamp(default_height, min_height, upper_height);
    if (line_width <= height)
        throw std::invalid_argument("VFA line width must exceed layer height");
    auto speed_limit = [&](double lh) {
        return max_volumetric_speed > 0. ? max_volumetric_speed / Flow(line_width, lh, nozzle).mm3_per_mm()
                                        : std::numeric_limits<double>::infinity();
    };
    if (speed_limit(height) >= end)
        return {height, end, true};

    std::vector<double> candidates{height};
    for (double lh : candidate_heights)
        if (std::isfinite(lh) && lh > 0. && lh >= min_height && lh <= height)
            candidates.push_back(lh);
    std::sort(candidates.begin(), candidates.end(), std::greater<double>());
    for (double lh : candidates)
        if (speed_limit(lh) >= end)
            return {lh, end, true};

    const double smallest = candidates.back();
    const double reachable = speed_limit(smallest);
    if (reachable < start + step)
        return {smallest, start, false};
    // Anchor the step grid to the requested start, not zero; never increase to an unreachable speed.
    const double adjusted_end = start + std::floor((std::min(end, reachable) - start) / step) * step;
    return {smallest, adjusted_end, adjusted_end >= start + step && adjusted_end <= reachable};
}

// Calculate the optimal Pressure Advance speed
float CalibPressureAdvance::find_optimal_PA_speed(const DynamicPrintConfig &config, double line_width, double layer_height, int extruder_id, int filament_idx)
{
    const double general_suggested_min_speed   = 100.0;
    // Read defensively — CLI callers may hand us a config missing optional keys.
    auto vector_at = [&config](const char *key, int idx) -> double {
        if (const auto *o = config.option<ConfigOptionFloats>(key)) return o->get_at(idx);
        const ConfigOptionDef *d = config.def() ? config.def()->get(key) : nullptr;
        return (d && d->default_value) ? d->get_default_value<ConfigOptionFloats>()->get_at(idx) : 0.0;
    };
    auto nullable_at = [&config](const char *key, int idx) -> double {
        if (const auto *o = config.option<ConfigOptionFloatsNullable>(key)) return o->get_at(idx);
        const ConfigOptionDef *d = config.def() ? config.def()->get(key) : nullptr;
        return (d && d->default_value) ? d->get_default_value<ConfigOptionFloatsNullable>()->get_at(idx) : 0.0;
    };
    double       filament_max_volumetric_speed = vector_at("filament_max_volumetric_speed", filament_idx);
    // todo multi_extruders:
    const float  nozzle_diameter               = vector_at("nozzle_diameter", extruder_id);
    if (line_width <= 0.) line_width = Flow::auto_extrusion_width(frPerimeter, nozzle_diameter);
    Flow         pattern_line = Flow(line_width, layer_height, nozzle_diameter);
    auto         pa_speed     = std::min(std::max(general_suggested_min_speed, nullable_at("outer_wall_speed", extruder_id)),
                                         filament_max_volumetric_speed / pattern_line.mm3_per_mm());

    return std::floor(pa_speed);
}

std::string CalibPressureAdvance::move_to(Vec2d pt, GCodeWriter &writer, std::string comment, double z, double layer_height)
{
    std::stringstream gcode;

    gcode << writer.retract(); // retract before z move or move
    if(z > EPSILON && layer_height >= 0){
        gcode << writer.travel_to_z(z, "Z-hop"); // Perform z hop
        gcode << writer.travel_to_xy(pt, comment); // Travel with z move
        gcode << writer.travel_to_z(layer_height, "undo Z-hop"); // Undo z hop
    }else {
        gcode << writer.travel_to_xy(pt, comment);
    }
    gcode << writer.unretract(); // unretract after z move is complete

    m_last_pos = Vec3d(pt.x(), pt.y(), 0);

    return gcode.str();
}

double CalibPressureAdvance::e_per_mm(
    double line_width, double layer_height, float nozzle_diameter, float filament_diameter, float print_flow_ratio) const
{
    const Flow   line_flow     = Flow(line_width, layer_height, nozzle_diameter);
    const double filament_area = M_PI * std::pow(filament_diameter / 2, 2);

    return line_flow.mm3_per_mm() * print_flow_ratio / filament_area ;
}

std::string CalibPressureAdvance::convert_number_to_string(double num, unsigned int precision) const
{
    std::ostringstream stream;

    if (precision) {
        /* if number is > 1000 then there are no way we'll fit fractional part into 5 glyphs, so
         * in this case we keep full precision.
         * Otherwise we reduce precision by 1 to accomodate decimal separator */
        stream << std::setprecision(num >= 1000 ? precision : precision - 1);
    }

    stream << num;

    return stream.str();
}

std::string CalibPressureAdvance::draw_digit(
    double startx, double starty, char c, CalibPressureAdvance::DrawDigitMode mode, double line_width, double e_per_mm, double speed, GCodeWriter &writer)
{
    const double len = digit_segment_len();
    const double gap = line_width / 2.0;

    const auto dE     = e_per_mm * len;
    const auto two_dE = dE * 2;

    Vec2d p0, p1, p2, p3, p4, p5;
    Vec2d p0_5, p4_5;
    Vec2d gap_p0_toward_p3, gap_p2_toward_p3;
    Vec2d dot_direction;

    if (mode == CalibPressureAdvance::DrawDigitMode::Bottom_To_Top) {
        //  1-------2-------5
        //  |       |       |
        //  |       |       |
        //  0-------3-------4
        p0   = Vec2d(startx, starty);
        p0_5 = Vec2d(startx, starty + len / 2);
        p1   = Vec2d(startx, starty + len);
        p2   = Vec2d(startx + len, starty + len);
        p3   = Vec2d(startx + len, starty);
        p4   = Vec2d(startx + len * 2, starty);
        p4_5 = Vec2d(startx + len * 2, starty + len / 2);
        p5   = Vec2d(startx + len * 2, starty + len);

        gap_p0_toward_p3 = p0 + Vec2d(gap, 0);
        gap_p2_toward_p3 = p2 + Vec2d(0, gap);

        dot_direction = Vec2d(-len / 2, 0);
    } else {
        //  0-------1
        //  |       |
        //  3-------2
        //  |       |
        //  4-------5
        p0   = Vec2d(startx, starty);
        p0_5 = Vec2d(startx + len / 2, starty);
        p1   = Vec2d(startx + len, starty);
        p2   = Vec2d(startx + len, starty - len);
        p3   = Vec2d(startx, starty - len);
        p4   = Vec2d(startx, starty - len * 2);
        p4_5 = Vec2d(startx + len / 2, starty - len * 2);
        p5   = Vec2d(startx + len, starty - len * 2);

        gap_p0_toward_p3 = p0 - Vec2d(0, gap);
        gap_p2_toward_p3 = p2 - Vec2d(gap, 0);

        dot_direction = Vec2d(0, len / 2);
    }

    std::stringstream gcode;
    // A move leaves the speed at the retraction's.
    const auto start_at = [&](const Vec2d &pt, const std::string &comment = std::string()) {
        return move_to(pt, writer, comment) + writer.set_speed(speed);
    };

    switch (c) {
    case '0':
        gcode << start_at(p0, "Glyph: 0");
        gcode << writer.extrude_to_xy(p1, dE);
        gcode << writer.extrude_to_xy(p5, two_dE);
        gcode << writer.extrude_to_xy(p4, dE);
        gcode << writer.extrude_to_xy(gap_p0_toward_p3, two_dE);
        break;
    case '1':
        gcode << start_at(p0_5, "Glyph: 1");
        gcode << writer.extrude_to_xy(p4_5, two_dE);
        break;
    case '2':
        gcode << start_at(p0, "Glyph: 2");
        gcode << writer.extrude_to_xy(p1, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p4, dE);
        gcode << writer.extrude_to_xy(p5, dE);
        break;
    case '3':
        gcode << start_at(p0, "Glyph: 3");
        gcode << writer.extrude_to_xy(p1, dE);
        gcode << writer.extrude_to_xy(p5, two_dE);
        gcode << writer.extrude_to_xy(p4, dE);
        gcode << start_at(gap_p2_toward_p3);
        gcode << writer.extrude_to_xy(p3, dE);
        break;
    case '4':
        gcode << start_at(p0, "Glyph: 4");
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        gcode << start_at(p1);
        gcode << writer.extrude_to_xy(p5, two_dE);
        break;
    case '5':
        gcode << start_at(p1, "Glyph: 5");
        gcode << writer.extrude_to_xy(p0, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        gcode << writer.extrude_to_xy(p5, dE);
        gcode << writer.extrude_to_xy(p4, dE);
        break;
    case '6':
        gcode << start_at(p1, "Glyph: 6");
        gcode << writer.extrude_to_xy(p0, dE);
        gcode << writer.extrude_to_xy(p4, two_dE);
        gcode << writer.extrude_to_xy(p5, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        break;
    case '7':
        gcode << start_at(p0, "Glyph: 7");
        gcode << writer.extrude_to_xy(p1, dE);
        gcode << writer.extrude_to_xy(p5, two_dE);
        break;
    case '8':
        gcode << start_at(p2, "Glyph: 8");
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p4, dE);
        gcode << writer.extrude_to_xy(p5, dE);
        gcode << writer.extrude_to_xy(p1, two_dE);
        gcode << writer.extrude_to_xy(p0, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        break;
    case '9':
        gcode << start_at(p5, "Glyph: 9");
        gcode << writer.extrude_to_xy(p1, two_dE);
        gcode << writer.extrude_to_xy(p0, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        break;
    case '.':
        gcode << start_at(p4_5, "Glyph: .");
        gcode << writer.extrude_to_xy(p4_5 + dot_direction, dE);
        break;
    default: break;
    }

    return gcode.str();
}

std::string CalibPressureAdvance::draw_number(double                              startx,
                                              double                              starty,
                                              double                              value,
                                              CalibPressureAdvance::DrawDigitMode mode,
                                              double                              line_width,
                                              double                              e_per_mm,
                                              double                              speed,
                                              GCodeWriter                        &writer)
{
    auto              sNumber = convert_number_to_string(value, m_number_len);
    std::stringstream gcode;

    for (std::string::size_type i = 0; i < sNumber.length(); ++i) {
        if (i >= m_number_len) {
            break;
        }
        switch (mode) {
        case DrawDigitMode::Bottom_To_Top:
            gcode << draw_digit(startx, starty + i * number_spacing(), sNumber[i], mode, line_width, e_per_mm, speed, writer);
            break;
        default: gcode << draw_digit(startx + i * number_spacing(), starty, sNumber[i], mode, line_width, e_per_mm, speed, writer);
        }
    }

    return gcode.str();
}


double CalibPressureAdvance::get_distance(Vec2d from, Vec2d to) const
{
    return std::hypot((to.x() - from.x()), (to.y() - from.y()));
}

std::string CalibPressureAdvance::draw_line(
    GCodeWriter &writer, Vec2d to_pt, double line_width, double layer_height, double speed, const std::string &comment, double e_per_mm)
{
    if (e_per_mm <= 0.)
        e_per_mm = CalibPressureAdvance::e_per_mm(line_width, layer_height,
                                                  m_config.option<ConfigOptionFloats>("nozzle_diameter")->get_at(0),
                                                  m_config.option<ConfigOptionFloats>("filament_diameter")->get_at(m_filament_idx),
                                                  m_config.option<ConfigOptionFloatsNullable>("filament_flow_ratio")->get_at(m_filament_idx));

    const double length = get_distance(Vec2d(m_last_pos.x(), m_last_pos.y()), to_pt);
    auto         dE     = e_per_mm * length;

    std::stringstream gcode;

    gcode << writer.set_speed(speed);
    gcode << writer.extrude_to_xy(to_pt, dE, comment);

    m_last_pos = Vec3d(to_pt.x(), to_pt.y(), 0);

    return gcode.str();
}

std::string CalibPressureAdvance::draw_box(GCodeWriter &writer, double min_x, double min_y, double size_x, double size_y, DrawBoxOptArgs opt_args)
{
    std::stringstream gcode;

    double       x     = min_x;
    double       y     = min_y;
    const double max_x = min_x + size_x;
    const double max_y = min_y + size_y;

    const double spacing = opt_args.line_width - opt_args.height * (1 - M_PI / 4);

    // if number of perims exceeds size of box, reduce it to max
    const int max_perimeters = std::min(
        // this is the equivalent of number of perims for concentric fill
        std::floor(size_x * std::sin(to_radians(45))) / (spacing / std::sin(to_radians(45))),
        std::floor(size_y * std::sin(to_radians(45))) / (spacing / std::sin(to_radians(45))));

    opt_args.num_perimeters = std::min(opt_args.num_perimeters, max_perimeters);

    gcode << move_to(Vec2d(min_x, min_y), writer, "Move to box start");

    // As in a print, a step shorter than the filament's shortest travel with a retraction goes without one. The fill
    // steps about a line width between short lines, and pulling the filament back after each of them wears it.
    const auto *min_travel = m_config.option<ConfigOptionFloats>("retraction_minimum_travel");
    const auto  step_to    = [&](const std::string &comment) {
        const Vec2d to(x, y);
        if (min_travel == nullptr || get_distance(Vec2d(m_last_pos.x(), m_last_pos.y()), to) >= min_travel->get_at(m_filament_idx))
            return move_to(to, writer, comment);
        m_last_pos = Vec3d(x, y, 0);
        return writer.travel_to_xy(to, comment);
    };

    // DrawLineOptArgs line_opt_args(*this);
    auto line_arg_height     = opt_args.height;
    auto line_arg_line_width = opt_args.line_width;
    auto line_arg_speed      = opt_args.speed;
    std::string comment = "";

    for (int i = 0; i < opt_args.num_perimeters; ++i) {
        if (i != 0) { // after first perimeter, step inwards to start next perimeter
            x += spacing;
            y += spacing;
            gcode << step_to("Step inwards to print next perimeter");
        }

        y += size_y - i * spacing * 2;
        comment = "Draw perimeter (up)";
        gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);

        x += size_x - i * spacing * 2;
        comment = "Draw perimeter (right)";
        gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);

        y -= size_y - i * spacing * 2;
        comment = "Draw perimeter (down)";
        gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);

        x -= size_x - i * spacing * 2;
        comment = "Draw perimeter (left)";
        gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
    }

    if (!opt_args.is_filled) {
        return gcode.str();
    }

    // create box infill
    const double spacing_45 = spacing / std::sin(to_radians(45));

    const double bound_modifier = (spacing * (opt_args.num_perimeters - 1)) + (opt_args.line_width * (1 - m_encroachment));
    const double x_min_bound    = min_x + bound_modifier;
    const double x_max_bound    = max_x - bound_modifier;
    const double y_min_bound    = min_y + bound_modifier;
    const double y_max_bound    = max_y - bound_modifier;
    const int    x_count        = std::floor((x_max_bound - x_min_bound) / spacing_45);
    const int    y_count        = std::floor((y_max_bound - y_min_bound) / spacing_45);

    double x_remainder = std::fmod((x_max_bound - x_min_bound), spacing_45);
    double y_remainder = std::fmod((y_max_bound - y_min_bound), spacing_45);

    x = x_min_bound;
    y = y_min_bound;

    gcode << step_to("Move to fill start");

    for (int i = 0; i < x_count + y_count + (x_remainder + y_remainder >= spacing_45 ? 1 : 0);
         ++i) { // this isn't the most robust way, but less expensive than finding line intersections
        if (i < std::min(x_count, y_count)) {
            if (i % 2 == 0) {
                x += spacing_45;
                y = y_min_bound;
                gcode << step_to("Fill: Step right");

                y += x - x_min_bound;
                x                     = x_min_bound;
                comment = "Fill: Print up/left";
                gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
            } else {
                y += spacing_45;
                x = x_min_bound;
                gcode << step_to("Fill: Step up");

                x += y - y_min_bound;
                y                     = y_min_bound;
                comment = "Fill: Print down/right";
                gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
            }
        } else if (i < std::max(x_count, y_count)) {
            if (x_count > y_count) {
                // box is wider than tall
                if (i % 2 == 0) {
                    x += spacing_45;
                    y = y_min_bound;
                    gcode << step_to("Fill: Step right");

                    x -= y_max_bound - y_min_bound;
                    y                     = y_max_bound;
                    comment = "Fill: Print up/left";
                    gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
                } else {
                    if (i == y_count) {
                        x += spacing_45 - y_remainder;
                        y_remainder = 0;
                    } else {
                        x += spacing_45;
                    }
                    y = y_max_bound;
                    gcode << step_to("Fill: Step right");

                    x += y_max_bound - y_min_bound;
                    y                     = y_min_bound;
                    comment = "Fill: Print down/right";
                    gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
                }
            } else {
                // box is taller than wide
                if (i % 2 == 0) {
                    x = x_max_bound;
                    if (i == x_count) {
                        y += spacing_45 - x_remainder;
                        x_remainder = 0;
                    } else {
                        y += spacing_45;
                    }
                    gcode << step_to("Fill: Step up");

                    x = x_min_bound;
                    y += x_max_bound - x_min_bound;
                    comment = "Fill: Print up/left";
                    gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
                } else {
                    x = x_min_bound;
                    y += spacing_45;
                    gcode << step_to("Fill: Step up");

                    x = x_max_bound;
                    y -= x_max_bound - x_min_bound;
                    comment = "Fill: Print down/right";
                    gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
                }
            }
        } else {
            if (i % 2 == 0) {
                x = x_max_bound;
                if (i == x_count) {
                    y += spacing_45 - x_remainder;
                } else {
                    y += spacing_45;
                }
                gcode << step_to("Fill: Step up");

                x -= y_max_bound - y;
                y                     = y_max_bound;
                comment = "Fill: Print up/left";
                gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
            } else {
                if (i == y_count) {
                    x += spacing_45 - y_remainder;
                } else {
                    x += spacing_45;
                }
                y = y_max_bound;
                gcode << step_to("Fill: Step right");

                y -= x_max_bound - x;
                x                     = x_max_bound;
                comment = "Fill: Print down/right";
                gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
            }
        }
    }

    return gcode.str();
}
CalibPressureAdvanceLine::CalibPressureAdvanceLine(GCode* gcodegen)
    : CalibPressureAdvance(gcodegen->config()), mp_gcodegen(gcodegen)
{
    // The test prints with the filament the G-code generator has selected, on that filament's extruder.
    const Extruder *filament = gcodegen->writer().filament();
    m_nozzle_diameter   = gcodegen->config().nozzle_diameter.get_at(filament ? filament->extruder_id() : 0);
    m_line_width        = m_nozzle_diameter < 0.51 ? m_nozzle_diameter * 1.5 : m_nozzle_diameter * 1.05;
    m_height_layer      = gcodegen->config().initial_layer_print_height;
    m_number_line_width = m_thin_line_width = m_nozzle_diameter;
};

std::string CalibPressureAdvanceLine::generate_test(double start_pa /*= 0*/, double step_pa /*= 0.002*/, int count /*= 10*/)
{
    BoundingBoxf bed_ext = get_extents(mp_gcodegen->config().printable_area.values);
    if (is_delta()) {
        CalibPressureAdvanceLine::delta_scale_bed_ext(bed_ext);
    }

    auto        bed_sizes = mp_gcodegen->config().printable_area.values;
    const auto  w         = bed_ext.size().x();
    const auto  h         = bed_ext.size().y();
    count                 = std::min(count, int((h - 10) / m_space_y));

    m_length_long = 40 + std::min(w - 120.0, 0.0);

    auto startx = bed_ext.min.x() + (w - m_length_short * 2 - m_length_long - 20) / 2;
    auto starty = bed_ext.min.y() + (h - count * m_space_y) / 2;

    return print_pa_lines(startx, starty, start_pa, step_pa, count);
}

BoundingBoxf CalibPressureAdvanceLine::print_extents(const BoundingBoxf &bed_ext) const
{
    BoundingBoxf adjusted_bed = bed_ext;
    if (is_delta()) {
        CalibPressureAdvanceLine::delta_scale_bed_ext(adjusted_bed);
    }
    
    double bed_width     = adjusted_bed.size().x();
    // m_length_long adjusts for narrow beds – exactly as in generate_test()
    double line_long     = 40.0 + std::min(bed_width - 120.0, 0.0);
    double total_line_len = m_length_short * 2 + line_long;
    double start_x       = adjusted_bed.min.x() + (bed_width - 2 * m_length_short - line_long - 20.0) / 2.0;
    double box_width     = m_draw_numbers ? (number_spacing() * 8) : 0.0;   // 3.0 * 8 = 24 mm

    BoundingBoxf extent;
    extent.min.x() = start_x - m_line_width / 2.;
    extent.max.x() = start_x + total_line_len + m_line_width / 2. +
                     (m_draw_numbers ? m_line_width + box_width : 0.);

    // Conservative Y bounds also cover long tests and the label foundation.
    extent.min.y() = adjusted_bed.min.y();
    extent.max.y() = adjusted_bed.max.y();

    return extent;
}

bool CalibPressureAdvanceLine::is_delta() const { return mp_gcodegen->config().printable_area.values.size() > 4; }

std::string CalibPressureAdvanceLine::print_pa_lines(double start_x, double start_y, double start_pa, double step_pa, int num)
{
    auto       &writer = mp_gcodegen->writer();
    const auto &config = mp_gcodegen->config();

    const auto z_offset          = config.z_offset;

    // Extrude like a regular print with the selected filament: its diameter and flow ratio, times the print flow ratio.
    const Extruder *filament      = writer.filament();
    const auto      line_e_per_mm = [&](double line_width) {
        return filament->e_per_mm(Flow(line_width, m_height_layer, m_nozzle_diameter).mm3_per_mm() * config.print_flow_ratio);
    };
    const double e_per_mm        = line_e_per_mm(m_line_width);
    const double thin_e_per_mm   = line_e_per_mm(m_thin_line_width);
    const double number_e_per_mm = line_e_per_mm(m_number_line_width);

    const double      fast = CalibPressureAdvance::speed_adjust(m_fast_speed);
    const double      slow = CalibPressureAdvance::speed_adjust(m_slow_speed);
    std::stringstream gcode;
    gcode << mp_gcodegen->writer().travel_to_z(m_height_layer + z_offset);
    gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) << m_height_layer << "\n";
    double y_pos = start_y;
    // Purge/first perimeter - acts as an anchor to the rest of the model
    gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) << "Custom\n";
    gcode << writer.set_pressure_advance(0.0);
    auto prime_x = start_x;
    gcode << move_to(Vec2d(prime_x, y_pos + (num) * m_space_y), writer);
    gcode << writer.set_speed(slow);
    gcode << writer.extrude_to_xy(Vec2d(prime_x, y_pos), e_per_mm * m_space_y * num * 1.2);

    for (int i = 0; i < num; ++i) {
        gcode << writer.set_pressure_advance(start_pa + i * step_pa);
        gcode << move_to(Vec2d(start_x, y_pos + i * m_space_y), writer);
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) << "Custom\n";
        gcode << writer.set_speed(slow);
        gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short, y_pos + i * m_space_y), e_per_mm * m_length_short);
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) << "Outer wall\n";
        gcode << writer.set_speed(fast);
        gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short + m_length_long, y_pos + i * m_space_y), e_per_mm * m_length_long);
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) << "Custom\n";
        gcode << writer.set_speed(slow);
        gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short + m_length_long + m_length_short, y_pos + i * m_space_y),
                                      e_per_mm * m_length_short);

        if (i == 0) {
            // Print extra anchor line
            gcode << writer.set_pressure_advance(0.0);
            gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short + m_length_long + m_length_short, y_pos + (num) * m_space_y), e_per_mm * m_space_y * num * 1.2);
        }
    }
    gcode << writer.set_pressure_advance(0.0);

    if (m_draw_numbers) {

        // Orca: skip drawing indicator lines
        // gcode << writer.set_speed(fast);
        // gcode << move_to(Vec2d(start_x + m_length_short, y_pos + (num - 1) * m_space_y + 2), writer);
        // gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short, y_pos + (num - 1) * m_space_y + 7), thin_e_per_mm * 7);
        // gcode << move_to(Vec2d(start_x + m_length_short + m_length_long, y_pos + (num - 1) * m_space_y + 7), writer);
        // gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short + m_length_long, y_pos + (num - 1) * m_space_y + 2), thin_e_per_mm * 7);

        const auto     box_start_x = start_x + m_length_short + m_length_long + m_length_short + m_line_width;
        DrawBoxOptArgs default_box_opt_args(2, m_height_layer, m_line_width, fast);
        //Draw box
        default_box_opt_args.is_filled = true;
        default_box_opt_args.e_per_mm  = e_per_mm; // same line width and height as the PA lines
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) << "Bottom surface\n";
        gcode << draw_box(writer, box_start_x, start_y - m_space_y,
                          number_spacing() * 8, (num + 1) * m_space_y, default_box_opt_args);
        //Ensure numbers are shown on the next layer in gcode processor, as in reality
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Layer_Change) << "\n";
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height) << m_height_layer << "\n";
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role) << "Top surface\n";
        gcode << writer.travel_to_z(m_height_layer*2 + z_offset);
        for (int i = 0; i < num; i += 2) {
            gcode << draw_number(box_start_x + 3 + m_line_width, y_pos + i * m_space_y + m_space_y / 2, start_pa + i * step_pa, m_draw_digit_mode,
                                 m_number_line_width, number_e_per_mm, 3600, writer);
        }
    }
    return gcode.str();
}

void CalibPressureAdvanceLine::delta_modify_start(double &startx, double &starty, int count)
{
    startx = -startx;
    starty = -(count * m_space_y) / 2;
}

CalibPressureAdvancePattern::CalibPressureAdvancePattern(
    const Calib_Params &params, const DynamicPrintConfig &config, bool is_bbl_machine, const ModelObject &object, const Vec3d &origin)
    : m_params(params),CalibPressureAdvance(config)
{
    this->m_draw_digit_mode = DrawDigitMode::Bottom_To_Top;

    refresh_setup(config, is_bbl_machine, object, origin);
}

Vec3d CalibPressureAdvancePattern::handle_pos_offset() const
{
    return Vec3d{0 - print_size_x() / 2 + handle_xy_size() / 2 + handle_spacing(),
                 0 - max_numbering_height() / 2 - m_glyph_padding_vertical,
                 max_layer_z() / 2};
}

double CalibPressureAdvancePattern::flow_val() const
{
    double flow_mult = m_config.option<ConfigOptionFloats>("filament_flow_ratio")->get_at(m_filament_idx);
    double nozzle_diameter = m_config.option<ConfigOptionFloats>("nozzle_diameter")->get_at(0);
    double line_width = m_config.get_abs_value("line_width", nozzle_diameter);
    if (line_width <= 0.) line_width = Flow::auto_extrusion_width(frPerimeter, nozzle_diameter);
    double layer_height = m_config.get_abs_value("layer_height");
    double speed = speed_perimeter();
    Flow pattern_line = Flow(line_width, layer_height, nozzle_diameter);

    return speed * pattern_line.mm3_per_mm() * flow_mult;
};

// Tinman: typed speeds went straight into the pattern's G-code, which never passes the slicer's volumetric speed limit:
// PC-PBT with a 17 mm³/s limit printed at 20.4 and 24.4 mm³/s (INDX report). Like the PA line test, cap the speed with
// the filament the pattern prints with.
double CalibPressureAdvancePattern::speed_perimeter() const
{
    const auto *max_volumetric_speed = m_config.option<ConfigOptionFloats>("filament_max_volumetric_speed");
    return cap_speed_at_max_volumetric_speed(requested_speed_perimeter(),
                                             Flow(line_width(), height_layer(), m_config.opt_float("nozzle_diameter", 0)).mm3_per_mm(),
                                             max_volumetric_speed ? max_volumetric_speed->get_at(m_filament_idx) : 0.);
}

CustomGCode::Info CalibPressureAdvancePattern::generate_custom_gcodes(const DynamicPrintConfig &config,
                                                                      bool                      is_bbl_machine,
                                                                      const ModelObject        &object,
                                                                      const Vec3d              &origin)
{
    std::stringstream gcode;
    gcode << "; start pressure advance pattern for layer\n";

        refresh_setup(config, is_bbl_machine, object, origin);

    // Tinman: the GUI makes this G-code before a slice sets GCodeProcessor::s_IsBBLPrinter, so a fresh session's
    // first slice got Bambu tags on other printers. Their processor then read the whole first layer as start
    // G-code, halving the shown model time (K2 report, 2026-11-20).
    const std::string& role_tag = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, is_bbl_machine);

    gcode << move_to(Vec2d(m_starting_point.x(), m_starting_point.y()), *m_writer, "Move to start XY position");
    gcode << m_writer->travel_to_z(height_first_layer() + height_z_offset(), "Move to start Z position");
    gcode << m_writer->set_pressure_advance(m_params.start);

    const DrawBoxOptArgs default_box_opt_args(wall_count(), height_first_layer(), line_width_first_layer(),
                                              speed_adjust(speed_first_layer()));

    // create anchoring frame
    //pattern uses outer wall speed/width
    gcode << ";" << role_tag << "Outer wall\n";
    gcode << draw_box(*m_writer, m_starting_point.x(), m_starting_point.y(), print_size_x(), frame_size_y(), default_box_opt_args);

    // create tab for numbers
    DrawBoxOptArgs draw_box_opt_args = default_box_opt_args;
    draw_box_opt_args.is_filled      = true;
    draw_box_opt_args.num_perimeters = wall_count();
    //draw box as bottom surface, so numbers are clearly visible on top
    gcode << ";" << role_tag << "Bottom surface\n";
    gcode << draw_box(*m_writer, m_starting_point.x(), m_starting_point.y() + frame_size_y() + line_spacing_first_layer(),
                      print_size_x(),
                      max_numbering_height() + line_spacing_first_layer() + m_glyph_padding_vertical * 2, draw_box_opt_args);

    std::vector<CustomGCode::Item> gcode_items;
    const int                      num_patterns = get_num_patterns(); // "cache" for use in loops

    const double zhop_config_value = m_config.option<ConfigOptionFloats>("z_hop")->get_at(m_filament_idx);
    const auto accel = accel_perimeter();

    // Draw pressure advance pattern
    // pattern uses outer wall speed, label it as such
    gcode << ";" << role_tag << "Outer wall\n";
    for (int i = 0; i < m_num_layers; ++i) {
        const double layer_height = height_first_layer() + height_z_offset() + (i * height_layer());
        const double zhop_height = layer_height + zhop_config_value;

        if (i > 0) {
            gcode << "; end pressure advance pattern for layer\n";
            CustomGCode::Item item;
            item.print_z = height_first_layer() + (i - 1) * height_layer();
            item.type    = CustomGCode::Type::Custom;
            item.extra   = gcode.str();
            gcode_items.push_back(item);

            gcode = std::stringstream(); // reset for next layer contents
            gcode << "; start pressure advance pattern for layer\n";

            gcode << m_writer->travel_to_z(layer_height, "Move to layer height");
            gcode << m_writer->reset_e();
        }

        // line numbering
        if (i == 1) {
            m_number_len = max_numbering_length();

            gcode << m_writer->set_pressure_advance(m_params.start);

            double number_e_per_mm = e_per_mm(line_width(), height_layer(),
                                              m_config.option<ConfigOptionFloats>("nozzle_diameter")->get_at(0),
                                              m_config.option<ConfigOptionFloats>("filament_diameter")->get_at(m_filament_idx),
                                              m_config.option<ConfigOptionFloats>("filament_flow_ratio")->get_at(m_filament_idx));

            // glyph on every other line
            gcode << ";" << role_tag << "Outer wall\n";
            for (int j = 0; j < num_patterns; j += 2) {
                gcode << draw_number(glyph_start_x(j), m_starting_point.y() + frame_size_y() + m_glyph_padding_vertical + line_width(),
                                     m_params.start + (j * m_params.step), m_draw_digit_mode, line_width(), number_e_per_mm,
                                     speed_adjust(speed_first_layer()), *m_writer);
            }

            // flow value
            int line_num = num_patterns + 2;
            gcode << draw_number(glyph_start_x(line_num), m_starting_point.y() + frame_size_y() + m_glyph_padding_vertical + line_width(),
                                 flow_val(), m_draw_digit_mode, line_width(), number_e_per_mm,
                                 speed_adjust(speed_first_layer()), *m_writer);

            // acceleration
            line_num = num_patterns + 4;
            gcode << draw_number(glyph_start_x(line_num), m_starting_point.y() + frame_size_y() + m_glyph_padding_vertical + line_width(),
                                 accel, m_draw_digit_mode, line_width(), number_e_per_mm,
                                 speed_adjust(speed_first_layer()), *m_writer);
        }


        double to_x        = m_starting_point.x() + pattern_shift();
        double to_y        = m_starting_point.y();
        double side_length = m_wall_side_length;

        // shrink first layer to fit inside frame
        if (i == 0) {
            double shrink = (line_spacing_first_layer() * (wall_count() - 1) + (line_width_first_layer() * (1 - m_encroachment))) /
                            std::sin(to_radians(m_corner_angle) / 2);
            side_length = m_wall_side_length - shrink;
            to_x += shrink * std::sin(to_radians(90) - to_radians(m_corner_angle) / 2);
            to_y += line_spacing_first_layer() * (wall_count() - 1) + (line_width_first_layer() * (1 - m_encroachment));
        } else {
            /* Draw a line at slightly slower accel and speed in order to trick gcode writer to force update acceleration and speed.
             * We do this since several tests may be generated by their own gcode writers which are
             * not aware about their neighbours updating acceleration/speed */
            gcode << m_writer->set_print_acceleration(std::max<int>(1, accel - 1));
            gcode << move_to(Vec2d(m_starting_point.x(), m_starting_point.y()), *m_writer, "Move to starting point", zhop_height, layer_height);
            gcode << draw_line(*m_writer, Vec2d(m_starting_point.x(), m_starting_point.y() + frame_size_y()), line_width(), height_layer(), speed_adjust(std::max<int>(1, speed_perimeter() - 1)), "Accel/flow trick line");
            gcode << m_writer->set_print_acceleration(accel);
        }

        double initial_x = to_x;
        double initial_y = to_y;

        gcode << move_to(Vec2d(to_x, to_y), *m_writer, "Move to pattern start",zhop_height,layer_height);

        for (int j = 0; j < num_patterns; ++j) {
            // increment pressure advance
            gcode << m_writer->set_pressure_advance(m_params.start + (j * m_params.step));
            gcode << ";" << role_tag << "Outer wall\n";
            for (int k = 0; k < wall_count(); ++k) {
                to_x += std::cos(to_radians(m_corner_angle) / 2) * side_length;
                to_y += std::sin(to_radians(m_corner_angle) / 2) * side_length;

                auto draw_line_arg_height = i == 0 ? height_first_layer() : height_layer();
                auto draw_line_arg_line_width = line_width(); // don't use line_width_first_layer so results are consistent across all layers
                auto draw_line_arg_speed   = i == 0 ? speed_adjust(speed_first_layer()) : speed_adjust(speed_perimeter());
                auto draw_line_arg_comment = "Print pattern wall";
                gcode << draw_line(*m_writer, Vec2d(to_x, to_y), draw_line_arg_line_width, draw_line_arg_height, draw_line_arg_speed, draw_line_arg_comment);

                to_x -= std::cos(to_radians(m_corner_angle) / 2) * side_length;
                to_y += std::sin(to_radians(m_corner_angle) / 2) * side_length;

                gcode << draw_line(*m_writer, Vec2d(to_x, to_y), draw_line_arg_line_width, draw_line_arg_height, draw_line_arg_speed, draw_line_arg_comment);

                to_y = initial_y;
                if (k != wall_count() - 1) {
                    // perimeters not done yet. move to next perimeter
                    to_x += line_spacing_angle();
                    gcode << move_to(Vec2d(to_x, to_y), *m_writer, "Move to start next pattern wall", zhop_height, layer_height); // Call move to command with XY as well as z hop and layer height to invoke and undo z lift
                } else if (j != num_patterns - 1) {
                    // patterns not done yet. move to next pattern
                    to_x += m_pattern_spacing + line_width();
                    gcode << move_to(Vec2d(to_x, to_y), *m_writer, "Move to next pattern", zhop_height, layer_height); // Call move to command with XY as well as z hop and layer height to invoke and undo z lift
                } else if (i != m_num_layers - 1) {
                    // layers not done yet. move back to start
                    to_x = initial_x;
                    gcode << move_to(Vec2d(to_x, to_y), *m_writer, "Move back to start position", zhop_height, layer_height); // Call move to command with XY as well as z hop and layer height to invoke and undo z lift
                    gcode << m_writer->reset_e(); // reset extruder before printing placeholder cube to avoid over extrusion
                } else {
                    // everything done
                }
            }
        }
    }

    gcode << m_writer->reset_e();
    gcode << m_writer->set_pressure_advance(m_params.start);
    gcode << "; end pressure advance pattern for layer\n";

    CustomGCode::Item item;
    item.print_z = max_layer_z();
    item.type    = CustomGCode::Type::Custom;
    item.extra   = gcode.str();
    gcode_items.push_back(item);

    CustomGCode::Info info;
    info.mode   = CustomGCode::Mode::SingleExtruder;
    info.gcodes = gcode_items;

    return info;
}

void CalibPressureAdvancePattern::set_start_offset(const Vec3d &offset)
{
    m_starting_point = offset;
    m_is_start_point_fixed = true;
}

Vec3d CalibPressureAdvancePattern::get_start_offset()
{
    return m_starting_point;
}

double CalibPressureAdvancePattern::line_width_first_layer() const
{
    // TODO: FIXME: find out current filament/extruder?
    const double nozzle_diameter = m_config.opt_float("nozzle_diameter", m_params.extruder_id);
    const double width           = m_config.get_abs_value("initial_layer_line_width", nozzle_diameter);
    if (width <= 0.)
        return Flow::auto_extrusion_width(frExternalPerimeter, nozzle_diameter);
    return width;
};

double CalibPressureAdvancePattern::line_width() const
{
    // TODO: FIXME: find out current filament/extruder?
    const double nozzle_diameter = m_config.opt_float("nozzle_diameter", 0);
    const double width           = m_config.get_abs_value("line_width", nozzle_diameter);
    if (width <= 0.)
        return Flow::auto_extrusion_width(frExternalPerimeter, nozzle_diameter);
    return width;
};

void CalibPressureAdvancePattern::refresh_setup(const DynamicPrintConfig &config,
                                                bool                      is_bbl_machine,
                                                const ModelObject         &object,
                                                const Vec3d              &origin)
{
    m_config = config;
    m_config.apply(object.config.get(), true);
    m_config.apply(object.volumes.front()->config.get(), true);
    // The pattern prints with the object's filament; extruder_id() counts from 1, and 0 is the first filament too.
    m_filament_idx = std::max(0, object.volumes.front()->extruder_id() - 1);
    m_glyph_scale  = glyph_scale();

    // The filament's own retraction settings replace the printer's, as they do when a print is sliced.
    for (const std::string key : {"deretraction_speed", "retract_restart_extra", "retraction_length", "retraction_minimum_travel",
                                  "retraction_speed", "z_hop"}) {
        const auto *own = m_config.option<ConfigOptionFloatsNullable>("filament_" + key);
        if (own != nullptr && size_t(m_filament_idx) < own->size() && !own->is_nil(m_filament_idx))
            m_config.option<ConfigOptionFloats>(key, true)->set_at(own, m_filament_idx, m_filament_idx);
    }

    _refresh_starting_point(object);
    _refresh_writer(is_bbl_machine, origin);
}

void CalibPressureAdvancePattern::_refresh_starting_point(const ModelObject &object)
{
    if (m_is_start_point_fixed)
        return;

    const BoundingBoxf3 bbox  = object.instance_bounding_box(*object.instances.front(), false);
    const Vec2d         start = starting_point(BoundingBoxf(to_2d(bbox.min), to_2d(bbox.max)));
    m_starting_point          = Vec3d(start.x(), start.y(), 0);
}

Vec2d CalibPressureAdvancePattern::starting_point(const BoundingBoxf &handle_box) const
{
    if (m_is_start_point_fixed)
        return to_2d(m_starting_point);
    return {handle_box.min.x() - m_handle_spacing,
            handle_box.max.y() - std::sin(to_radians(m_corner_angle) / 2) * m_wall_side_length - handle_box.size().y() / 2};
}

BoundingBoxf CalibPressureAdvancePattern::footprint(const BoundingBoxf &handle_box) const
{
    // As generate_custom_gcodes() draws them: the frame from the starting point, then the number tab above it.
    const Vec2d  start = starting_point(handle_box);
    const double top   = start.y() + frame_size_y() + line_spacing_first_layer() + max_numbering_height() +
                       line_spacing_first_layer() + m_glyph_padding_vertical * 2;
    BoundingBoxf area(start, Vec2d(start.x() + print_size_x(), top));
    area.merge(handle_box);
    area.offset(line_width_first_layer());
    return area;
}

void CalibPressureAdvancePattern::_refresh_writer(bool is_bbl_machine, const Vec3d &origin)
{
    PrintConfig print_config;
    print_config.apply(m_config, true);

    // ORCA-Belt: the pattern is drawn in logical bed coordinates directly on
    // the build surface — on a belt printer that means the belt plane, which
    // needs the machine kinematics (axis remap + frame shear/scale) with the
    // coordinates interpreted as world points (see set_world_coordinates).
    if (print_config.belt_printer.value) {
        auto belt_writer = std::make_shared<GCodeWriter>();
        install_belt_kinematics(*belt_writer, print_config, /*world_coordinates=*/true);
        const int rx = int(print_config.gcode_remap_x.value);
        const int ry = int(print_config.gcode_remap_y.value);
        const int rz = int(print_config.gcode_remap_z.value);
        if (rx != 0 || ry != 1 || rz != 2) {
            belt_writer->set_axis_remap(rx, ry, rz);
            BoundingBoxf bbox_bed(print_config.printable_area.values);
            belt_writer->set_build_volume_max(Vec3d(bbox_bed.max.x(), bbox_bed.max.y(),
                                                    print_config.printable_height.value));
        }
        m_writer = std::move(belt_writer);
    } else if (m_writer && dynamic_cast<const BeltKinematics *>(&m_writer->kinematics()) != nullptr) {
        // Previously configured for a belt printer; drop back to a plain writer.
        m_writer = std::make_shared<GCodeWriter>();
    }

    m_writer->apply_print_config(print_config);
    m_writer->set_xy_offset(origin(0), origin(1));
    m_writer->set_is_bbl_machine(is_bbl_machine);
    m_writer->set_klipper_pressure_advance(is_fibreseek_printer(print_config));

    // The writer counts filaments from 0, as the slicer does. With the object's 1-based extruder it retracted with the
    // next filament's settings.
    m_writer->set_extruders({unsigned(m_filament_idx)});
    m_writer->set_extruder(m_filament_idx);
}

double CalibPressureAdvancePattern::object_size_x() const
{
    const double size = get_num_patterns() * ((wall_count() - 1) * line_spacing_angle()) +
                        (get_num_patterns() - 1) * (m_pattern_spacing + line_width()) +
                        std::cos(to_radians(m_corner_angle) / 2) * m_wall_side_length + line_spacing_first_layer() * wall_count();
    if (m_config.opt_float("nozzle_diameter", 0) < calib_label_resize_nozzle_diameter - EPSILON)
        return size;
    // Tinman: from a 0.6 mm nozzle the acceleration, the last number, ran past the tab's end (OrcaSlicer #14456), the
    // larger digits further still. Make the tab reach the number's end and the padding there is before the first one.
    const double accel_end = glyph_start_x(get_num_patterns() + 4) + glyph_length_x() - line_width() / 2 + m_glyph_padding_horizontal;
    return std::max(size, accel_end - m_starting_point.x() - pattern_shift());
}

double CalibPressureAdvancePattern::glyph_scale() const
{
    if (m_config.opt_float("nozzle_diameter", 0) < calib_label_resize_nozzle_diameter - EPSILON)
        return 1.;
    // A number goes on every other pattern: keep a digit's gap between neighbours, as for one digit and the next.
    const double pitch = 2 * ((wall_count() - 1) * line_spacing_angle() + line_width() + m_pattern_spacing);
    const double room  = (pitch - line_width()) / (2 * m_digit_segment_len + m_digit_gap_len);
    return std::max(1., std::min(line_width() / m_glyph_line_width, room));
}

double CalibPressureAdvancePattern::object_size_y() const
{
    return 2 * (std::sin(to_radians(m_corner_angle) / 2) * m_wall_side_length) + max_numbering_height() + m_glyph_padding_vertical * 2 +
           line_width_first_layer();
}

double CalibPressureAdvancePattern::glyph_start_x(int pattern_i) const
{
    // note that pattern_i is zero-based!
    // align glyph's start with first perimeter of specified pattern
    double x =
        // starting offset
        m_starting_point.x() + pattern_shift() +

        // width of pattern extrusions
        pattern_i * (wall_count() - 1) * line_spacing_angle() + // center to center distance of extrusions
        pattern_i * line_width() +                              // endcaps. center to end on either side = 1 line width

        // space between each pattern
        pattern_i * m_pattern_spacing;

    // align to middle of pattern walls
    x += wall_count() * line_spacing_angle() / 2;

    // shift so glyph is centered on pattern
    // m_digit_segment_len = half of X length of glyph
    x -= (glyph_length_x() / 2);

    return x;
}

double CalibPressureAdvancePattern::glyph_length_x() const
{
    // half of line_width sticks out on each side
    return line_width() + (2 * digit_segment_len());
}

double CalibPressureAdvancePattern::glyph_tab_max_x() const
{
    // only every other glyph is shown, starting with 1
    int num     = get_num_patterns();
    int max_num = (num % 2 == 0) ? num - 1 : num;

    // padding at end should be same as padding at start
    double padding = glyph_start_x(0) - m_starting_point.x();

    return glyph_start_x(max_num - 1) + // glyph_start_x is zero-based
           (glyph_length_x() - line_width() / 2) + padding;
}

size_t CalibPressureAdvancePattern::max_numbering_length() const
{
    std::string::size_type most_characters = 0;
    const int              num_patterns    = get_num_patterns();

    // note: only every other number is printed
    for (std::string::size_type i = 0; i < num_patterns; i += 2) {
        std::string sNumber = convert_number_to_string(m_params.start + (i * m_params.step));

        if (sNumber.length() > most_characters) {
            most_characters = sNumber.length();
        }
    }

    std::string sAccel = convert_number_to_string(accel_perimeter());
    most_characters = std::max(most_characters, sAccel.length());

    /* don't actually check flow value: we'll print as many fractional digits as fits */

    return std::min(most_characters, m_max_number_len);
}

double CalibPressureAdvancePattern::max_numbering_height() const
{
    std::string::size_type num_characters = max_numbering_length();
    return (num_characters * digit_segment_len()) + ((num_characters - 1) * digit_gap_len());
}

double CalibPressureAdvancePattern::pattern_shift() const
{
    return (wall_count() - 1) * line_spacing_first_layer() + line_width_first_layer() + m_glyph_padding_horizontal;
}

} // namespace Slic3r
