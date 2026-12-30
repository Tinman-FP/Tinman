#pragma once
#include "Point.hpp"
#include <math.h>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>
#include <utility>
#include <memory>
#define calib_pressure_advance_dd

#include "GCodeWriter.hpp"
#include "PrintConfig.hpp"
#include "BoundingBox.hpp"
#include "CustomGCode.hpp"
#include "ExPolygon.hpp"

namespace Slic3r {

class GCode;
class Model;
class ModelObject;

enum class CalibMode : int {
    Calib_None = 0,
    Calib_PA_Line,
    Calib_PA_Pattern,
    Calib_PA_Tower,
    Calib_Auto_PA_Line,
    Calib_Flow_Rate,
    Calib_Temp_Tower,
    Calib_Vol_speed_Tower,
    Calib_VFA_Tower,
    Calib_Retraction_tower,
    Calib_Input_shaping_freq,
    Calib_Input_shaping_damp,
    Calib_Cornering,
    Calib_Adaptive_PA_Check // Tinman: bands of fixed and adaptive PA in turn, step mm tall (AdaptivePaTest.hpp)
};

enum class CalibState { Start = 0, Preset, Calibration, CoarseSave, FineCalibration, Save, Finish };

struct Calib_Params
{
    Calib_Params() : mode(CalibMode::Calib_None){};
    int extruder_id = 0;
    double    start = 0.0, end = 1.0, step = 0.1;
    bool      print_numbers = false;
    double freqStartX = 0.0, freqEndX = 1.0, freqStartY = 0.0, freqEndY = 1.0;
    int test_model = 0;
    std::string shaper_type;
    std::vector<double> accelerations;
    std::vector<double> speeds;
    // Resolved layer height for the VFA tower (0 = auto: nozzle_diameter / 2). Each speed block is a
    // fixed number of layers tall, so this also determines the physical block height / tower height.
    double vfa_layer_height = 0.0;
    // Scale the calibration model to the nozzle diameter and set the layer height accordingly (temp tower / VFA).
    // When false the 0.4 mm / 0.2 mm reference model is printed as-is.
    bool nozzle_based_resize = true;

