#pragma once

#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;
class ModelObject;

// Tinman: the adaptive layer height test. A ladder of bands, each printed at its own layer height, shows the thinnest and
// thickest layers the nozzle and filament print well. Those become the printer's layer height limits, which adaptive
// layer height stays within. A part printed twice, with the process's layer height and with adaptive layer height, then
// shows what it gains.

// The ladder (resources/calib/layer_height/layer_ladder.stl): 6 bands of 6 mm, the thinnest layers at the bottom.
static constexpr double layer_ladder_band_height = 6.;
static constexpr int    layer_ladder_bands       = 6;

struct LayerHeightLimits
{
    double min{0.};
    double max{0.};
};

// The layer height limits of the printer's first extruder, as the slicer applies them: a limit of 0 means its default.
LayerHeightLimits printer_layer_height_limits(const DynamicPrintConfig &printer_config);

// Sets the limits of every extruder that has the first one's nozzle diameter.
void set_printer_layer_height_limits(DynamicPrintConfig &printer_config, const LayerHeightLimits &limits);

// 20 to 70 % of the nozzle diameter, and at least as wide as the printer's own limits up to 80 %.
LayerHeightLimits suggest_layer_ladder(const LayerHeightLimits &printer_limits, double nozzle_diameter);

// The layer heights of the ladder's bands from the bottom, evenly spaced from min to max in steps of 0.01 mm.
std::vector<double> layer_ladder_heights(const LayerHeightLimits &limits);

// The height ranges, in mm above the bed, that print the ladder's bands at these layer heights.
std::vector<std::pair<double, double>> layer_ladder_ranges();

// Why limits can't be used with a nozzle of this diameter and, if it is given, with this layer height of the process.
enum class LayerHeightIssue { None, NotPositive, Reversed, TooThick, ProcessOutside };
LayerHeightIssue check_layer_height_limits(const LayerHeightLimits &limits, double nozzle_diameter, double process_layer_height = 0.);

// "0.08,0.28". Anything else leaves limits as they are.
std::string layer_height_limits_to_string(const LayerHeightLimits &limits);
bool        parse_layer_height_limits(const std::string &text, LayerHeightLimits &limits);

// The Variable layer height tool's slider: 0 for the finest detail, 1 for the fastest print. At its middle, slopes over
// about 25 degrees print no finer than the process's layer height, so the test starts lower.
static constexpr float adaptive_layer_height_quality = 0.3f;

// Gives the object the layer heights that the tool's Adaptive button and then its Smooth button, with Keep min, give it.
// Without Keep min, smoothing thickens the thin layers that a shallow slope needs.
void apply_adaptive_layer_height(const DynamicPrintConfig &full_config, ModelObject &object, float quality = adaptive_layer_height_quality);

} // namespace Slic3r
