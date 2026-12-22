#include "AdaptiveLayerHeightTest.hpp"

#include "Config.hpp"
#include "LocalesUtils.hpp"
#include "Model.hpp"
#include "Point.hpp"
#include "Print.hpp"
#include "PrintConfig.hpp"
#include "Slicing.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

LayerHeightLimits printer_layer_height_limits(const DynamicPrintConfig &printer_config)
{
    return {Slicing::min_layer_height_from_nozzle(printer_config, 1), Slicing::max_layer_height_from_nozzle(printer_config, 1)};
}

void set_printer_layer_height_limits(DynamicPrintConfig &printer_config, const LayerHeightLimits &limits)
{
    const std::vector<double> &nozzles = printer_config.option<ConfigOptionFloats>("nozzle_diameter", true)->values;
    for (const auto &[key, limit] : {std::pair{"min_layer_height", limits.min}, std::pair{"max_layer_height", limits.max}}) {
        std::vector<double> &values = printer_config.option<ConfigOptionFloats>(key, true)->values;
        values.resize(std::max(values.size(), nozzles.size()), values.empty() ? 0. : values.front());
        for (size_t i = 0; i < values.size(); ++i)
            if (i >= nozzles.size() || std::abs(nozzles[i] - nozzles.front()) < EPSILON)
                values[i] = limit;
    }
}

LayerHeightLimits suggest_layer_ladder(const LayerHeightLimits &printer_limits, double nozzle_diameter)
{
    const auto hundredths = [](double value) { return std::round(value * 100.) / 100.; };
    return {hundredths(std::min(0.2 * nozzle_diameter, printer_limits.min)),
            hundredths(std::min(std::max(0.7 * nozzle_diameter, printer_limits.max), 0.8 * nozzle_diameter))};
}

std::vector<double> layer_ladder_heights(const LayerHeightLimits &limits)
{
    std::vector<double> heights;
    heights.reserve(layer_ladder_bands);
    for (int band = 0; band < layer_ladder_bands; ++band)
        heights.push_back(std::round((limits.min + (limits.max - limits.min) * band / (layer_ladder_bands - 1)) * 100.) / 100.);
    return heights;
}

std::vector<std::pair<double, double>> layer_ladder_ranges()
{
    std::vector<std::pair<double, double>> ranges;
    ranges.reserve(layer_ladder_bands);
    for (int band = 0; band < layer_ladder_bands; ++band)
        ranges.emplace_back(band * layer_ladder_band_height, (band + 1) * layer_ladder_band_height);
    return ranges;
}

LayerHeightIssue check_layer_height_limits(const LayerHeightLimits &limits, double nozzle_diameter, double process_layer_height)
{
    if (!std::isfinite(limits.min) || !std::isfinite(limits.max) || limits.min < 0.01 || limits.max < 0.01)
        return LayerHeightIssue::NotPositive;
    if (limits.max < limits.min + 0.02 - EPSILON)
        return LayerHeightIssue::Reversed;
    // Above 80 % of the nozzle a line is no longer pressed onto the layer below.
    if (limits.max > 0.8 * nozzle_diameter + EPSILON)
        return LayerHeightIssue::TooThick;
    if (process_layer_height > 0. && (process_layer_height < limits.min - EPSILON || process_layer_height > limits.max + EPSILON))
        return LayerHeightIssue::ProcessOutside;
    return LayerHeightIssue::None;
}

std::string layer_height_limits_to_string(const LayerHeightLimits &limits)
{
    return float_to_string_decimal_point(limits.min) + "," + float_to_string_decimal_point(limits.max);
}

bool parse_layer_height_limits(const std::string &text, LayerHeightLimits &limits)
{
    const size_t comma = text.find(',');
    if (comma == std::string::npos)
        return false;
    size_t            min_end = 0, max_end = 0;
    const std::string min_text = text.substr(0, comma), max_text = text.substr(comma + 1);
    const double      min = string_to_double_decimal_point(min_text, &min_end), max = string_to_double_decimal_point(max_text, &max_end);
    if (min_text.empty() || max_text.empty() || min_end != min_text.size() || max_end != max_text.size())
        return false;
    limits = {min, max};
    return true;
}

void apply_adaptive_layer_height(const DynamicPrintConfig &full_config, ModelObject &object, float quality)
{
    const SlicingParameters      params = PrintObject::slicing_parameters(full_config, object, 0.f, Vec3d::Ones());
    HeightProfileSmoothingParams smoothing;
    smoothing.keep_min = true;
    object.layer_height_profile.set(smooth_height_profile(layer_height_profile_adaptive(params, object, quality), params, smoothing));
}

} // namespace Slic3r
