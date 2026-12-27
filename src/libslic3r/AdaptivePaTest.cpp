#include "AdaptivePaTest.hpp"

#include "BoundingBox.hpp"
#include "Config.hpp"
#include "Emboss.hpp"
#include "ExPolygon.hpp"
#include "Flow.hpp"
#include "LocalesUtils.hpp"
#include "Model.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "PrintConfig.hpp"
#include "TriangleMesh.hpp"
#include "admesh/stl.h"
#include "calib.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

namespace Slic3r {

namespace {

template<class Option> double option_at(const DynamicPrintConfig &config, const char *key, int idx)
{
    const auto *option = config.option<Option>(key);
    return option != nullptr && !option->values.empty() ? option->get_at(size_t(idx)) : 0.;
}

double nozzle_diameter(const DynamicPrintConfig &config, int extruder_idx) { return option_at<ConfigOptionFloats>(config, "nozzle_diameter", extruder_idx); }

double flow_ratio(const DynamicPrintConfig &config, int filament_idx)
{
    const double ratio = option_at<ConfigOptionFloats>(config, "filament_flow_ratio", filament_idx);
    return ratio > 0. ? ratio : 1.;
}

double line_area(const DynamicPrintConfig &config, double width, double nozzle)
{
    if (width <= 0.)
        width = config.get_abs_value("line_width", nozzle);
    if (width <= 0.)
        width = Flow::auto_extrusion_width(frPerimeter, float(nozzle));
    return Flow(float(width), float(config.opt_float("layer_height")), float(nozzle)).mm3_per_mm();
}

// The lines the PA is read from: a tower's outer wall, or a PA pattern's lines, which are drawn at 112.5 % of the nozzle
// (SuggestedConfigCalibPAPattern).
double test_line_area(const DynamicPrintConfig &config, AdaptivePaShape shape, double nozzle)
{
    if (shape == AdaptivePaShape::Towers)
        return line_area(config, config.get_abs_value("outer_wall_line_width", nozzle), nozzle);
    double ratio = 112.5;
    for (const auto &[key, percent] : SuggestedConfigCalibPAPattern().nozzle_ratio_pairs)
        if (key == "line_width")
            ratio = percent;
    return line_area(config, nozzle * ratio / 100., nozzle);
}

struct Feature
{
    const char *speed;
    const char *acceleration;
    const char *line_width;
};

// The features that make up most of a part. A bridge has its own PA setting, and support and the first layer print on their own terms.
constexpr Feature features[] = {
    {"outer_wall_speed", "outer_wall_acceleration", "outer_wall_line_width"},
    {"inner_wall_speed", "inner_wall_acceleration", "inner_wall_line_width"},
    {"sparse_infill_speed", "sparse_infill_acceleration", "sparse_infill_line_width"},
    {"internal_solid_infill_speed", "internal_solid_infill_acceleration", "internal_solid_infill_line_width"},
};

double positive_value_at(const DynamicPrintConfig &config, const char *key, int extruder_idx)
{
    return config.option(key) != nullptr ? std::max(0., config.get_abs_value_at(key, size_t(extruder_idx))) : 0.;
}

// The step from 1, 2 or 5 times a power of ten that divides range into about 12 steps, but no finer than PA can be read.
double pa_step(double range)
{
    const double raw   = std::max(range / 12., 0.001);
    const double power = std::pow(10., std::floor(std::log10(raw) + EPSILON));
    for (const double multiple : {1., 2., 5.})
        if (raw <= multiple * power * 1.5)
            return multiple * power;
    return 10. * power;
}

std::string number(double value, int decimals)
{
    std::string text = float_to_string_decimal_point(value, decimals);
    if (text.find('.') != std::string::npos) {
        text.erase(text.find_last_not_of('0') + 1);
        if (!text.empty() && text.back() == '.')
            text.pop_back();
    }
    return text;
}

indexed_triangle_set extrude(const ExPolygons &shape, double height)
{
    return Emboss::polygons2model(shape, Emboss::ProjectScale(std::make_unique<Emboss::ProjectZ>(height / SCALING_FACTOR), SCALING_FACTOR));
}

// The towers are no wider than the PA tower of the Calibration menu.
constexpr double max_tower_width = 70.;

} // namespace

std::vector<AdaptivePaPoint> adaptive_pa_points(const DynamicPrintConfig &config, AdaptivePaShape shape, const std::vector<double> &speeds,
                                                const std::vector<double> &accelerations, int filament_idx)
{
    // The test is made for the first nozzle, whichever extruder prints it.
    const double                 area = test_line_area(config, shape, nozzle_diameter(config, 0));
    const double                 mvs  = option_at<ConfigOptionFloats>(config, "filament_max_volumetric_speed", filament_idx);
    std::vector<AdaptivePaPoint> points;
    points.reserve(speeds.size() * accelerations.size());
    for (const double acceleration : accelerations)
        for (const double requested : speeds) {
            AdaptivePaPoint point;
            point.speed        = cap_speed_at_max_volumetric_speed(requested, area, mvs);
            point.acceleration = acceleration;
            point.flow         = point.speed * area * flow_ratio(config, filament_idx);
            points.push_back(point);
        }
    return points;
}

double adaptive_pa_max_acceleration(const DynamicPrintConfig &config, int extruder_idx)
{
    const auto       *flavor_option = config.option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    const GCodeFlavor flavor        = flavor_option != nullptr ? flavor_option->value : gcfMarlinLegacy;
    if (flavor != gcfMarlinLegacy && flavor != gcfMarlinFirmware && flavor != gcfKlipper && flavor != gcfRepRapFirmware)
        return 0.;
    double limit = option_at<ConfigOptionFloats>(config, "machine_max_acceleration_extruding", extruder_idx);
    if (flavor == gcfKlipper && limit > 0.)
        for (const char *key : {"machine_max_acceleration_x", "machine_max_acceleration_y"})
            if (const double axis = option_at<ConfigOptionFloats>(config, key, extruder_idx); axis > 0.)
                limit = std::min(limit, axis);
    return std::max(0., std::round(limit));
}

double adaptive_pa_tower_value(const AdaptivePaPlan &plan, double height)
{
    const double pa = plan.start + plan.step * std::floor(std::max(0., height));
    return std::round(std::min(pa, plan.end) * 1e5) / 1e5;
}

double adaptive_pa_tower_height(const AdaptivePaPlan &plan, double pa)
{
    return plan.step > 0. ? std::max(0., std::round((pa - plan.start) / plan.step)) : 0.;
}

std::pair<double, double> adaptive_pa_tower_widths(const std::vector<double> &speeds, const std::vector<double> &accelerations, double nozzle_diameter)
{
    // Speeding up from a corner and slowing down for the next one take v^2 / a together. The front edges are 1 / sqrt(2) of the width.
    double needed = 0.;
    if (!speeds.empty() && !accelerations.empty()) {
        const double speed        = *std::max_element(speeds.begin(), speeds.end());
        const double acceleration = *std::min_element(accelerations.begin(), accelerations.end());
        if (acceleration > 0.)
            needed = std::sqrt(2.) * speed * speed / acceleration;
    }
    const double smallest = std::clamp(needed, 35., max_tower_width);
    // The numbers on the back are two lines thick.
    return {smallest, std::clamp(std::max(needed + 20., 100. * nozzle_diameter), smallest, max_tower_width)};
}

AdaptivePaTowerBlock adaptive_pa_tower_block(size_t towers, size_t rows, double pitch)
{
    AdaptivePaTowerBlock block;
    if (towers == 0 || rows == 0)
        return block;
    const size_t columns = (towers + rows - 1) / rows;
    rows                 = (towers + columns - 1) / columns; // The last ones may have stayed empty
    block.size           = pitch * Vec2d(double(columns) + (rows > 1 ? 0.5 : 0.), double(rows));
    for (size_t i = 0; i < towers; ++i) {
        const size_t row = i / columns;
        block.places.emplace_back(pitch * Vec2d(double(i % columns) + (row % 2 == 1 ? 1. : 0.5), double(row) + 0.5) - 0.5 * block.size);
    }
    return block;
}

ModelObject &add_adaptive_pa_tower(Model &model, double speed, double acceleration, double width, double height, double nozzle_diameter)
{
    const std::string speed_text = number(speed, 0), acceleration_text = number(acceleration, 0);
    ModelObject      &tower      = *model.add_object();
    tower.name                   = "pa_tower_" + speed_text + "_" + acceleration_text;
    tower.add_instance();

    // The front corner and the two at the back are square, as in the Calibration menu's PA tower. A rear seam goes to the
    // point furthest back, so the ridge stands out more than the numbers beside it.
    const double    half  = 0.5 * width;
    const double    ridge = 2. * nozzle_diameter;
    const ExPolygon outline(Polygon{Point::new_scale(0., -half), Point::new_scale(half, 0.), Point::new_scale(half, half),
                                    Point::new_scale(ridge, half), Point::new_scale(0., half + ridge), Point::new_scale(-ridge, half),
                                    Point::new_scale(-half, half), Point::new_scale(-half, 0.)});
    tower.add_volume(TriangleMesh(extrude({outline}, height)));

    // The marks stand out by a little more than a line, from inside the tower. They keep clear of the ridge and the corners.
    constexpr double     sunk = 0.2, clearance = 1.;
    const double         depth = sunk + 1.25 * nozzle_diameter;
    indexed_triangle_set marks;
    for (const bool on_left : {true, false}) {
        const std::string &text   = on_left ? speed_text : acceleration_text;
        const Vec2d        size   = unscaled(get_extents(segment_digits(text, 1.)).size());
        const double       stroke = std::min({2. * nozzle_diameter, (half - ridge - 2. * clearance) / size.x(), (height - 2. * clearance) / size.y()});
        if (stroke <= 0.)
            continue;
        indexed_triangle_set digits = extrude(segment_digits(text, stroke), depth);
        // Upright on the back and read from behind: the text runs towards -X. The front corner points the other way.
        const double centre = 0.5 * (half + ridge);
        for (stl_vertex &v : digits.vertices)
            v = stl_vertex(float((on_left ? centre : -centre) - v.x()), float(half - sunk + v.z()), float(clearance + 0.5 * size.y() * stroke + v.y()));
        its_merge(marks, digits);
    }
    constexpr double tick_height = 0.6;
    for (int z = 5; z + tick_height < height; z += 5) {
        const double length = z % 10 == 0 ? 4. : 2.;
        for (const double x : {-half - depth + sunk, half - sunk}) {
            indexed_triangle_set tick = its_make_cube(depth, length, tick_height);
            its_translate(tick, Vec3f(float(x), float(half - clearance - length), float(z)));
            its_merge(marks, tick);
        }
    }
    tower.add_volume(TriangleMesh(std::move(marks)));

    // The acceleration is that of both walls. The default one goes with it, as no acceleration is set while that is zero.
    for (const char *key : {"outer_wall_speed", "inner_wall_speed"})
        tower.config.set_key_value(key, new ConfigOptionFloatsNullable{speed});
    for (const char *key : {"default_acceleration", "outer_wall_acceleration", "inner_wall_acceleration"})
        tower.config.set_key_value(key, new ConfigOptionFloatsNullable{acceleration});
    return tower;
}

AdaptivePaPlan plan_adaptive_pa_test(const DynamicPrintConfig &config, AdaptivePaShape shape, int filament_idx, int extruder_idx)
{
    AdaptivePaPlan plan;
    plan.shape = shape;

    const double nozzle      = nozzle_diameter(config, extruder_idx);
    const double ratio       = flow_ratio(config, filament_idx);
    const double mvs         = option_at<ConfigOptionFloats>(config, "filament_max_volumetric_speed", filament_idx);
    const double default_acc = positive_value_at(config, "default_acceleration", extruder_idx);
    const double machine_acc = adaptive_pa_max_acceleration(config, extruder_idx);

    double min_flow = 0., max_flow = 0., min_acc = 0., max_acc = 0.;
    for (const Feature &feature : features) {
        const double speed = positive_value_at(config, feature.speed, extruder_idx);
        if (speed <= 0.)
            continue;
        double flow = speed * line_area(config, config.get_abs_value(feature.line_width, nozzle), nozzle) * ratio;
        if (mvs > 0.)
            flow = std::min(flow, mvs);
        double acc = positive_value_at(config, feature.acceleration, extruder_idx);
        if (acc <= 0.)
            acc = default_acc;
        if (machine_acc > 0.)
            acc = std::min(acc, machine_acc);
        min_flow = min_flow > 0. ? std::min(min_flow, flow) : flow;
        max_flow = std::max(max_flow, flow);
        if (acc > 0.) {
            min_acc = min_acc > 0. ? std::min(min_acc, acc) : acc;
            max_acc = std::max(max_acc, acc);
        }
    }

    const double area = test_line_area(config, shape, nozzle) * ratio;
    double       high = std::floor(cap_speed_at_max_volumetric_speed(std::round(max_flow / area), area / ratio, mvs));
    for (const char *key : {"machine_max_speed_x", "machine_max_speed_y"})
        if (const double limit = option_at<ConfigOptionFloats>(config, key, extruder_idx); limit > 0.)
            high = std::min(high, std::floor(limit));
    double       low  = std::max(20., std::round(std::min(min_flow, 0.5 * max_flow) / area));
    // A flow limit low enough to keep every feature near 20 mm/s still needs three flows to show a trend.
    high = std::max(high, 6.);
    if (low > 0.7 * high)
        low = std::max(1., std::round(0.5 * high));
    plan.speeds = {low, std::round(0.5 * (low + high)), high};

    const auto round_acc = [machine_acc](double acc) {
        const double rounded = std::max(100., std::round(acc / 100.) * 100.);
        return machine_acc > 0. ? std::min(rounded, machine_acc) : rounded;
    };
    if (max_acc <= 0.)
        min_acc = max_acc = 1000.;
    plan.accelerations = max_acc > 1.1 * min_acc ? std::vector<double>{round_acc(min_acc), round_acc(max_acc)} :
                                                   std::vector<double>{round_acc(max_acc)};

    const bool   pa_on = option_at<ConfigOptionBools>(config, "enable_pressure_advance", filament_idx) > 0.;
    const double pa    = pa_on ? option_at<ConfigOptionFloats>(config, "pressure_advance", filament_idx) : 0.;
    if (pa > EPSILON) {
        const double from  = 0.4 * pa;
        const double to    = std::max(1.8 * pa, from + 0.024);
        const double step  = pa_step(to - from);
        const auto   at    = [step](double steps) { return std::round(steps * step * 1e4) / 1e4; };
        plan.step  = at(1.);
        plan.start = at(std::floor(from / step + EPSILON));
        plan.end   = at(std::ceil(to / step - EPSILON));
    } else {
        // The PA pattern's own range for a direct drive extruder.
        plan.start = 0.;
        plan.end   = 0.08;
        plan.step  = 0.005;
    }

    plan.points = adaptive_pa_points(config, shape, plan.speeds, plan.accelerations, filament_idx);
    return plan;
}

bool AdaptivePaReview::has(AdaptivePaIssue issue) const { return std::find(issues.begin(), issues.end(), issue) != issues.end(); }

AdaptivePaReview review_adaptive_pa(const std::vector<AdaptivePaPoint> &points, double start, double end, double step)
{
    AdaptivePaReview review;

    // Flow and PA by acceleration, in ascending order of both. Parts lowered to the same flow count once.
    std::map<double, std::map<double, double>> by_acceleration;
    bool   missing = false, out_of_range = false, at_edge = false;
    double min_pa = 0., max_pa = 0.;
    bool   any = false;
    for (const AdaptivePaPoint &point : points) {
        if (!point.pa) {
            missing = true;
            continue;
        }
        const double pa = *point.pa;
        if (!std::isfinite(pa) || pa < 0. || pa >= 2.) {
            out_of_range = true;
            continue;
        }
        by_acceleration[point.acceleration][point.flow] = pa;
        min_pa  = any ? std::min(min_pa, pa) : pa;
        max_pa  = any ? std::max(max_pa, pa) : pa;
        any     = true;
        at_edge = at_edge || (start > EPSILON && pa < start + 0.5 * step) || pa > end - 0.5 * step;
    }

    const double tolerance = step * 1.01;
    if (!any)
        review.issues.push_back(AdaptivePaIssue::NoReadings);
    if (out_of_range)
        review.issues.push_back(AdaptivePaIssue::OutOfRange);
    if (std::any_of(by_acceleration.begin(), by_acceleration.end(), [](const auto &entry) { return entry.second.size() < 2; }))
        review.issues.push_back(AdaptivePaIssue::SingleFlow);
    if (missing && any)
        review.issues.push_back(AdaptivePaIssue::MissingReadings);
    if (at_edge)
        review.issues.push_back(AdaptivePaIssue::AtRangeEdge);
    for (const auto &[acceleration, by_flow] : by_acceleration) {
        double lowest = by_flow.begin()->second;
        bool   rises  = false;
        for (const auto &[flow, pa] : by_flow) {
            rises  = rises || pa > lowest + tolerance;
            lowest = std::min(lowest, pa);
        }
        if (rises) {
            review.issues.push_back(AdaptivePaIssue::RisesWithFlow);
            break;
        }
    }
    if (any && !review.has_error() && max_pa - min_pa <= tolerance)
        review.issues.push_back(AdaptivePaIssue::FixedIsEnough);

    if (!review.has_error())
        for (const auto &[acceleration, by_flow] : by_acceleration)
            for (const auto &[flow, pa] : by_flow) {
                if (!review.model.empty())
                    review.model += '\n';
                review.model += number(pa, 4) + ',' + number(flow, 2) + ',' + number(acceleration, 0);
            }
    return review;
}

std::string adaptive_pa_points_to_json(const AdaptivePaPlan &plan)
{
    nlohmann::json j;
    j["shape"]  = plan.shape == AdaptivePaShape::Towers ? "towers" : "patterns";
    j["start"]  = plan.start;
    j["end"]    = plan.end;
    j["step"]   = plan.step;
    j["points"] = nlohmann::json::array();
    for (const AdaptivePaPoint &point : plan.points) {
        nlohmann::json entry = {{"speed", point.speed}, {"acceleration", point.acceleration}, {"flow", point.flow}};
        if (point.pa)
            entry["pa"] = *point.pa;
        j["points"].push_back(std::move(entry));
    }
    return j.dump();
}

std::optional<AdaptivePaPlan> adaptive_pa_points_from_json(const std::string &json)
{
    const nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
    if (!j.is_object() || !j.contains("points") || !j["points"].is_array() || j["points"].empty())
        return std::nullopt;
    AdaptivePaPlan plan;
    try {
        plan.shape = j.value("shape", "patterns") == "towers" ? AdaptivePaShape::Towers : AdaptivePaShape::Patterns;
        plan.start = j.at("start").get<double>();
        plan.end   = j.at("end").get<double>();
        plan.step  = j.at("step").get<double>();
        for (const nlohmann::json &entry : j["points"]) {
            AdaptivePaPoint point;
            point.speed        = entry.at("speed").get<double>();
            point.acceleration = entry.at("acceleration").get<double>();
            point.flow         = entry.at("flow").get<double>();
            if (entry.contains("pa"))
                point.pa = entry["pa"].get<double>();
            plan.points.push_back(point);
            for (auto [values, value] : {std::pair{&plan.speeds, point.speed}, std::pair{&plan.accelerations, point.acceleration}})
                if (std::find(values->begin(), values->end(), value) == values->end())
                    values->push_back(value);
        }
    } catch (const nlohmann::json::exception &) {
        return std::nullopt;
    }
    return plan;
}

bool adaptive_pa_check_band_is_fixed(double z, double band_height)
{
    return band_height <= 0. || int(std::floor(std::max(0., z) / band_height)) % 2 == 0;
}

bool adaptive_pa_check_band_is_slow(double z, double band_height) { return band_height > 0. && z >= 0.5 * adaptive_pa_check_bands * band_height; }

} // namespace Slic3r
