#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Point.hpp"

namespace Slic3r {

class DynamicPrintConfig;
class Model;
class ModelObject;

// Tinman: the adaptive pressure advance (PA) test. It prints one part for each speed and acceleration of a process, all
// on one plate, turns the best PA read from each into the filament's adaptive PA measurements, and prints a tower whose
// bands alternate between fixed and adaptive PA to compare the two on one part.

// The part printed for each speed and acceleration. Towers raise the PA by one step for each millimetre of height, the
// whole plate at once, so towers of different speeds share a print. A PA pattern has a line for each step.
enum class AdaptivePaShape { Towers, Patterns };

// One tower or pattern: what it prints at, and the best PA read from it once it is printed.
struct AdaptivePaPoint
{
    double                speed{0.};        // mm/s, within the filament's max volumetric speed
    double                acceleration{0.}; // mm/s2
    double                flow{0.};         // mm3/s, the number printed beside the pattern and the one the model is looked up with
    std::optional<double> pa;
};

struct AdaptivePaPlan
{
    AdaptivePaShape              shape{AdaptivePaShape::Towers};
    double                       start{0.};
    double                       end{0.};
    double                       step{0.};
    std::vector<double>          speeds;        // ascending
    std::vector<double>          accelerations; // ascending
    std::vector<AdaptivePaPoint> points;        // every speed at the first acceleration, then at the next one
};

// The parts that cover the flows and accelerations full_config prints a part's walls, infill and solid layers at.
// Adaptive PA holds the nearest measured value outside the measured range, so the range starts at half the highest flow
// or below: a wall slowed down for a short layer or an overhang prints there. One acceleration is enough for a process
// whose accelerations are within 10 % of each other. The PA range is around the filament's own PA, if it has one.
AdaptivePaPlan plan_adaptive_pa_test(const DynamicPrintConfig &full_config, AdaptivePaShape shape, int filament_idx = 0, int extruder_idx = 0);

// The highest acceleration a wall prints at, by the printer's limits as the G-code writer applies them. 0 is no limit.
double adaptive_pa_max_acceleration(const DynamicPrintConfig &full_config, int extruder_idx = 0);

// The points of parts printed at these speeds and accelerations with full_config, in the order the parts are laid out.
std::vector<AdaptivePaPoint> adaptive_pa_points(const DynamicPrintConfig &full_config, AdaptivePaShape shape, const std::vector<double> &speeds,
                                                const std::vector<double> &accelerations, int filament_idx = 0);

// The PA a tower prints with at a height above the bed: start in the first millimetre, then one step more in each. And the
// height, in whole millimetres, at which it changes to a PA.
double adaptive_pa_tower_value(const AdaptivePaPlan &plan, double height);
double adaptive_pa_tower_height(const AdaptivePaPlan &plan, double pa);

// The smallest and the preferred width of the towers of these speeds and accelerations. The edges that meet at the front
// corner are long enough to reach the highest speed at the lowest acceleration, and in the preferred width to hold it.
std::pair<double, double> adaptive_pa_tower_widths(const std::vector<double> &speeds, const std::vector<double> &accelerations, double nozzle_diameter);

// Where the towers stand from the centre of the block they make in this many rows of places as wide and deep as `pitch`, and
// the size of that block. Every other row stands half a place to the side. The nozzle goes from the ridge at the back of one
// tower to the next one's, and leaves strands on the walls it crosses. From a tower straight in front of another, that way
// led right past the front corner the PA is read from.
struct AdaptivePaTowerBlock
{
    Vec2d              size{Vec2d::Zero()};
    std::vector<Vec2d> places; // row by row, from the front left
};
AdaptivePaTowerBlock adaptive_pa_tower_block(size_t towers, size_t rows, double pitch);

// Adds a tower centred on its origin and standing on the bed. It is as deep as it is wide, with a square corner to the
// front, where the PA is read, and a ridge down the middle of the back, which takes a rear seam. Raised on the back are its speed (on the left) and
// its acceleration (on the right), and on both sides a tick at every 5 mm of height, twice as long at every 10 mm. Its
// walls print at that speed and acceleration.
ModelObject &add_adaptive_pa_tower(Model &model, double speed, double acceleration, double width, double height, double nozzle_diameter);

enum class AdaptivePaIssue {
    NoReadings,       // error: no part has a PA value
    OutOfRange,       // error: a PA below 0, or 2 and above
    SingleFlow,       // error: an acceleration with one reading only, which the model would leave out
    MissingReadings,  // some parts have no value
    AtRangeEdge,      // the best value is the first or last printed, so a better one may lie outside the range
    RisesWithFlow,    // PA rises with the flow by more than a step: a misread part, or a slipping or starved extruder
    FixedIsEnough,    // every reading is within one step, so adaptive PA would change nothing that can be seen
};

struct AdaptivePaReview
{
    std::vector<AdaptivePaIssue> issues;
    std::string                  model;  // the filament's adaptive_pressure_advance_model; empty while there is an error

    bool has(AdaptivePaIssue issue) const;
    bool has_error() const { return has(AdaptivePaIssue::NoReadings) || has(AdaptivePaIssue::OutOfRange) || has(AdaptivePaIssue::SingleFlow); }
};

// start, end and step are the PA range the parts were printed with.
AdaptivePaReview review_adaptive_pa(const std::vector<AdaptivePaPoint> &points, double start, double end, double step);

// The points as text, so the readings can be entered after the print, in another session. Reading returns no points for
// text it can't read. Text without a shape is from a build that printed patterns only.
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
