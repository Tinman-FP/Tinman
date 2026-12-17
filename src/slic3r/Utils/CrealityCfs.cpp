#include "CrealityCfs.hpp"
#include "MoonrakerPrinterAgent.hpp"

#include "libslic3r/Color.hpp"
#include "libslic3r/MaterialType.hpp"

#include <algorithm>
#include <cctype>
#include <istream>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r {

static std::string map_creality_material_id(const std::string& material_id)
{
    static const std::map<std::string, std::string> types = {
        {"000001", "PLA"}, {"000002", "ABS"}, {"000003", "PETG"},
        {"000004", "TPU"}, {"000005", "ASA"}, {"000006", "PA"},
        {"000007", "PC"}, {"000008", "PLA-CF"}, {"000009", "PETG-CF"},
        {"000010", "PA-CF"},
    };
    auto it = types.find(material_id);
    return it == types.end() ? std::string() : it->second;
}

// K2-family firmware reports branded/RFID spools with ids outside the generic
// 0000xx range (a Creality CR-Silk PLA reports "005001"). Those printers also
// publish the resolved name in box.same_material, whose entries are
// [material_id, color, [slots], type_name] - use it as a fallback so a slot is
// not dropped just because its id is missing from the static table above.
static std::map<std::string, std::string> creality_same_material_types(const nlohmann::json& box)
{
    std::map<std::string, std::string> types;
    auto it = box.find("same_material");
    if (it == box.end() || !it->is_array())
        return types;

    for (const auto& entry : *it) {
        if (!entry.is_array() || entry.size() < 4 || !entry[0].is_string() || !entry[3].is_string())
            continue;
        const std::string id   = entry[0].get<std::string>();
        const std::string type = entry[3].get<std::string>();
        if (!id.empty() && !type.empty())
            types.emplace(id, type);
    }
    return types;
}

bool parse_creality_cfs_response(const std::string& response, std::vector<CrealityCfsSlot>& slots)
{
    slots.clear();
    const auto json = nlohmann::json::parse(response, nullptr, false, true);
    if (json.is_discarded() || !json.is_object() || !json.contains("result") ||
        !json["result"].is_object() || !json["result"].contains("status") ||
        !json["result"]["status"].is_object() || !json["result"]["status"].contains("box") ||
        !json["result"]["status"]["box"].is_object())
        return false;

    const auto& box = json["result"]["status"]["box"];
    const auto same_material_types = creality_same_material_types(box);
    for (int tray_idx = 1; tray_idx <= 4; ++tray_idx) {
        auto it = box.find("T" + std::to_string(tray_idx));
        if (it == box.end() || !it->is_object() || MoonrakerPrinterAgent::safe_json_string(*it, "state") != "connect")
            continue;

        const auto& tray = *it;
        const int base_slot = (tray_idx - 1) * 4;
        for (int slot_i = 0; slot_i < 4; ++slot_i) {
            const std::string material_id =
                tray.contains("material_type") ? MoonrakerPrinterAgent::safe_array_string(tray["material_type"], slot_i) : "";
            std::string type = map_creality_material_id(material_id);
            if (type.empty()) {
                auto same_it = same_material_types.find(material_id);
                if (same_it != same_material_types.end())
                    type = same_it->second;
            }
            if (type.empty())
                continue;

            std::string color =
                tray.contains("color_value") ? MoonrakerPrinterAgent::safe_array_string(tray["color_value"], slot_i) : "";
            // Creality prefixes six-digit RGB colors with a leading zero.
            if (color.size() == 7 && color.front() == '0')
                color.erase(0, 1);
            slots.push_back({base_slot + slot_i, type, color});
        }
    }
    return true;
}

int default_creality_mapping_slot(const std::vector<CrealityMappingSlot>& slots, const std::string& type,
                                  const std::string& color, int position, bool used, int named)
{
    if (named >= 0 && named < int(slots.size()) && !slots[named].external && MaterialType::same(slots[named].type, type))
        return named;
    ColorRGB wanted;
    const bool has_color = decode_color(color, wanted);
    auto distance = [&](const CrealityMappingSlot& slot) {
        ColorRGB have;
        if (!has_color || !decode_color(slot.color, have))
            return std::numeric_limits<float>::max();
        const float dr = wanted.r() - have.r(), dg = wanted.g() - have.g(), db = wanted.b() - have.b();
        return dr * dr + dg * dg + db * db;
    };
    for (const bool external : {false, true}) {
        if (external && !used)
            break;
        int   best          = -1;
        float best_distance = std::numeric_limits<float>::max();
        for (int i = 0; i < int(slots.size()); ++i) {
            if (slots[i].external != external || !MaterialType::same(slots[i].type, type))
                continue;
            const float d = distance(slots[i]);
            if (best < 0 || d < best_distance) {
                best          = i;
                best_distance = d;
            }
        }
        if (best >= 0)
            return best;
    }
    // A printer listing no CFS slot starts every job from its spool holder, whatever the mapping.
    const bool has_cfs = std::any_of(slots.begin(), slots.end(), [](const CrealityMappingSlot& slot) { return !slot.external; });
    if (!has_cfs) {
        const auto holder = std::find_if(slots.begin(), slots.end(), [](const CrealityMappingSlot& slot) { return slot.external; });
        if (holder != slots.end())
            return int(holder - slots.begin());
    }
    return -1;
}

std::string read_creality_start_cfs_slot(std::istream& gcode)
{
    // The start G-code comes before the first layer; give up on a file without START_PRINT well before its end.
    static constexpr int max_lines = 100000;
    auto is_space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    std::string line;
    for (int read = 0; read < max_lines && std::getline(gcode, line); ++read) {
        line.erase(std::min(line.find(';'), line.size())); // A comment, or the config block's template
        const auto begin = std::find_if_not(line.begin(), line.end(), is_space);
        const std::string command(begin, std::find_if(begin, line.end(), is_space));
        if (!boost::algorithm::iequals(command, "START_PRINT"))
            continue;
        // Its arguments, KEY=VALUE separated by whitespace.
        for (auto it = begin + command.size(); it != line.end();) {
            it                     = std::find_if_not(it, line.end(), is_space);
            const auto        end  = std::find_if(it, line.end(), is_space);
            const std::string word(it, end);
            it = end;
            if (!boost::algorithm::istarts_with(word, "CFS_SLOT="))
                continue;
            std::string slot = word.substr(9);
            std::transform(slot.begin(), slot.end(), slot.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            const bool valid = slot.size() >= 3 && slot.front() == 'T' && std::isupper(static_cast<unsigned char>(slot.back())) &&
                               std::all_of(slot.begin() + 1, slot.end() - 1, [](unsigned char c) { return std::isdigit(c) != 0; });
            return valid ? slot : std::string();
        }
        return {};
    }
    return {};
}

std::string read_creality_start_cfs_slot_file(const std::string& path)
{
    boost::nowide::ifstream gcode(path);
    return gcode ? read_creality_start_cfs_slot(gcode) : std::string();
}

} // namespace Slic3r
