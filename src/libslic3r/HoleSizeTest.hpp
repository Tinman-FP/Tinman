#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "HoleCompensation.hpp"

namespace Slic3r {

// Tinman: the test behind adaptive hole compensation. A plate with round holes of several sizes prints with the filament's
// present hole corrections. What the holes still miss is added to those corrections, so that printing the plate again checks
// the result, and saving the new readings refines it. A size left out keeps the correction it has. An offset rarely moves a
// hole by exactly its own value.

// The plate (resources/calib/hole_size/hole_plate.stl): a hole of each size, in mm, in each of its two rows. Row B is in
// reverse order, so that a drift across the plate shows.
static constexpr std::array<double, 8> hole_test_diameters{2., 3., 4., 5., 6., 8., 10., 16.};
static constexpr size_t                hole_test_rows = 2;

struct HoleSizeTest
{
    HoleCorrections printed_with; // the filament's corrections when the plate was printed
    // The measured diameters in mm, of the sizes above and of rows A and B.
    std::array<std::array<std::optional<double>, hole_test_rows>, hole_test_diameters.size()> readings;
};

// For the app's settings, which keep a test while it prints. Returns nothing for a text that is not a test.
std::string                 hole_size_test_to_json(const HoleSizeTest &test);
std::optional<HoleSizeTest> hole_size_test_from_json(const std::string &text);

enum class HoleTestIssue {
    // Errors: these readings can't be saved.
    NoReadings,       // nothing is measured, or the corrections would have fewer than two sizes
    Unlikely,         // a reading is too far from the hole's size to be one
    CorrectionTooBig, // the sum would exceed max_hole_correction
    // To look at again.
    RowsDiffer,       // the two holes of a size are too far apart
    Uneven,           // a correction does not lie near the line between its neighbours'
};

struct HoleTestReview
{
    HoleCorrections                                 corrections; // for the filament; empty while there is an error
    std::vector<std::pair<HoleTestIssue, double>>   issues;      // each with the hole's diameter, or 0
    double                                          largest_error{0.}; // of a size's mean reading, without its sign
    bool has_error() const;
};
HoleTestReview review_hole_size_test(const HoleSizeTest &test);

// Readings of one size further apart than this, or this far off their neighbours, are more than the noise of a print.
static constexpr double hole_test_noise = 0.15;
// With every size this near, the corrections are done: another round would follow the noise.
static constexpr double hole_test_tolerance = 0.1;

} // namespace Slic3r