    CalibMode mode;
};

// Number of printed layers per speed block in the VFA tower. The base model has 5 mm blocks designed
// for a 0.2 mm layer height (0.4 mm nozzle), i.e. 25 layers per block.
static constexpr int vfa_layers_per_block = 25;
static constexpr double vfa_base_block_height = 5.0;
static constexpr double vfa_base_nozzle_diameter = 0.4;

// A calibration's settings as saved with its plate in a project, so a reopened calibration slices
// the same: without them a reopened temperature tower printed at one temperature. Empty for Calib_None.
std::string calib_params_to_json(const Calib_Params &params);
// Reads what calib_params_to_json() wrote. Returns false, leaving params as they were, for text it
// can't read or a calibration this build doesn't know.
bool calib_params_from_json(const std::string &json, Calib_Params &params);

int calibration_step_count(double start, double end, double step);
// The value at a position (0..1) through a calibration whose layers aren't spaced by index, such as a
// belt printer's tower: the same bands as calibration_step_count(), clamped to the range.
float calibration_value_for_ratio(float start, float end, float step, float ratio);
float calibration_value_for_layer(float start, float end, float step, int layer_index, unsigned layer_count);
// The retraction length of a retraction tower layer whose top is at z: a 0.4 mm base, then 1 mm per step.
// The band comes from the middle of the layer, so a layer whose top sits on a band boundary stays in its band
// whatever rounding its print_z carries.
double retraction_tower_length(double start, double step, double z, double layer_height);
// A notch at the start of a retraction tower band, cut into the side of each pillar that faces away from the
// other: a ledge at the band's first layer, then a 45 degree ramp back out to the wall, as tall as it is deep.
struct RetractionTowerMark
{
    double z;     // above the bed
    int    band;  // its length is start + band * step
    double depth; // deeper at every fifth band, like the longer ticks of a ruler
};
// The marks of a tower of this height: one at every band start above the first, as retraction_tower_length() counts them.
std::vector<RetractionTowerMark> retraction_tower_marks(double tower_height);
// Adds the marks to a retraction tower, cut to its range, as one negative volume, and paints the seam ridge each pillar
// turns to the other as a seam enforcer. They change only the outline of the layers they cross, not the layers, their
// retraction lengths or the seam. False if the tower has no two pillars to mark.
bool add_retraction_tower_marks(ModelObject &tower);
// The brim a calibration object gets, so a calibration never narrows the brim a warping material needs.
// A print profile asking for a wider outer brim widens the calibration's own; a wider full outer brim
// (outer only, outer and inner) also replaces the calibration's ears, and a calibration's inner brim stays.
struct CalibrationBrim
{
    BrimType type;
    double   width;
};
CalibrationBrim calibration_brim(BrimType calib_type, double calib_width, const DynamicPrintConfig &print_config);
// A calibration speed for lines of mm3_per_mm, lowered to the whole mm/s that keeps them within max_volumetric_speed
// when it would exceed it. A zero max volumetric speed sets no limit, as for the slicer's own extrusions.
double cap_speed_at_max_volumetric_speed(double speed, double mm3_per_mm, double max_volumetric_speed);
// The 0-based filament slot a calibration prints with, of the slots holding slot_presets. A calibration changes the
// filament preset open for editing, edited_preset, so it prints with a slot holding that preset: editor_slot, the slot
// it was opened from (-1 if none), while that slot still holds it, else the first slot that does. None if no slot does.
std::optional<size_t> calibration_filament_slot(const std::vector<std::string> &slot_presets, const std::string &edited_preset,
                                                int editor_slot);

// Tinman: calibration labels are drawn for a 0.4 mm nozzle. From a 0.6 mm nozzle their gaps are narrower than the lines,
// which fill them in (Creality K2 Plus 0.6 reports, 2026-12-06 and -07). From this nozzle diameter the PA pattern's
// numbers and the flow-ratio coupons' labels are drawn for the nozzle; below it they stay exactly as they were.
static constexpr double calib_label_resize_nozzle_diameter = 0.6;

// The flow-ratio coupons (resources/calib/filament_flow) carry their value engraved one layer deep in the top of a tab,
// in strokes about 0.6 mm wide. This is the value a coupon named flowrate_<value> carries, written as engraved:
// "flowrate_m0.025" -> "-.025". Empty for any other name.
std::string flow_coupon_label(const std::string &object_name);
// The stroke width, in the coupon's own millimetres, of a label for nozzle_diameter on a coupon scaled by coupon_scale
// in XY: 1.5 nozzle diameters, as the engraved labels have for a 0.4 mm nozzle. 0 below calib_label_resize_nozzle_diameter.
double flow_coupon_label_stroke(double nozzle_diameter, double coupon_scale);
// text in seven-segment digits whose strokes, and the gaps between them, are stroke mm wide, centred on the origin.
// Digits, '-' and '.' only: empty for any other character.
ExPolygons segment_digits(const std::string &text, double stroke);
// Engraves the label of a flow-ratio coupon again, in segment digits with strokes stroke mm wide, where the old label
// was and as deep. A label too long for its tab gets narrower strokes, down to min_stroke. Returns the stroke used, or 0
// if the coupon stays as it was: another shape, painted, or a label that doesn't fit (logged as a warning).
double engrave_flow_coupon_label(ModelObject &coupon, double stroke, double min_stroke);

// Tests from Tinmans Tuning Guide that Calibration > Tuning Guide tests adds to a new project, in the
// guide's order. Unlike the calibrations above, they print with the profiles as they are: nothing
// changes from layer to layer, and only the settings a test needs go on its objects. Like every
// calibration object, though, they print without support.
// FullBedFirstLayer is not in the guide yet: the Snapmaker U1 chat made it to check a new bed (2026-12-01).
// CoolingTo65 is the cooling test without its 70 degree fin, for stiff filaments whose failed fin the nozzle hits.
// TopSurfaceSpeed is the guide's next step when both rows of TopSurface bead: the same rows, at two speeds.
enum class TuningGuideTest : int { Benchy, FirstLayer, FullBedFirstLayer, BondCheck, Cooling, CoolingTo65, Dimensional, Seams, TopSurface, TopSurfaceSpeed, VAL01 };

struct TuningGuidePart
{
    std::string        file;     // relative to resources_dir()
    std::string        name;     // object name
    Vec2d              center;   // where the part's centre goes, in bed coordinates (mm)
    DynamicPrintConfig settings; // object settings the test needs
    Vec3d              size{Vec3d::Zero()}; // when set, the model is resized to this (mm); the file gives only its shape
};

// What the full-bed first layer takes from the printer and the process.
struct FullBedFirstLayerSetup
{
    double                    first_layer_height{0.2}; // the slab prints as one layer
    double                    edge_clearance{1.};      // mm kept clear of each bed edge, more where a skirt goes round the slab
    std::vector<BoundingBoxf> excluded;                // the bed's excluded areas (bed_exclude_area)
};

// The parts of a test, placed on a bed whose printable area spans bed (mm). top_surface_speed is the speed (mm/s) the
// process's top surfaces print at now, which the top-surface speed test compares with half of it.
std::vector<TuningGuidePart> tuning_guide_parts(TuningGuideTest test, const BoundingBoxf &bed,
                                                const FullBedFirstLayerSetup &full_bed = {}, double top_surface_speed = 100.);
// The speed (mm/s) top surfaces print at with a process's top surface speed, for lines of mm3_per_mm: the setting, or the
// whole mm/s that keeps the lines within max_volumetric_speed where that is slower. As in the slicer, 0 asks for that limit.
double printed_top_surface_speed(double setting, double mm3_per_mm, double max_volumetric_speed);
// Resizes the object loaded from a part's file to the part's size, when it has one.
void resize_tuning_guide_part(ModelObject &object, const TuningGuidePart &part);

struct VfaCalibrationPlan {
    double layer_height;
    double end_speed;
    bool reachable;
};

VfaCalibrationPlan plan_vfa_calibration(double nozzle, double line_width, double default_height,
    double min_height, double max_height, double max_volumetric_speed,
    double start, double end, double step, const std::vector<double>& candidate_heights);

enum FlowRatioCalibrationType {
    COMPLETE_CALIBRATION = 0,
    FINE_CALIBRATION,
};

class X1CCalibInfos
{
public:
    struct X1CCalibInfo
    {
        int         extruder_id = 0;
        int         tray_id;
        int         ams_id = 0;
        int         slot_id = 0;
        int         bed_temp;
        ExtruderType        extruder_type{ExtruderType::etDirectDrive};
        NozzleVolumeType    nozzle_volume_type = NozzleVolumeType::nvtStandard;
        int         nozzle_temp;
        float       nozzle_diameter;
        std::string filament_id;
        std::string setting_id;
        float       max_volumetric_speed;
        float       flow_rate = 0.98f; // for flow ratio
    };

