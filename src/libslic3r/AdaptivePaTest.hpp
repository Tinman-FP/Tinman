#pragma once

#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;

// Tinman: the adaptive pressure advance (PA) test. It prints one PA pattern for each speed and acceleration of a
// process, turns the best PA read from each pattern into the filament's adaptive PA measurements, and prints a tower
// whose bands alternate between fixed and adaptive PA to compare the two on one part.

// One pattern: what it prints at, and the best PA read from it once it is printed.
struct AdaptivePaPoint
{
    double                speed{0.};        // mm/s, within the filament's max volumetric speed
    double                acceleration{0.}; // mm/s2
    double                flow{0.};         // mm3/s, the number printed beside the pattern and the one the model is looked up with
    std::optional<double> pa;
};

struct AdaptivePaPlan
{
    double                       start{0.};
    double                       end{0.};
    double                       step{0.};
    std::vector<double>          speeds;        // ascending
    std::vector<double>          accelerations; // ascending
    std::vector<AdaptivePaPoint> points;        // every speed at the first acceleration, then at the next one
};

// The patterns that cover the flows and accelerations full_config prints a part's walls, infill and solid layers at.
// Adaptive PA holds the nearest measured value outside the measured range, so the range starts at half the highest flow
// or below: a wall slowed down for a short layer or an overhang prints there. One acceleration is enough for a process
// whose accelerations are within 10 % of each other. The PA range is around the filament's own PA, if it has one.
AdaptivePaPlan plan_adaptive_pa_test(const DynamicPrintConfig &full_config, int filament_idx = 0, int extruder_idx = 0);

// The points of patterns printed at these speeds and accelerations with full_config, in the order the patterns are laid out.
std::vector<AdaptivePaPoint> adaptive_pa_points(const DynamicPrintConfig &full_config, const std::vector<double> &speeds,
                                                const std::vector<double> &accelerations, int filament_idx = 0);

enum class AdaptivePaIssue {
    NoReadings,       // error: no pattern has a PA value
    OutOfRange,       // error: a PA below 0, or 2 and above
    SingleFlow,       // error: an acceleration with one reading only, which the model would leave out
    MissingReadings,  // some patterns have no value
    AtRangeEdge,      // the best value is the first or last printed, so a better one may lie outside the range
    RisesWithFlow,    // PA rises with the flow by more than a step: a misread pattern, or a slipping or starved extruder
    FixedIsEnough,    // every reading is within one step, so adaptive PA would change nothing that can be seen
};

struct AdaptivePaReview
{
    std::vector<AdaptivePaIssue> issues;
    std::string                  model;  // the filament's adaptive_pressure_advance_model; empty while there is an error

    bool has(AdaptivePaIssue issue) const;
    bool has_error() const { return has(AdaptivePaIssue::NoReadings) || has(AdaptivePaIssue::OutOfRange) || has(AdaptivePaIssue::SingleFlow); }
};

// start, end and step are the PA range the patterns were printed with.
AdaptivePaReview review_adaptive_pa(const std::vector<AdaptivePaPoint> &points, double start, double end, double step);

// The points as text, so the readings can be entered after the print, in another session. Reading returns no points for
// text it can't read.
std::string                  adaptive_pa_points_to_json(const AdaptivePaPlan &plan);
std::optional<AdaptivePaPlan> adaptive_pa_points_from_json(const std::string &json);

// The check tower (resources/calib/pressure_advance/adaptive_pa_check.stl): 8 bands of 4 mm, fixed and adaptive PA in
// turn from the bottom. The upper half prints its walls at half speed, where a fixed PA is furthest from the best one.
static constexpr double adaptive_pa_check_band_height = 4.;
static constexpr int    adaptive_pa_check_bands       = 8;
// Whether the layer whose middle is at z above the tower's base prints with the fixed PA, and whether it prints its walls
// at half speed.
bool adaptive_pa_check_band_is_fixed(double z, double band_height);
bool adaptive_pa_check_band_is_slow(double z, double band_height);

} // namespace Slic3r
