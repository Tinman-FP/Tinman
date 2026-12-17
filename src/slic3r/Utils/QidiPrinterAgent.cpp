#include "QidiPrinterAgent.hpp"
#include "Http.hpp"
#include "QidiBox.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI_App.hpp"

#include "nlohmann/json.hpp"
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/log/trivial.hpp>
#include <algorithm>
#include <cctype>
#include "libslic3r/Preset.hpp"
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

std::string canonical_material_key(std::string value)
{
    boost::trim(value);
    boost::algorithm::to_upper(value);
    for (char& c : value) {
        if (c == '_' || c == '/' || std::isspace(static_cast<unsigned char>(c)))
            c = '-';
    }
    while (value.find("--") != std::string::npos)
        boost::replace_all(value, "--", "-");
    boost::trim_if(value, boost::is_any_of("-"));
    return value;
}

// Qidi's firmware reports stable-looking per-series filament IDs such as
// QD_0_1_37, but those raw numeric IDs may collide with preset-library IDs for
// a different material. Trust the raw ID only when the preset material matches
// the printer-reported slot material, then fall back to type/color matching.
bool has_usable_preset_id_for_type(const PresetCollection& filaments,
                                   const std::string& filament_id,
                                   const std::string& tray_type)
{
    if (filament_id.empty())
        return false;

    const std::string expected_type = canonical_material_key(tray_type);
    for (const auto& p : filaments.get_presets()) {
        if (p.is_default || p.is_external || p.filament_id != filament_id)
            continue;

        const std::string preset_type = p.config.opt_string("filament_type", 0u);
        if (expected_type.empty() || canonical_material_key(preset_type) == expected_type)
            return true;

        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_slot_info: ignoring raw filament id "
                                   << filament_id
                                   << " because printer reports type " << tray_type
                                   << " but preset " << p.name << " is " << preset_type;
        return false;
    }
    return false;
}

// Whether a filament preset for the selected printer has this material type.
bool has_compatible_preset_of_type(const PresetCollection& filaments, const std::string& type)
{
    const std::string key = canonical_material_key(type);
    return !key.empty() && std::any_of(filaments.begin(), filaments.end(), [&key](const Preset& p) {
        return !p.is_default && !p.is_external && p.is_compatible && canonical_material_key(p.config.opt_string("filament_type", 0u)) == key;
    });
}

} // anonymous namespace

const std::string QidiPrinterAgent_VERSION = "0.0.1";

QidiPrinterAgent::QidiPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir))
{
}

AgentInfo QidiPrinterAgent::get_agent_info_static()
{
    return AgentInfo{QIDI_PRINTER_AGENT_ID, "Qidi", QidiPrinterAgent_VERSION, "Qidi printer agent"};
}

bool QidiPrinterAgent::fetch_filament_info(std::string dev_id, FilamentSyncMode /*sync_mode*/)
{
    std::string error;

    // 1. Fetch device info and infer series_id
    std::string series_id;
    {
        MoonrakerDeviceInfo info;
        if (fetch_device_info(device_info.base_url, device_info.api_key, info, error, {})) {
            series_id = infer_series_id(info.model_id, info.dev_name);
        }
    }
    if (series_id.empty()) {
        // Fall back to the configured Orca model if Moonraker doesn't expose a usable identifier.
        series_id = infer_series_id(device_info.model_id, device_info.model_name);
    }

    // 2. Fetch the printer's filament list
    QidiFilamentList list;
    if (!fetch_filament_list(device_info.base_url, device_info.api_key, list, error)) {
        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch filament list: " << error;
    }

    // 3. Fetch slot info and build AmsTrayData directly
    std::vector<AmsTrayData> trays;
    int                      box_count = 0;
    bool                     slots_ok  = false;
    try {
        slots_ok = fetch_slot_info(device_info.base_url, device_info.api_key, list, series_id, trays, box_count, error);
    } catch (const nlohmann::json::exception& e) {
        // A slot value of an unexpected type fails the sync instead of escaping to the UI
        error = e.what();
    }
    if (!slots_ok) {
        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch slot info: " << error;
        return false;
    }

    // 4. Build the AMS payload
    build_ams_payload(box_count, box_count * 4 - 1, trays);
    return true;
}