    std::vector<X1CCalibInfo> calib_datas;
    CalibMode                 cali_mode{ CalibMode::Calib_None };
};

class CaliPresetInfo
{
public:
    int         tray_id;
    int         extruder_id = 0;
    NozzleVolumeType nozzle_volume_type{nvtStandard};
    BedType     bed_type{btDefault};
    float       nozzle_diameter;
    int         nozzle_pos_id{-1};
    std::string nozzle_sn;
    std::string filament_id;
    std::string setting_id;
    std::string name;
};

struct PrinterCaliInfo
{
    std::string                 dev_id;
    bool                        cali_finished = true;
    float                       cache_flow_ratio;
    std::vector<CaliPresetInfo> selected_presets;
    FlowRatioCalibrationType    cache_flow_rate_calibration_type = FlowRatioCalibrationType::COMPLETE_CALIBRATION;
};

class PACalibResult
{
public:
    enum CalibResult {
        CALI_RESULT_SUCCESS = 0,
        CALI_RESULT_PROBLEM = 1,
        CALI_RESULT_FAILED  = 2,
    };
    int         extruder_id = 0;
    NozzleVolumeType nozzle_volume_type;
    int         tray_id = 0;
    int         ams_id = 0;
    int         slot_id = 0;
    int         cali_idx = -1;
    int         nozzle_pos_id = -1; //-1 means no nozzle pos
    float       nozzle_diameter;
    std::string nozzle_sn;
    std::string filament_id;
    std::string setting_id;
    std::string name;
    float       k_value    = 0.0;
    float       n_coef     = 0.0;
    int         confidence = -1; // 0: success  1: uncertain  2: failed
};

struct PACalibIndexInfo
{
    int         extruder_id = 0;
    NozzleVolumeType nozzle_volume_type;
    int         tray_id = 0;
    int         ams_id = 0;
    int         slot_id = 0;
    int         cali_idx = -1; // -1 means default
    int         nozzle_pos_id = -1; //-1 means no nozzle pos
    float       nozzle_diameter;
    std::string nozzle_sn;
    std::string filament_id;
};

struct PACalibExtruderInfo
{
    int              extruder_id = 0;
    NozzleVolumeType nozzle_volume_type;
    int              nozzle_pos_id = -1; //-1 means no nozzle pos
    float            nozzle_diameter;
    std::string      nozzle_sn;
    std::string      filament_id = "";
    bool             use_extruder_id{true};
    bool             use_nozzle_volume_type{true};
};

struct PACalibTabInfo
{
    float pa_calib_tab_nozzle_dia;
    int   extruder_id;
    NozzleVolumeType nozzle_volume_type;
};

class FlowRatioCalibResult
{
public:
    int         tray_id;
    float       nozzle_diameter;
    std::string filament_id;
    std::string setting_id;
    float       flow_ratio;
    int         confidence; // 0: success  1: uncertain  2: failed
};

struct DrawBoxOptArgs
{
    DrawBoxOptArgs(int num_perimeters, double height, double line_width, double speed)
        : num_perimeters{num_perimeters}, height{height}, line_width{line_width}, speed{speed} {};
    DrawBoxOptArgs() = default;

