#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Point.hpp"
#include "RoundCompensation.hpp"

namespace Slic3r {

// Tinman: the tests behind adaptive hole and boss compensation. A plate with round holes or bosses of several sizes prints with
// the filament's present corrections. What they still miss is added to those corrections, so that printing the plate again
// checks the result, and saving the new readings refines it. A size left out keeps the correction it has. An offset rarely moves
// a wall by exactly its own value.

// The plates have a hole or a boss of each size, in mm, in each of their two rows. Row B is in reverse order, so that a drift
// across the plate shows. They are resources/calib/hole_size/hole_plate.stl and resources/calib/boss_size/boss_plate.stl.
const std::vector<double>& size_test_diameters(RoundShape shape);
static constexpr size_t    size_test_rows = 2;

// Both plates on one bed, the hole plate in front: the middle of each from the middle of the bed, and the room they take, in mm.
// They stand far enough apart that the brim of the boss plate does not reach into the holes.
struct SizePlatesLayout
{
    double hole_plate_y;
    double boss_plate_y;
    Vec2d  size;
};
SizePlatesLayout place_size_plates(double brim_width);

struct RoundSizeTest
{
    explicit RoundSizeTest(RoundShape shape, SizeCorrections printed_with = {}, std::optional<double> xy_compensation = {});

    RoundShape      shape;
    SizeCorrections printed_with; // the filament's corrections when the plate was printed
    // The process's X-Y hole or contour compensation at that time, in mm per side. Tests that older versions kept have none.
    std::optional<double> xy_compensation;
    // The measured diameters in mm, of the plate's sizes and of rows A and B.
    std::vector<std::array<std::optional<double>, size_test_rows>> readings;
};

// For the app's settings, which keep a test while it prints. Returns nothing for a text that is not a test of this shape.
std::string                  round_size_test_to_json(const RoundSizeTest &test);
std::optional<RoundSizeTest> round_size_test_from_json(const std::string &text, RoundShape shape);

enum class SizeTestIssue {
    // Errors: these readings can't be saved.
    NoReadings,       // nothing is measured, or the corrections would have fewer than two sizes
    Unlikely,         // a reading is too far from the size it belongs to
    CorrectionTooBig, // the sum would exceed max_size_correction
    // To look at again.
    RowsDiffer,       // the two readings of a size are too far apart
    Uneven,           // a correction does not lie near the line between its neighbours'
};

struct SizeTestReview
{
    SizeCorrections                                 corrections; // for the filament; empty while there is an error
    std::vector<std::pair<SizeTestIssue, double>>   issues;      // each with its diameter, or 0
    double                                          largest_error{0.}; // of a size's mean reading, without its sign
    bool has_error() const;
};
SizeTestReview review_round_size_test(const RoundSizeTest &test);
// How much larger the sizes print since the plate was printed, in mm of diameter, because the process's X-Y compensation changed.
// The corrections come on top of it, so they are off by as much.
double         xy_compensation_change(const RoundSizeTest &test, double present);
// Whether the readings give other corrections than the ones the filament has.
bool           has_unsaved_corrections(const RoundSizeTest &test, const SizeCorrections &present);

// Readings of one size further apart than this, or this far off their neighbours, are more than the noise of a print.
static constexpr double size_test_noise = 0.15;
// With every size this near, the corrections are done: another round would follow the noise.
static constexpr double size_test_tolerance = 0.1;

} // namespace Slic3r
