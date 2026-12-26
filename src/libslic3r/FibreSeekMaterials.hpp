#ifndef slic3r_FibreSeekMaterials_hpp_
#define slic3r_FibreSeekMaterials_hpp_

#include "Config.hpp"
#include "PrintConfig.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class Preset;
class PresetBundle;

// Continuous-fiber printers print material 1 as the polymer and material 2 as the
// polymer + fiber composite (filament_type "CFC"). These helpers keep that contract
// in one place for the sidebar, the filament combos and the preset bundle.

// True when the edited printer preset is a FibreSeek Seeker 3: the continuous-fiber
// panel, lanes and role map apply to it only.
bool selected_printer_supports_continuous_fiber(const PresetBundle &bundle);
// The material's filament_type decides its role; the legacy "CFC " name prefix
// counts only for profiles without a type.
bool filament_is_cfc_slot_profile(const Preset &filament);
// On a continuous-fiber printer material 1 must be a polymer and material 2 a CFC.
// Other slots and other printers are unrestricted.
bool filament_fits_continuous_fiber_lane(const PresetBundle &bundle, size_t slot, const Preset &filament);

// The FibreSeek Seeker 3, recognized by printer_model only.
bool selected_printer_is_fibreseek_seeker3(const PresetBundle &bundle);
// The Seeker 3's fixed material-to-nozzle map (1-based nozzle_diameter indexes, as in
// filament_map): material 2 and any other CFC print on the composite nozzle, the rest
// on the plastic nozzle. Each nozzle is found by its diameter. Nothing for another
// printer, when a nozzle can't be told apart, or when a material is missing.
// selections defaults to the bundle's filament_presets.
std::optional<std::vector<int>> fibreseek_material_tool_map(const PresetBundle &bundle,
                                                            const std::vector<std::string> *selections = nullptr);
// Writes that map with Manual mode into config, so automatic mapping can never put a
// polymer on the composite nozzle or the composite on the plastic one.
bool apply_fibreseek_material_tool_map(const PresetBundle &bundle, DynamicPrintConfig &config,
                                       const std::vector<std::string> *selections = nullptr);

// The project's own map and mode while the Seeker 3 role map replaces them. Kept in
// memory by the bundle so they come back when another printer is selected; never saved.
struct FibreSeekMappingMemory
{
    std::optional<DynamicPrintConfig> ordinary; // filament_map and filament_map_mode
    std::vector<int>                  role_map; // the map that replaced them
};

// Puts project (default: the bundle's project_config) on the role map while the
// Seeker 3 is selected. Once another printer is selected, restores the saved map
// unless the map changed in the meantime (a loaded project, a user edit).
// Returns true when the role map is applied.
bool normalize_fibreseek_material_mapping(PresetBundle &bundle, DynamicPrintConfig *project = nullptr,
                                          const std::vector<std::string> *selections = nullptr);

// What the continuous-fiber choice asks for in material 2.
struct ContinuousFiberFilamentIdentity
{
    std::string matrix_type;        // filament_type of the polymer in material 1
    std::string source_material_id; // catalog ID of the fiber strand
    std::string fiber_name;
    std::string fiber_type;
};

// Finds the saved composite profile for material 2 by its material data, never by
// its name: filament_type CFC plus matching fiber_plastic_type, fiber_name,
// fiber_type and, for strand profiles, fiber_source_material_id. The profile must be
// compatible with the selected printer and process, and on the Seeker 3 with its
// composite nozzle. Keeps the current material 2 when it matches. Changes nothing;
// when no profile or several match, returns nothing and says why in reason.
std::optional<std::string> resolve_continuous_fiber_filament(const PresetBundle &bundle,
                                                             const ContinuousFiberFilamentIdentity &identity,
                                                             std::string &reason);

// Linear density in g/km, the unit used throughout. Values below 1 are read as
// g/m, the filament setting's earlier label; 0 means not set.
double fiber_linear_density_g_per_km(double value);

// Copies the composite's fibre identity into the project's continuous_fiber_*
// options, and its strand data (fiber_diameter, fiber_linear_density) only when
// the profile sets it, so an explicit project value is never replaced by an unset
// one. Tinman ships no fibre material data of its own.
void copy_continuous_fiber_metadata(const Preset &composite, DynamicPrintConfig &project);
// The project options copy_continuous_fiber_metadata() writes. They describe the Seeker 3's
// fibre choice, so another printer's print configuration keeps its own values for them.
const std::vector<std::string> &continuous_fiber_metadata_keys();