    bool   is_filled{false};
    int    num_perimeters;
    double height;
    double line_width;
    double speed;
    double e_per_mm{0.}; // 0: extrude with the settings of the filament drawing (m_filament_idx)
};
class CalibPressureAdvance
{
public:
    static float find_optimal_PA_speed(const DynamicPrintConfig &config, double line_width, double layer_height, int extruder_id = 0, int filament_idx = 0);

protected:
    CalibPressureAdvance()  = default;
    CalibPressureAdvance(const DynamicPrintConfig& config) : m_config(config){};
    CalibPressureAdvance(const FullPrintConfig &config) { m_config.apply(config); };
    ~CalibPressureAdvance() = default;

    enum class DrawDigitMode { Left_To_Right, Bottom_To_Top };

    void delta_scale_bed_ext(BoundingBoxf &bed_ext) const { bed_ext.scale(1.0f / 1.41421f); }

    std::string move_to(Vec2d pt, GCodeWriter &writer, std::string comment = std::string(), double z = 0, double layer_height = -1);
    double e_per_mm(double line_width, double layer_height, float nozzle_diameter, float filament_diameter, float print_flow_ratio) const;
    double speed_adjust(int speed) const { return speed * 60; };

    std::string convert_number_to_string(double num, unsigned precision = 0) const;
    double      digit_segment_len() const { return m_digit_segment_len * m_glyph_scale; }
    double      digit_gap_len() const { return m_digit_gap_len * m_glyph_scale; }
    double      number_spacing() const { return digit_segment_len() + digit_gap_len(); };
    std::string draw_digit(double                              startx,
                           double                              starty,
                           char                                c,
                           CalibPressureAdvance::DrawDigitMode mode,
                           double                              line_width,
                           double                              e_per_mm,
                           double                              speed,
                           GCodeWriter                        &writer);
    std::string draw_number(double                              startx,
                            double                              starty,
                            double                              value,
                            CalibPressureAdvance::DrawDigitMode mode,
                            double                              line_width,
                            double                              e_per_mm,
                            double                              speed,
                            GCodeWriter                        &writer);

