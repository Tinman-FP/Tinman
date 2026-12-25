#include "QidiPrinterAgent.hpp"
#include "Http.hpp"
#include "QidiBox.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/MaterialType.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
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
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {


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

    const std::string expected_type = MaterialType::key(tray_type);
    for (const auto& p : filaments.get_presets()) {
        if (p.is_default || p.is_external || p.filament_id != filament_id)
            continue;

        const std::string preset_type = p.config.opt_string("filament_type", 0u);
        if (expected_type.empty() || MaterialType::key(preset_type) == expected_type)
            return true;

        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_slot_info: ignoring raw filament id "
                                   << filament_id
                                   << " because printer reports type " << tray_type
                                   << " but preset " << p.name << " is " << preset_type;
        return false;
    }
    return false;
}

// Find the filament_id of the visible, compatible base preset with the slot's filament name and type, or "" if none.
std::string find_filament_id_by_name(const PresetCollection& filaments, const std::string& filament_name, const std::string& filament_type)
{
    // Numeric-slot firmware reports no name, so nothing can match
    if (filament_name.empty())
        return "";
    for (const auto& p : filaments.get_presets()) {
        if (p.is_visible && p.is_compatible
            && filaments.get_preset_base(p) == &p
            && !p.filament_id.empty()
            && QidiPrinterAgent::preset_matches_slot(p.name, p.config.opt_string("filament_type", 0u), filament_name, filament_type))
            return p.filament_id;
    }
    return "";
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
    std::vector<AmsTrayData>   trays;
    std::optional<AmsTrayData> external_spool;
    int                        box_count = 0;
    bool                       slots_ok  = false;
    try {
        slots_ok = fetch_slot_info(device_info.base_url, device_info.api_key, list, series_id, trays, external_spool, box_count, error);
    } catch (const nlohmann::json::exception& e) {
        // A slot value of an unexpected type fails the sync instead of escaping to the UI
        error = e.what();
    }
    if (!slots_ok) {
        BOOST_LOG_TRIVIAL(warning) << "QidiPrinterAgent::fetch_filament_info: Failed to fetch slot info: " << error;
        return false;
    }

    // 4. Build the AMS payload
    build_ams_payload(box_count, box_count * 4 - 1, trays, external_spool ? &*external_spool : nullptr);
    return true;
}

std::string QidiPrinterAgent::build_tool_slot_script(const std::string& ams_mapping, const std::string& ams_mapping2)
{
    // The firmware has value_t0 to value_t15 and slots 0 to 15
    constexpr int slot_count = 16;

    // One entry per filament: its Box slot index, negative when no slot was chosen.
    // The print dialog writes -1 for the external spool too, so ams_mapping2 tells it apart:
    // {"ams_id": 255 or 254, "slot_id": 0} is the external spool, {"ams_id": 255, "slot_id": 255} no choice
    const auto mapping  = nlohmann::json::parse(ams_mapping, nullptr, false);
    const auto mapping2 = nlohmann::json::parse(ams_mapping2, nullptr, false);
    if (!mapping.is_array()) {
        return {};
    }
    auto is_external_spool = [&](int filament) {
        if (!mapping2.is_array() || filament >= int(mapping2.size()) || !mapping2[filament].is_object()) {
            return false;
        }
        const auto ams_id  = mapping2[filament].value("ams_id", nlohmann::json());
        const auto slot_id = mapping2[filament].value("slot_id", nlohmann::json());
        return ams_id.is_number_integer() && devPrinterUtil::IsVirtualSlot(ams_id.get<int>()) && slot_id == 0;
    };

    std::string slot_lines;
    bool        uses_external_spool = false;
    for (int filament = 0; filament < int(mapping.size()) && filament < slot_count; ++filament) {
        if (!mapping[filament].is_number_integer()) {
            continue;
        }
        const int slot = mapping[filament].get<int>();
        if (slot < 0 || slot >= slot_count) {
            // Calibration prints keep the external spool's tray id (254 or 255) in ams_mapping
            uses_external_spool = uses_external_spool || devPrinterUtil::IsVirtualSlot(slot) || is_external_spool(filament);
            continue;
        }
        if (!slot_lines.empty()) {
            slot_lines += '\n';
        }
        slot_lines += qidi_tool_slot_command(filament, slot);
    }
    if (slot_lines.empty() && !uses_external_spool) {
        return {};
    }

    // enable_box is the printer's Use QIDI Box setting. Print start and the T<n> macros read it, and it lasts across prints.
    // As on QIDI's touchscreen, any filament on the external spool turns the Box off; the slots picked for the others are still saved.
    // A printer without a Box offers only the external spool, so it never turns the Box on
    std::string script = std::string("SAVE_VARIABLE VARIABLE=enable_box VALUE=") + (uses_external_spool ? "0" : "1");
    if (!slot_lines.empty()) {
        script += '\n' + slot_lines;
    }
    return script;
}

