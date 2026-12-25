#ifndef __QIDI_PRINTER_AGENT_HPP__
#define __QIDI_PRINTER_AGENT_HPP__

#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "QidiBox.hpp"
#include "bambu_networking.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r {

class PresetCollection;

class QidiPrinterAgent final : public MoonrakerPrinterAgent
{
public:
    explicit QidiPrinterAgent(std::string log_dir);
    ~QidiPrinterAgent() override = default;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    // Override filament sync (Qidi-specific implementation)
    bool fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;

    // Builds the SAVE_VARIABLE lines that turn the printer's Use QIDI Box on or off for the print dialog's mapping
    // and make each T<n> macro load the Box slot picked for filament n.
    // ams_mapping holds each filament's Box slot, ams_mapping2 the ams_id and slot_id that mark the external spool
    static std::string build_tool_slot_script(const std::string& ams_mapping, const std::string& ams_mapping2);
    // Builds the body of Moonraker's print start for an uploaded file, naming the plate to print when it is a 3MF
    static nlohmann::json print_start_request(const PrintParams& params, const std::string& filename);
    // True when a preset name without its "@<printer>" suffix is the filament name a Box slot reports (e.g. "QIDI PETG Tough")
    // and the preset's filament_type is the slot's raw type (e.g. "PETG-CF")
    static bool preset_matches_slot(const std::string& preset_name,
                                    const std::string& preset_type,
                                    const std::string& slot_name,
                                    const std::string& slot_type);
    // The filament_id for a spool of the reported type (e.g. "PETG-CF"): the preset named after its filament, then the Qidi
    // setting id if it names a preset of that material, then the best preset of that material (resolve_filament_id_for_tray)
    static std::string find_filament_id(const PresetCollection& filaments,
                                        const std::string&      filament_name,
                                        const std::string&      type,
                                        const std::string&      setting_id,
                                        const std::string&      vendor = "");

    // The filament newer firmware reports for the external spool
    struct ExternalSpool
    {
        std::string              name;   // Vendor and product, e.g. "QIDI ABS Rapido"; empty when either is missing
        std::string              type;   // Raw type, e.g. "ABS" or "PETG-CF"
        std::vector<std::string> colors; // "#RRGGBB" values, in order
    };
    // Reads the external spool from a printer objects query that includes multi_color_controller's "extra" object.
    // Returns false when the firmware reports no external spool or no material for it.
    static bool parse_external_spool(const nlohmann::json& status, ExternalSpool& spool);

protected:
    // Saves the Box slot picked for each filament in the print dialog, then starts the print through Moonraker
    bool print_uploaded_file(const PrintParams& params, const std::string& filename) override;
    std::string ams_unit_name(int ams_id) const override { return "Qidi Box " + std::to_string(ams_id + 1); }

private:
    // Qidi-specific methods
    bool fetch_slot_info(const std::string&          base_url,
                         const std::string&          api_key,
                         const QidiFilamentList&     list,
                         const std::string&          series_id,
                         std::vector<AmsTrayData>&   trays,
                         std::optional<AmsTrayData>& external_spool,
                         int&                        box_count,
                         std::string&                error);
    bool fetch_filament_list(const std::string& base_url, const std::string& api_key, QidiFilamentList& list, std::string& error) const;
    std::string infer_series_id(const std::string& model_id, const std::string& dev_name);
    std::string normalize_model_key(std::string value);

    static std::string map_filament_type_to_setting_id(const std::string& filament_type);
};

} // namespace Slic3r

#endif