std::string QidiPrinterAgent::build_tool_slot_script(const std::string& ams_mapping)
{
    // The firmware has value_t0 to value_t15 and slots 0 to 15
    constexpr int slot_count = 16;

    // One entry per filament: its Box slot index, negative when no slot was chosen
    const auto  mapping = nlohmann::json::parse(ams_mapping, nullptr, false);
    std::string script;
    if (!mapping.is_array()) {
        return script;
    }
    for (int filament = 0; filament < int(mapping.size()) && filament < slot_count; ++filament) {
        if (!mapping[filament].is_number_integer()) {
            continue;
        }
        const int slot = mapping[filament].get<int>();
        if (slot < 0 || slot >= slot_count) {
            continue;
        }
        if (!script.empty()) {
            script += '\n';
        }
        script += qidi_tool_slot_command(filament, slot);
    }
    return script;
}

bool QidiPrinterAgent::print_uploaded_file(const PrintParams& params, const std::string& filename)
{
    const std::string script = build_tool_slot_script(params.ams_mapping);
    if (!script.empty() && !send_gcode_sync(device_info.dev_id, script)) {
        return false;
    }

    // On the X-Max 4 and Q2, Klipper only opens the copy Moonraker's print start makes, so SDCARD_PRINT_FILE can't find the upload
    std::string response;
    return send_jsonrpc_command(device_info.base_url, device_info.api_key, print_start_request(params, filename), response);
}

nlohmann::json QidiPrinterAgent::print_start_request(const PrintParams& params, const std::string& filename)
{
    nlohmann::json request{{"filename", filename}};
    // Qidi's Moonraker prints Metadata/plate_<plateindex>.gcode from a 3MF, defaulting to plate 1
    if (boost::iends_with(filename, ".3mf"))
        request["plateindex"] = std::to_string(params.plate_index);
    return request;
}

bool QidiPrinterAgent::fetch_slot_info(const std::string&        base_url,
                                       const std::string&        api_key,
                                       const QidiFilamentList&   list,
                                       const std::string&        series_id,
                                       std::vector<AmsTrayData>& trays,
                                       int&                      box_count,
                                       std::string&              error)
{
    const std::string url = join_url(base_url, "/" + qidi_box_query_path());

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        error = http_error.empty() ? "Connection failed" : http_error;
        return false;
    }

    QidiBoxState box;
    if (!parse_qidi_box_status(response_body, list, box, error)) {
        return false;
    }
    box_count = box.box_count;
    if (box_count == 0 || !box.enable_box) {
        error = "Qidi box/MMU is disabled or not present";
        return false;
    }

    trays.clear();
    trays.reserve(box.slots.size());

    // Lambda to build setting_id from slot data
    auto build_setting_id = [&](int filament_type_idx, int vendor_type, const std::string& tray_type) {
        const int vendor = (vendor_type == 1) ? 1 : 0;
        if (is_numeric(series_id) && filament_type_idx > 0) {
            return "QD_" + series_id + "_" + std::to_string(vendor) + "_" + std::to_string(filament_type_idx);
        }
        return map_filament_type_to_setting_id(tray_type);
    };

    for (const QidiBoxSlot& slot : box.slots) {
        AmsTrayData tray;
        tray.slot_index   = slot.index;
        tray.tray_color   = slot.color;
        tray.has_filament = slot.has_filament;

        if (tray.has_filament) {
            // The type set on the printer's screen, as QIDI's filament list gives it ("PAKV" for a Nylon Kevlar the owner
            // added), so the slot syncs to a preset of that type; its family only when the printer has none.
            auto* bundle   = GUI::wxGetApp().preset_bundle;
            tray.tray_type = qidi_canonical_type(slot.type);
            if (bundle == nullptr || !has_compatible_preset_of_type(bundle->filaments, tray.tray_type))
                tray.tray_type = qidi_material_family(slot.type);

            // Try Qidi-specific setting ID first; fall back to visible preset by type
            std::string setting_id = build_setting_id(slot.filament_number, slot.vendor, tray.tray_type);
            if (!bundle) {
                tray.tray_info_idx = setting_id;
            } else if (!setting_id.empty() && has_usable_preset_id_for_type(bundle->filaments, setting_id, tray.tray_type)) {
                tray.tray_info_idx = setting_id;
            } else {
                tray.tray_info_idx = resolve_filament_id_for_tray(bundle->filaments,
                                                                  tray.tray_type,
                                                                  slot.vendor == 1 ? "QIDI" : "",
                                                                  tray.tray_color);
            }

            BOOST_LOG_TRIVIAL(info) << "QidiPrinterAgent::fetch_slot_info: slot " << slot.index
                                    << " raw_filament " << slot.filament_number
                                    << " raw_vendor " << slot.vendor
                                    << " filament_name '" << slot.name << "'"
                                    << " resolved_type " << tray.tray_type
                                    << " color " << tray.tray_color
                                    << " setting_id " << setting_id
                                    << " tray_info_idx " << tray.tray_info_idx;
        }

        trays.push_back(tray);
    }

    return true;
}

