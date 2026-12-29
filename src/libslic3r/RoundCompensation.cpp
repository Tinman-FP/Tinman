#include "RoundCompensation.hpp"

#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "I18N.hpp"
#include "Line.hpp"
#include "LocalesUtils.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "format.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

// The number that text consists of, but for spaces around it.
static std::optional<double> parse_number(std::string text)
{
    const auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    text.erase(text.begin(), std::find_if_not(text.begin(), text.end(), is_space));
    text.erase(std::find_if_not(text.rbegin(), text.rend(), is_space).base(), text.end());
    if (text.empty())
        return {};
    size_t       end   = 0;
    const double value = string_to_double_decimal_point(text, &end);
    return end == text.size() && std::isfinite(value) ? std::optional<double>(value) : std::nullopt;
}

std::optional<SizeCorrections> parse_size_corrections(const std::string &text, std::string *error)
{
    const auto fail = [error](const std::string &reason) {
        if (error != nullptr)
            *error = reason;
        return std::nullopt;
    };
    SizeCorrections corrections;
    if (std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c) != 0; }))
        return corrections;
    std::istringstream list(text);
    for (std::string item; std::getline(list, item, ',');) {
        const size_t colon = item.find(':');
        const auto   diameter   = colon == std::string::npos ? std::nullopt : parse_number(item.substr(0, colon));
        const auto   correction = colon == std::string::npos ? std::nullopt : parse_number(item.substr(colon + 1));
        if (!diameter || !correction)
            return fail(_u8L("Enter diameters and corrections in mm like this: 3:0.24, 5:0.12, 10:0.08"));
        if (*diameter <= 0.)
            return fail(_u8L("Diameters have to be over 0 mm."));
        if (std::abs(*correction) > max_size_correction)
            return fail(format(_u8L("A diameter can't be corrected by more than %1% mm."), max_size_correction));
        corrections.push_back({*diameter, *correction});
    }
    std::sort(corrections.begin(), corrections.end(), [](const SizeCorrection &a, const SizeCorrection &b) { return a.diameter < b.diameter; });
    if (std::adjacent_find(corrections.begin(), corrections.end(),
                           [](const SizeCorrection &a, const SizeCorrection &b) { return b.diameter - a.diameter < EPSILON; }) != corrections.end())
        return fail(_u8L("Each diameter can have only one correction."));
    return corrections;
}

std::string size_corrections_to_string(const SizeCorrections &corrections)
{
    std::string text;
    for (const SizeCorrection &entry : corrections)
        text += (text.empty() ? "" : ", ") + float_to_string_decimal_point(entry.diameter) + ":" + float_to_string_decimal_point(entry.correction);
    return text;
}

double size_correction(const SizeCorrections &corrections, double diameter)
{
    if (corrections.empty())
        return 0.;
    const auto above = std::find_if(corrections.begin(), corrections.end(), [diameter](const SizeCorrection &entry) { return entry.diameter >= diameter; });
    if (above == corrections.begin())
        return corrections.front().correction;
    if (above == corrections.end())
        return corrections.back().correction;
    const SizeCorrection &below = *std::prev(above);
    return below.correction + (above->correction - below.correction) * (diameter - below.diameter) / (above->diameter - below.diameter);
}

Roundness measure_roundness(const Polygon &polygon)
{
    Roundness result;
    result.center   = polygon.centroid();
    double min_point = std::numeric_limits<double>::max(), min_edge = std::numeric_limits<double>::max(), max_edge = 0., sum = 0.;
    for (const Line &edge : polygon.lines()) {
        const double point  = edge.a.distance_to(result.center);
        const double middle = result.center.distance_to(Point((edge.a + edge.b) / 2));
        min_point           = std::min(min_point, point);
        result.max_radius   = std::max(result.max_radius, point);
        min_edge            = std::min(min_edge, middle);
        max_edge            = std::max(max_edge, middle);
        sum += point;
    }
    if (!polygon.points.empty()) {
        result.mean_radius  = sum / double(polygon.points.size());
        result.point_spread = result.max_radius - min_point;
        result.edge_spread  = max_edge - min_edge;
    }
    return result;
}

std::optional<RoundOutline> find_round_outline(const Polygon &outline)
{
    // A point in the middle of an edge, as where two painted regions meet, does not make a circle less round.
    Polygon simplified = outline;
    simplified.douglas_peucker(scaled<double>(0.005));
    // A nut trap, a square pocket or a hexagonal post is meant to have its corners.
    if (simplified.points.size() <= 8)
        return {};
    const Roundness roundness = measure_roundness(simplified);
    const double    tolerance = std::max(scaled<double>(0.02), 0.01 * roundness.mean_radius);
    if (roundness.point_spread > tolerance || roundness.edge_spread > tolerance)
        return {};
    return RoundOutline{roundness.center, unscaled<double>(2. * roundness.mean_radius)};
}

// Returns the change of the radius, scaled and without its sign. 0 for an outline that is not round.
static double compensate_round_outline(Polygon &outline, RoundShape shape, const CorrectionsFor &corrections_for)
{
    const std::optional<RoundOutline> round = find_round_outline(outline);
    if (!round)
        return 0.;
    // What is narrowed keeps at least half its size.
    const double diameter = std::max(round->diameter + size_correction(corrections_for(outline, shape), round->diameter), 0.5 * round->diameter);
    if (std::abs(diameter - round->diameter) <= EPSILON)
        return 0.;
    // Moving the points outwards keeps the circle's own points, which an offset would not.
    const Vec2d center = round->center.cast<double>();
    for (Point &point : outline.points)
        point = Point(Vec2d(center + (point.cast<double>() - center) * (diameter / round->diameter)));
    return scaled<double>(0.5 * std::abs(diameter - round->diameter));
}

double compensate_round_outlines(ExPolygons &slices, const CorrectionsFor &corrections_for)
{
    double     largest_change = 0.;
    ExPolygons compensated;
    compensated.reserve(slices.size());
    for (const ExPolygon &slice : slices) {
        ExPolygon changed = slice;
        double    change  = compensate_round_outline(changed.contour, RoundShape::Boss, corrections_for);
        for (Polygon &hole : changed.holes) {
            change = std::max(change, compensate_round_outline(hole, RoundShape::Hole, corrections_for));
            hole.make_counter_clockwise();
        }
        if (change > 0.)
            append(compensated, diff_ex(Polygons{changed.contour}, union_(changed.holes)));
        else
            compensated.push_back(slice);
        largest_change = std::max(largest_change, change);
    }
    if (largest_change > 0.)
        // A narrowed hole or a widened boss may have met what stands next to it.
        slices = union_ex(compensated);
    return largest_change;
}

} // namespace Slic3r