    std::string draw_line(GCodeWriter       &writer,
                          Vec2d              to_pt,
                          double             line_width,
                          double             layer_height,
                          double             speed,
                          const std::string &comment  = std::string(),
                          double             e_per_mm = 0.);
    std::string draw_box(GCodeWriter &writer, double min_x, double min_y, double size_x, double size_y, DrawBoxOptArgs opt_args);

    double to_radians(double degrees) const { return degrees * M_PI / 180; };
    double get_distance(Vec2d from, Vec2d to) const;

    Vec3d m_last_pos;
    DynamicPrintConfig m_config;
    int                m_filament_idx{0}; // the 0-based filament that draws; the pattern's is its object's, last set up

    const double m_encroachment{1. / 3.};
    DrawDigitMode                m_draw_digit_mode{DrawDigitMode::Left_To_Right};
    const double                 m_digit_segment_len{2};
    const double                 m_digit_gap_len{1};
    double                       m_glyph_scale{1.}; // Tinman: CalibPressureAdvancePattern draws larger digits for wide lines
    const std::string::size_type m_max_number_len{5};
    std::string::size_type       m_number_len{m_max_number_len}; /* Current length of number labels */
};

class CalibPressureAdvanceLine : public CalibPressureAdvance
{
public:
    CalibPressureAdvanceLine(GCode* gcodegen);
    ~CalibPressureAdvanceLine(){};
    // Return the X‑bounds of the pattern on the given bed.
    BoundingBoxf print_extents(const BoundingBoxf &bed_ext) const;

    std::string generate_test(double start_pa = 0, double step_pa = 0.002, int count = 50);

    void set_speed(double fast = 100.0, double slow = 20.0)
    {
        m_slow_speed = slow;
        m_fast_speed = fast;
    }

    const double &line_width() { return m_line_width; };
    const double &height_layer() { return m_height_layer; };
    bool          is_delta() const;
    bool         &draw_numbers() { return m_draw_numbers; }

private:
    std::string print_pa_lines(double start_x, double start_y, double start_pa, double step_pa, int num);

    void delta_modify_start(double &startx, double &starty, int count);

    GCode *mp_gcodegen;

    double m_nozzle_diameter;
    double m_slow_speed, m_fast_speed;

    double m_height_layer{0.2};
    double m_line_width{0.6};
    double m_thin_line_width{0.44};
    double m_number_line_width{0.48};
    const double m_space_y{3.5};

    double m_length_short{20.0}, m_length_long{40.0};
    bool   m_draw_numbers{true};
};

struct SuggestedConfigCalibPAPattern
{
    const std::vector<std::pair<std::string, std::vector<double>>> floats_pairs{{"initial_layer_speed", {30}}};

    const std::vector<std::pair<std::string, double>> nozzle_ratio_pairs{{"line_width", 112.5}, {"initial_layer_line_width", 140}};

    const std::vector<std::pair<std::string, int>> int_pairs{{"skirt_loops", 0}, {"wall_loops", 3}};

    const std::pair<std::string, BrimType> brim_pair{"brim_type", BrimType::btNoBrim};
};

class CalibPressureAdvancePattern : public CalibPressureAdvance
{
    friend struct DrawBoxOptArgs;

public:
    CalibPressureAdvancePattern(
        const Calib_Params &params, const DynamicPrintConfig &config, bool is_bbl_machine, const ModelObject &object, const Vec3d &origin);

    double handle_xy_size() const { return m_handle_xy_size; };
    double handle_spacing() const { return m_handle_spacing; };
    Vec3d handle_pos_offset() const;
    double print_size_x() const { return object_size_x() + pattern_shift(); };
    double print_size_y() const { return object_size_y(); };
    double max_layer_z() const { return height_first_layer() + ((m_num_layers - 1) * height_layer()); };
    double flow_val() const;
    // Tinman: how much larger than drawn for a 0.4 mm nozzle the numbers are: 1 below a 0.6 mm nozzle; from there,
    // with the line width, as far as the gap between neighbouring numbers allows.
    double glyph_scale() const;

    CustomGCode::Info generate_custom_gcodes(const DynamicPrintConfig &config, bool is_bbl_machine, const ModelObject &object, const Vec3d &origin);