bool QidiPrinterAgent::fetch_filament_list(const std::string& base_url,
                                           const std::string& api_key,
                                           QidiFilamentList&  list,
                                           std::string&       error) const
{
    std::string url = join_url(base_url, "/server/files/config/officiall_filas_list.cfg");

    std::string response_body;
    bool        success = false;
    std::string http_error;

    auto http = Http::get(url);
    if (!api_key.empty()) {
        http.header("X-Api-Key", api_key);
    }
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = body;
                success       = true;
            } else {
                http_error = "HTTP error: " + std::to_string(status);
            }
        })
        .on_error([&](std::string body, std::string err, unsigned status) {
            http_error = err;
            if (status > 0) {
                http_error += " (HTTP " + std::to_string(status) + ")";
            }
        })
        .perform_sync();

    if (!success) {
        error = http_error.empty() ? "Connection failed" : http_error;
        return false;
    }

    list = parse_qidi_filament_list(response_body);
    return !list.colors.empty();
}

std::string QidiPrinterAgent::map_filament_type_to_setting_id(const std::string& filament_type)
{
    const std::string upper = trim_and_upper(filament_type);

    if (upper == "PLA") {
        return "QD_1_0_1";
    }
    if (upper == "ABS") {
        return "QD_1_0_11";
    }
    if (upper == "PETG") {
        return "QD_1_0_41";
    }
    if (upper == "TPU") {
        return "QD_1_0_50";
    }
    return "";
}

std::string QidiPrinterAgent::normalize_model_key(std::string value)
{
    boost::algorithm::to_lower(value);
    std::string normalized;
    normalized.reserve(value.size());
    for (unsigned char c : value) {
        if (std::isalnum(c)) {
            normalized.push_back(static_cast<char>(c));
        }
    }
    return normalized;
}

std::string QidiPrinterAgent::infer_series_id(const std::string& model_id, const std::string& dev_name)
{
    std::string source = model_id.empty() ? dev_name : model_id;
    boost::trim(source);
    if (source.empty()) {
        return "";
    }
    if (is_numeric(source)) {
        return source;
    }

    const std::string key = normalize_model_key(source);
    if (key.find("q2") != std::string::npos) {
        return "1";
    }
    if (key.find("xmax") != std::string::npos && key.find("4") != std::string::npos) {
        return "3";
    }
    if ((key.find("xplus") != std::string::npos || key.find("plus") != std::string::npos) && key.find("4") != std::string::npos) {
        return "0";
    }
    return "";
}

} // namespace Slic3r