// In an assembled print configuration (PresetBundle::full_fff_config): the CFC
// material's slot, a positive per-filament value at that slot (0 when unset), and
// the strand data copied into continuous_fiber_* when that profile sets it.
std::optional<size_t> continuous_fiber_composite_slot(const ConfigBase &config);
double continuous_fiber_composite_value(const DynamicConfig &config, const char *key);
void apply_continuous_fiber_strand_data(DynamicPrintConfig &config);

// True when a process's Fiber advanced layup payload (fiber_reinforcement_payload) gives
// the fibre planner something to read. Empty text, null, {} and [] give it nothing,
// however they are spaced; text that is not JSON counts, so the planner reports it.
bool fiber_reinforcement_payload_is_set(const std::string &payload);
// True when the process asks for continuous fibre: fibre perimeters, fibre infill or a
// layup payload. Fiber enabled is not a request: it says the printer has fibre hardware,
// so on a fibre printer a process with all three off prints plastic only.
bool continuous_fiber_requested(const ConfigBase &config);

// The FibreSeek firmware names its tools by role, whatever the filament ids: T0 is the fibre
// tool on the composite nozzle and T1 the plastic tool. On a FibreSeek two-tool printer, whose
// nozzle_diameter has both its plastic and its composite nozzle diameter (only FibreSeek profiles
// set the two apart), the plastic nozzle's 0-based extruder; nothing for another printer. Fiber
// enabled doesn't matter: it turns fibre planning on, and the firmware's tools stay the same.
std::optional<size_t> fibreseek_plastic_extruder(const ConfigBase &config);
// True for a printer with the FibreSeek firmware: the Seeker 3 by its printer_model, or any two-tool printer
// as above. It is Klipper, although the shipped profiles have Marlin's G-code flavor.
bool is_fibreseek_printer(const ConfigBase &config);
// The name of a filament's material for the printer, which refuses a job whose names aren't those of its
// loaded materials: the filament's "Name on printer", or its Type as FibreSeek spells it. A composite adds
// its plastic ("CFC PETG"), and carbon or glass filling follows a space ("PET CF", not "PET-CF").
std::string fibreseek_material_name(const PrintConfig &config, size_t filament);
// Likewise for the strand: the shipped profiles' "X-CCF Carbon fiber 0.25 mm" is the printer's "X-CCF". Any
// other name stays as it is.
std::string fibreseek_fiber_name(const std::string &name);
// For the G-code processor, the filaments that such a printer's tools print; -1 for a tool whose number is
// read as a filament's, as on any other printer. T1 prints the only plastic that filament_map puts on the
// plastic nozzle. T0 prints the composite, and only in a job that asks for fibre. Both are -1 when none or
// several plastics are on that nozzle, or when a fibre job has no composite.
struct FibreseekToolFilaments
{
    int fiber {-1};   // T0
    int plastic {-1}; // T1
};
FibreseekToolFilaments fibreseek_tool_filaments(const ConfigBase &config);

// The firmware fan that cools a filament's nozzle with fibre on: the composite
// extruder's fan for the CFC slot, the plastic extruder's for any other. -1 when
// fibre is off or the printer profile records no fan for that nozzle. The Seeker 3's
// M106 without P runs both nozzles' fans, so its part cooling must name one.
int continuous_fiber_part_cooling_fan_index(const PrintConfig &config, size_t filament_id);

// The composite settings a fibre slice needs that this profile leaves unset, by
// their labels: Fiber diameter, Fiber linear density, Composite plastic multiplier.
std::vector<std::string> missing_continuous_fiber_settings(const Preset &composite);

// The bundle fields a fibre choice can change (slots, project, palette, role-map
// memory), for an all-or-nothing commit.
struct ContinuousFiberSelectionSnapshot
{
    explicit ContinuousFiberSelectionSnapshot(const PresetBundle &bundle);
    void restore(PresetBundle &bundle) const;

    std::vector<std::string>              filament_presets;
    DynamicPrintConfig                    project_config;
    std::vector<std::vector<std::string>> ams_multi_color_filment;
    FibreSeekMappingMemory                fibreseek_mapping;
};

// Resolves the composite for material 2 and, only when that succeeds, puts it on
// material 2 and copies its fibre data into the project, together. On failure
// nothing changes and reason says why.
bool commit_continuous_fiber_choice(PresetBundle &bundle, const ContinuousFiberFilamentIdentity &identity, std::string &reason);

} // namespace Slic3r

#endif