    // The outer wall speed set for the object last set up, and the speed its pattern prints at: the pattern writes its
    // own G-code, so it caps that speed at the max volumetric speed of the object's filament itself.
    double requested_speed_perimeter() const { return m_config.get_abs_value_at("outer_wall_speed", m_params.extruder_id); }
    double speed_perimeter() const;

    void set_start_offset(const Vec3d &offset);
    Vec3d get_start_offset();

    // Tinman: the XY area the pattern drawn for the handle in handle_box covers: its frame, its number tab and the
    // handle, with a first-layer line width around them, in the handle box's coordinates. The pattern is custom
    // G-code, so a printer that meshes only where the objects are needs this area.
    BoundingBoxf footprint(const BoundingBoxf &handle_box) const;

protected:
    // todo multi_extruders:
    double speed_first_layer() const { return m_config.get_abs_value_at("initial_layer_speed", m_params.extruder_id); };
    double accel_perimeter() const { return m_config.get_abs_value_at("outer_wall_acceleration", m_params.extruder_id); }
    double line_width_first_layer() const;
    double line_width() const;
    int    wall_count() const { return m_config.option<ConfigOptionInt>("wall_loops")->value; };

private:
    void refresh_setup(const DynamicPrintConfig &config, bool is_bbl_machine, const ModelObject &object, const Vec3d &origin);
    void _refresh_starting_point(const ModelObject &object);
    // Where the pattern for the handle in handle_box starts: the frame's lower left corner.
    Vec2d starting_point(const BoundingBoxf &handle_box) const;
    void _refresh_writer(bool is_bbl_machine, const Vec3d &origin);

    double    height_first_layer() const { return m_config.option<ConfigOptionFloat>("initial_layer_print_height")->value; };
    double    height_z_offset() const { return m_config.option<ConfigOptionFloat>("z_offset")->value; };
    double    height_layer() const { return m_config.option<ConfigOptionFloat>("layer_height")->value; };
    const int get_num_patterns() const { return std::ceil((m_params.end - m_params.start) / m_params.step + 1); }

    /*
    from slic3r documentation: spacing = extrusion_width - layer_height * (1 - PI/4)
    "spacing" = center-to-center distance of adjacent extrusions, which partially overlap
        https://manual.slic3r.org/advanced/flow-math
        https://ellis3dp.com/Print-Tuning-Guide/articles/misconceptions.html#two-04mm-perimeters--08mm
    */
    double line_spacing() const { return line_width() - height_layer() * (1 - M_PI / 4); };
    double line_spacing_first_layer() const { return line_width_first_layer() - height_first_layer() * (1 - M_PI / 4); };
    double line_spacing_angle() const { return line_spacing() / std::sin(to_radians(m_corner_angle) / 2); };

    double object_size_x() const;
    double object_size_y() const;
    double frame_size_y() const { return std::sin(to_radians(double(m_corner_angle) / 2)) * m_wall_side_length * 2; };

    double glyph_start_x(int pattern_i = 0) const;
    double glyph_length_x() const;
    double glyph_tab_max_x() const;
    double max_numbering_height() const;
    size_t max_numbering_length() const;

    double pattern_shift() const;

    // Tinman: a copy. The pattern stays in the model after the dialog that made it changed its values or closed.
    const Calib_Params m_params;

    // Belt printers get belt kinematics installed on it (_refresh_writer);
    // shared_ptr keeps the class copyable — the writer is rebuilt by
    // refresh_setup() before every use anyway.
    std::shared_ptr<GCodeWriter> m_writer{std::make_shared<GCodeWriter>()};
    Vec3d              m_starting_point;
    bool               m_is_start_point_fixed = false;

    const double m_handle_xy_size{5};
    const double m_handle_spacing{1.2};
    const int    m_num_layers{4};

    const double m_wall_side_length{30.0};
    const int    m_corner_angle{90};
    const int    m_pattern_spacing{2};

    const double m_glyph_padding_horizontal{1};
    const double m_glyph_padding_vertical{1};
    const double m_glyph_line_width{0.45}; // the digits' segments and gaps suit lines this wide: 112.5 % of a 0.4 mm nozzle
};

} // namespace Slic3r
