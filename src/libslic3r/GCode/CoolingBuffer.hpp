#ifndef slic3r_CoolingBuffer_hpp_
#define slic3r_CoolingBuffer_hpp_

#include "../Point.hpp"
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <cfloat>
#include <vector>

namespace Slic3r {

class GCode;
class Layer;
class PrintConfig;
struct PerExtruderAdjustments;

// A standalone G-code filter, to control cooling of the print.
// The G-code is processed per layer. Once a layer is collected, fan start / stop commands are edited
// and the print is modified to stretch over a minimum layer time.
//
// The simple it sounds, the actual implementation is significantly more complex.
// Namely, for a multi-extruder print, each material may require a different cooling logic.
// For example, some materials may not like to print too slowly, while with some materials
// we may slow down significantly.
//
class CoolingBuffer {
public:
    // Tinman: one layer's estimated time, kept for the G-code export's warning about layers that take far
    // longer than the layers around them. Only measured: the G-code does not change.
    struct LayerTime
    {
        // Among all layers of the G-code, those that print only supports included, as the preview counts them.
        size_t layer_index;
        double print_z;
        // The layer's moves at length / feedrate, after the slowdown for layer cooling: the time that sets the fan.
        float  seconds;
        // The part of it in which an overhang/bridge fan request runs the fan above the layer's own speed and at
        // boosted_fan_min_percent or more, and the lowest and highest such speed, in percent.
        float  boosted_fan_seconds;
        int    min_boosted_fan_percent;
        int    max_boosted_fan_percent;
        // The part of seconds that cooling_layer_time_step added.
        float  stepped_seconds = 0.f;
    };
    static constexpr int boosted_fan_min_percent = 50;

    // A layer that takes long_layer_min_seconds or more, and long_layer_min_ratio times or more the median time of
    // the layers around it: up to long_layer_window layers below it and as many above. The time that
    // cooling_layer_time_step added does not count towards long_layer_min_seconds.
    struct LongLayer
    {
        // Into the LayerTime list.
        size_t index;
        float  neighbours_median_seconds;
        size_t neighbours;
    };
    static constexpr size_t long_layer_window      = 5;
    static constexpr float  long_layer_min_ratio   = 3.f;
    static constexpr float  long_layer_min_seconds = 120.f;
    // Each run of rising Z (a print by object starts over with each object) is compared on its own, and its first
    // layer, slow on purpose, is not reported.
    static std::vector<LongLayer> find_long_layers(const std::vector<LayerTime> &layers);

    // Tinman: cooling_layer_time_step. How many layers on each side of a layer can make it slow down, at that ratio
    // (0 if off): far enough for a layer 32 times as long as the others, at most layer_time_step_max_window.
    static constexpr size_t layer_time_step_max_window = 20;
    static constexpr float  layer_time_step_min_ratio  = 1.1f;
    static size_t layer_time_step_window(float ratio);
    // The time layer `index` must take so that it takes at least 1/ratio^d of each layer d layers away in the window.
    // Only layers marked in `sources` count.
    static float  layer_time_step_target(const std::vector<float> &seconds, const std::vector<bool> &sources, size_t index, float ratio);

    CoolingBuffer(GCode &gcodegen);
    ~CoolingBuffer();
    void        reset(const Vec3d &position);
    void        set_current_extruder(unsigned int extruder_id, unsigned int nozzle_id) { m_current_extruder = m_parse_extruder = extruder_id; m_current_nozzle = nozzle_id; }
    // With cooling_layer_time_step on, a layer comes back only once the layers after it within the window have been
    // processed, and the last layer of a run (last_layer) brings back every layer still held. layer_id sets the fan,
    // layer_index is only kept in layer_times().
    std::string process_layer(std::string &&gcode, size_t layer_id, bool flush, double print_z, bool last_layer = false, size_t layer_index = 0);
    // Every layer processed so far, in print order.
    const std::vector<LayerTime>& layer_times() const { return m_layer_times; }

private:
	CoolingBuffer& operator=(const CoolingBuffer&) = delete;
    // current_pos and current_extruder are where the layer starts, and become where it ends.
    std::vector<PerExtruderAdjustments> parse_layer_gcode(const std::string &gcode, std::vector<float> &current_pos, unsigned int &current_extruder) const;
    // Tinman: cooling_layer_time_step.
    std::string process_layer_with_time_step(size_t layer_id, bool flush, double print_z, bool last_layer, size_t layer_index);
    std::string write_held_layer();
    float       calculate_layer_slowdown(std::vector<PerExtruderAdjustments> &per_extruder_adjustments);
    // Apply slow down over G-code lines stored in per_extruder_adjustments, enable fan if needed.
    // Returns the adjusted G-code.
    std::string apply_layer_cooldown(const std::string &gcode, size_t layer_id, size_t layer_index, double print_z, float layer_time, std::vector<PerExtruderAdjustments> &per_extruder_adjustments);

    // G-code snippet cached for the support layers preceding an object layer.
    std::string                 m_gcode;
    // Internal data.
    // BBS: X,Y,Z,E,F,I,J
    std::vector<char>           m_axis;
    std::vector<float>          m_current_pos;
    // Current known fan speed or -1 if not known yet.
    int                         m_fan_speed;
    int                         m_additional_fan_speed;
    // Cached from GCodeWriter.
    // Printing extruder IDs, zero based.
    std::vector<unsigned int>   m_extruder_ids;
    // Highest of m_extruder_ids plus 1.
    unsigned int                m_num_extruders { 0 };
    const std::string           m_toolchange_prefix;
    // Referencs GCode::m_config, which is FullPrintConfig. While the PrintObjectConfig slice of FullPrintConfig is being modified,
    // the PrintConfig slice of FullPrintConfig is constant, thus no thread synchronization is required.
    const PrintConfig          &m_config;
    // Resolves the filament config index of the per-variant options.
    const GCode                &m_gcodegen;
    unsigned int                m_current_extruder;
    unsigned int                m_current_nozzle;
    // The extruder at the end of the last layer parsed. Ahead of m_current_extruder while layers are held.
    unsigned int                m_parse_extruder;
    //BBS: current fan speed
    int                         m_current_fan_speed;
    // Belt printers: the extrusion being processed lies in the first-layer band above the
    // belt (between a ";_BELT_BAND_START" and a ";_BELT_BAND_END"). Kept across layers.
    bool                        m_belt_band_active = false;
    // Kept for the whole export; reset() leaves it alone.
    std::vector<LayerTime>      m_layer_times;
    // Tinman: cooling_layer_time_step, null when off.
    struct LayerTimeStep;
    std::unique_ptr<LayerTimeStep> m_layer_time_step;
};

}

#endif