bool QidiPrinterAgent::print_uploaded_file(const PrintParams& params, const std::string& filename)
{
    const std::string script = build_tool_slot_script(params.ams_mapping, params.ams_mapping2);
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

bool QidiPrinterAgent::fetch_slot_info(const std::string&          base_url,
                                       const std::string&          api_key,
                                       const QidiFilamentList&     list,
                                       const std::string&          series_id,
                                       std::vector<AmsTrayData>&   trays,
                                       std::optional<AmsTrayData>& external_spool,
                                       int&                        box_count,
                                       std::string&                error)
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
    // Newer firmware reports the external spool in multi_color_controller's "extra" object; older firmware has
    // none, and its external spool is left as it was
    const auto status       = nlohmann::json::parse(response_body, nullptr, false, true).at("result").at("status");
    const bool has_external = status.contains(nlohmann::json::json_pointer("/multi_color_controller/extra"));
    // A Box that is turned off keeps its slots: a print from the external spool turns it off, and one from a slot
    // turns it back on (build_tool_slot_script)
    box_count = box.box_count;
    if (box_count == 0 && !has_external) {
        error = "Qidi box/MMU is not present";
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

    // The type set on the printer's screen, as QIDI's filament list gives it ("PAKV" for a Nylon Kevlar the owner
    // added), so a spool syncs to a preset of that type; its family only when the printer has none.
    auto* bundle        = GUI::wxGetApp().preset_bundle;
    auto  sync_material = [bundle](const std::string& type) {
        return bundle != nullptr ? slot_material(bundle->filaments, type) : MaterialType::family(type);
    };

    for (const QidiBoxSlot& slot : box.slots) {
        AmsTrayData tray;
        tray.slot_index   = slot.index;
        tray.tray_color   = slot.color;
        tray.has_filament = slot.has_filament;

        if (tray.has_filament) {
            tray.tray_type = sync_material(slot.type);

            const std::string setting_id = build_setting_id(slot.filament_number, slot.vendor, tray.tray_type);
            tray.tray_info_idx = bundle != nullptr ? find_filament_id(bundle->filaments, slot.product, slot.type, setting_id,
                                                                      slot.vendor == 1 ? "QIDI" : "") :
                                                     setting_id;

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

    external_spool.reset();
    if (has_external) {
        AmsTrayData   spool;
        ExternalSpool info;
        spool.has_filament = parse_external_spool(status, info);
        if (spool.has_filament) {
            spool.tray_type = sync_material(info.type);
            if (bundle != nullptr)
                spool.tray_info_idx = find_filament_id(bundle->filaments, info.name, info.type, "");
            spool.tray_color = info.colors.empty() ? "FFFFFFFF" : info.colors.front();
            if (info.colors.size() > 1)
                spool.tray_colors = info.colors;
        }
        external_spool = spool;
    }

    return true;
}

bool QidiPrinterAgent::parse_external_spool(const nlohmann::json& status, ExternalSpool& spool)
{
    const nlohmann::json::json_pointer info_ptr("/multi_color_controller/extra/filament_info");
    if (!status.contains(info_ptr) || !status[info_ptr].is_object())
        return false;
    const auto& info  = status[info_ptr];
    auto        field = [&](const char* key) {
        return info.contains(key) && info[key].is_string() ? boost::trim_copy(info[key].get<std::string>()) : std::string();
    };

    spool      = ExternalSpool{};
    spool.type = field("filament_type");
    if (spool.type.empty())
        return false;
    const std::string vendor  = field("vendor_str");
    const std::string product = field("filament_str");
    if (!vendor.empty() && !product.empty())
        spool.name = vendor + " " + product;
    if (info.contains("color_rgb_str") && info["color_rgb_str"].is_array()) {
        for (const auto& color : info["color_rgb_str"])
            if (color.is_string() && !color.get<std::string>().empty())
                spool.colors.push_back(color.get<std::string>());
    }
    return true;
}

std::string QidiPrinterAgent::find_filament_id(const PresetCollection& filaments,
                                               const std::string&      filament_name,
                                               const std::string&      type,
                                               const std::string&      setting_id,
                                               const std::string&      vendor)
{
    if (auto id = find_filament_id_by_name(filaments, filament_name, type); !id.empty())
        return id;
    const std::string material = slot_material(filaments, type);
    if (has_usable_preset_id_for_type(filaments, setting_id, material))
        return setting_id;
    return resolve_filament_id_for_tray(filaments, material, vendor);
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

bool QidiPrinterAgent::preset_matches_slot(const std::string& preset_name,
                                           const std::string& preset_type,
                                           const std::string& slot_name,
                                           const std::string& slot_type)
{
    if (slot_name.empty() || slot_type.empty())
        return false;
    // Never sync a preset for a different material, even when the names agree
    if (!boost::iequals(boost::trim_copy(preset_type), boost::trim_copy(slot_type)))
        return false;
    // Drop the "@<printer> <nozzle>" suffix that per-printer system presets carry
    std::string bare = preset_name.substr(0, preset_name.find('@'));
    boost::trim(bare);
    return boost::iequals(bare, boost::trim_copy(slot_name));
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
