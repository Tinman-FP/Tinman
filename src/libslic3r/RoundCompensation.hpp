#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ExPolygon.hpp"
#include "Point.hpp"
#include "Polygon.hpp"

namespace Slic3r {

// Tinman: adaptive hole and boss compensation. Round holes and round bosses print under their size, small ones by more than
// large ones, while straight walls come out right. So one value can't fit both. The filament has a table for its holes and one
// for its bosses, each with a correction for several diameters, which the size tests (RoundSizeTest.hpp) measure.

// A boss is any outline that is a full circle: also a pin, a post or a tube.
enum class RoundShape { Hole, Boss };

struct SizeCorrection
{
    double diameter{0.};   // of the hole or boss in the model, mm
    double correction{0.}; // what to add to that diameter, mm
    bool   operator==(const SizeCorrection &rhs) const { return diameter == rhs.diameter && correction == rhs.correction; }
};
using SizeCorrections = std::vector<SizeCorrection>; // in ascending order of diameter

// The largest correction, of either sign, that a table can have.
static constexpr double max_size_correction = 1.5;

// "3:0.24, 5:0.12". An empty text is an empty table. Returns nothing for text that is not a table, and why in error.
std::optional<SizeCorrections> parse_size_corrections(const std::string &text, std::string *error = nullptr);
std::string                    size_corrections_to_string(const SizeCorrections &corrections);

// Interpolated between the diameters of the table. Beyond its ends, that of the nearest one. 0 for an empty table.
double size_correction(const SizeCorrections &corrections, double diameter);

// How far the points of a polygon and the middles of its edges lie from its centroid. All scaled.
struct Roundness
{
    Point  center;
    double mean_radius{0.}, max_radius{0.}; // of the points
    double point_spread{0.}, edge_spread{0.};
};
Roundness measure_roundness(const Polygon &polygon);

struct RoundOutline
{
    Point  center;
    double diameter{0.}; // mm
};
// The circle that a hole or a contour of a slice was made from, or nothing if it is another shape.
std::optional<RoundOutline> find_round_outline(const Polygon &outline);

// Widens each round hole and boss by its correction, or narrows it if that is negative. corrections_for returns the table to
// use for an outline. Returns the largest change of a radius, scaled: with 0, the slices are untouched.
using CorrectionsFor = std::function<const SizeCorrections &(const Polygon &outline, RoundShape shape)>;
double compensate_round_outlines(ExPolygons &slices, const CorrectionsFor &corrections_for);

} // namespace Slic3r
