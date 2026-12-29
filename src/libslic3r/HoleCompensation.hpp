#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ExPolygon.hpp"
#include "Point.hpp"
#include "Polygon.hpp"

namespace Slic3r {

// Tinman: adaptive hole compensation. Small round holes print further under their size than large ones, so one value for
// all holes can't fit both. The filament has a table with a correction for each of several hole diameters, which the hole
// size test (HoleSizeTest.hpp) measures.

struct HoleCorrection
{
    double diameter{0.};   // of the hole in the model, mm
    double correction{0.}; // what to add to that diameter, mm
    bool   operator==(const HoleCorrection &rhs) const { return diameter == rhs.diameter && correction == rhs.correction; }
};
using HoleCorrections = std::vector<HoleCorrection>; // in ascending order of diameter

// The largest correction, of either sign, that a table can have.
static constexpr double max_hole_correction = 1.5;

// "3:0.24, 5:0.12". An empty text is an empty table. Returns nothing for text that is not a table, and why in error.
std::optional<HoleCorrections> parse_hole_corrections(const std::string &text, std::string *error = nullptr);
std::string                    hole_corrections_to_string(const HoleCorrections &corrections);

// Interpolated between the diameters of the table. Beyond its ends, that of the nearest one. 0 for an empty table.
double hole_correction(const HoleCorrections &corrections, double diameter);

// How far the points of a polygon and the middles of its edges lie from its centroid. All scaled.
struct Roundness
{
    Point  center;
    double mean_radius{0.}, max_radius{0.}; // of the points
    double point_spread{0.}, edge_spread{0.};
};
Roundness measure_roundness(const Polygon &polygon);

struct RoundHole
{
    Point  center;
    double diameter{0.}; // mm
};
// The circle that a hole of a slice was made from, or nothing if it is another shape.
std::optional<RoundHole> find_round_hole(const Polygon &hole);

// Widens each round hole by its correction, or narrows it if that is negative. corrections_for returns the table to use for
// a hole. Returns the largest change of a radius, scaled: with 0, the slices are untouched.
double compensate_round_holes(ExPolygons &slices, const std::function<const HoleCorrections &(const Polygon &hole)> &corrections_for);

} // namespace Slic3r
