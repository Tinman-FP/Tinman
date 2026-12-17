#include "QidiBox.hpp"

#include "libslic3r/Color.hpp"

#include <algorithm>
#include <cctype>
#include <istream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r {

namespace {

// The firmware has slot0 to slot15 (slot16 is the external spool) and value_t0 to value_t15.
constexpr int max_slots = 16;

// "slot2" -> 2; -1 for anything else, such as 'slot-1' (no slot) or an empty value.
int parse_slot_name(const nlohmann::json& value)
{
    if (!value.is_string())
        return -1;
    const std::string name = value.get<std::string>();
    if (name.size() < 5 || name.compare(0, 4, "slot") != 0 ||
        !std::all_of(name.begin() + 4, name.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        return -1;
    try {
        return std::stoi(name.substr(4));
    } catch (...) {
        return -1;
    }
}

// The key/value lines of an INI file, by section: calls `fn(section, key, value)` for each.
template<typename Fn> void for_each_ini_value(const std::string& content, Fn&& fn)
{
    std::istringstream stream(content);
    std::string        line;
    std::string        section;
    while (std::getline(stream, line)) {
        boost::trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';')
            continue;
        if (line.front() == '[') {
            section = line.back() == ']' ? line.substr(1, line.size() - 2) : std::string();
            continue;
        }
        const auto pos = line.find('=');
        if (pos == std::string::npos)
            continue;
        std::string key   = line.substr(0, pos);
        std::string value = line.substr(pos + 1);
        boost::trim(key);
        boost::trim(value);
        fn(section, key, value);
    }
}

int parse_int(const std::string& text, int fallback)
{
    if (text.empty() || !std::all_of(text.begin(), text.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
        return fallback;
    try {
        return std::stoi(text);
    } catch (...) {
        return fallback;
    }
}

} // namespace

QidiFilamentList parse_qidi_filament_list(const std::string& content)
{
    QidiFilamentList list;
    for_each_ini_value(content, [&list](const std::string& section, const std::string& key, const std::string& value) {
        if (section == "colordict") {
            if (const int number = parse_int(key, -1); number >= 0)
                list.colors[number] = value;
        } else if (boost::starts_with(section, "fila")) {
            const int number = parse_int(section.substr(4), 0);
            if (number <= 0)
                return;
            if (key == "filament")
                list.names[number] = value;
            else if (key == "type")
                list.types[number] = value;
        }
    });
    return list;
}

std::string qidi_box_query_path()
{
    std::string path = "printer/objects/query?save_variables=variables&multi_color_controller=box"
                       "&gcode_macro%20_CODEX_BOX_MATERIALS=types";
    for (int i = 0; i < max_slots; ++i)
        path += "&box_stepper%20slot" + std::to_string(i) + "=runout_button";
    return path;
}

bool parse_qidi_box_status(const std::string& reply, const QidiFilamentList& list, QidiBoxState& state, std::string& error)
{
    state = {};
    const auto json = nlohmann::json::parse(reply, nullptr, false, true);
    if (json.is_discarded()) {
        error = "Invalid JSON response";
        return false;
    }
    const nlohmann::json::json_pointer variables_ptr("/result/status/save_variables/variables");
    if (!json.contains(variables_ptr) || !json[variables_ptr].is_object()) {
        error = "Unexpected JSON structure";
        return false;
    }
    try {
        const auto& status    = json["result"]["status"];
        const auto& variables = json[variables_ptr];

        // The owner's material-match macro (2026-12-17): {"<filament_slot number>": "<type>"}.
        const nlohmann::json::json_pointer types_ptr("/gcode_macro _CODEX_BOX_MATERIALS/types");
        const nlohmann::json*              printer_types = nullptr;
        if (status.contains(types_ptr) && status[types_ptr].is_object())
            printer_types = &status[types_ptr];
        state.matches_material = printer_types != nullptr;
        state.last_load_slot   = parse_slot_name(variables.value("last_load_slot", nlohmann::json()));

        state.reported   = variables.contains("box_count");
        state.box_count  = std::max(0, variables.value("box_count", 1));
        state.enable_box = !(variables.contains("enable_box") && variables.value("enable_box", 0) == 0);

        const int slot_count = std::min(state.box_count * 4, max_slots);
        for (int i = 0; i < slot_count; ++i) {
            const std::string n = std::to_string(i);
            QidiBoxSlot       slot;
            slot.index = i;

            // Newer firmware stores a hex color list and names the material itself instead of using the list's
            // numbers, and only in the slots it has rewritten, so each slot is checked for both forms.
            const auto color_value    = variables.value("color_slot" + n, nlohmann::json(1));
            const auto filament_value = variables.value("filament_slot" + n, nlohmann::json(1));
            const int  color_number   = color_value.is_number() ? color_value.get<int>() : 0;
            slot.filament_number      = filament_value.is_number() ? filament_value.get<int>() : 0;
            slot.vendor               = variables.value("vendor_slot" + n, 0);
            slot.saved_state          = variables.value("slot" + n, 0);
            if (printer_types != nullptr && variables.contains("filament_slot" + n)) {
                // The macro looks the slot's filament up by its saved value as text, so a firmware-written name finds nothing.
                const std::string key = filament_value.is_number() ? std::to_string(filament_value.get<int>()) :
                                        filament_value.is_string() ? filament_value.get<std::string>() : std::string();
                if (const auto it = printer_types->find(key); it != printer_types->end() && it->is_string())
                    slot.printer_type = it->get<std::string>();
            }

            if (color_value.is_array() && !color_value.empty() && color_value[0].is_string())
                slot.color = color_value[0].get<std::string>();
            else if (const auto it = list.colors.find(color_number); it != list.colors.end())
                slot.color = it->second;
            else
                slot.color = "FFFFFFFF";

            // The slot's runout sensor reads 0 while it holds filament; without one, its saved state is used.
            const std::string stepper = "box_stepper slot" + n;
            if (status.contains(stepper)) {
                const auto& sensor = status[stepper];
                const auto  button = sensor.is_object() ? sensor.value("runout_button", nlohmann::json()) : nlohmann::json();
                slot.has_filament  = button.is_number() && button.get<int>() == 0;
            } else {
                slot.has_filament = slot.saved_state != 0;
            }

            if (slot.has_filament) {
                slot.name = "PLA";
                if (const auto it = list.names.find(slot.filament_number); it != list.names.end())
                    slot.name = it->second;
                if (const auto it = list.types.find(slot.filament_number); it != list.types.end() && !it->second.empty())
                    slot.type = it->second;
                if (filament_value.is_string()) {
                    const nlohmann::json::json_pointer decoded("/multi_color_controller/box/box" + std::to_string(i / 4) +
                                                               "_filament_info_" + std::to_string(i % 4) + "_filament_type");
                    if (status.contains(decoded) && status[decoded].is_string()) {
                        slot.name = status[decoded].get<std::string>();
                        slot.type.clear();
                    }
                }
                if (slot.type.empty())
                    slot.type = slot.name;
            }
            state.slots.push_back(std::move(slot));
        }

        for (int tool = 0; tool < max_slots; ++tool) {
            const auto it = variables.find("value_t" + std::to_string(tool));
            if (it == variables.end())
                continue;
            if (const int slot = parse_slot_name(*it); slot >= 0 && slot < slot_count)
                state.tool_slots[tool] = slot;
        }
    } catch (const nlohmann::json::exception& e) {
        // A value of an unexpected type fails the read instead of escaping to the UI
        error = e.what();
        state = {};
        return false;
    }
    return true;
}

std::string qidi_slot_label(int slot)
{
    if (slot < 0 || slot >= max_slots)
        return {};
    return std::to_string(slot / 4 + 1) + char('A' + slot % 4);
}

std::string qidi_display_color(const std::string& color)
{
    std::string hex = boost::trim_copy(color);
    if (!hex.empty() && hex.front() == '#')
        hex.erase(0, 1);
    if ((hex.size() != 6 && hex.size() != 8) ||
        !std::all_of(hex.begin(), hex.end(), [](unsigned char c) { return std::isxdigit(c) != 0; }))
        return {};
    return "#" + boost::to_upper_copy(hex.substr(0, 6));
}

std::string qidi_canonical_type(const std::string& type)
{
    std::string result = boost::to_upper_copy(boost::trim_copy(type));
    for (char& c : result)
        if (c == '_' || c == '/' || std::isspace(static_cast<unsigned char>(c)))
            c = '-';
    while (result.find("--") != std::string::npos)
        boost::replace_all(result, "--", "-");
    boost::trim_if(result, boost::is_any_of("-"));
    return result;
}

std::string qidi_material_family(const std::string& type)
{
    const std::string upper = qidi_canonical_type(type);
    auto has = [&upper](const char* token) { return upper.find(token) != std::string::npos; };

    // Reinforced and specialty families come before their base material.
    static const std::vector<std::pair<const char*, const char*>> families = {
        {"HT-PLA-GF", "HT-PLA-GF"}, {"HT-PLA-CF", "HT-PLA-CF"}, {"PLA-GF", "PLA-GF"},   {"PLA-CF", "PLA-CF"},
        {"ABS-GF", "ABS-GF"},       {"ABS-CF", "ABS-CF"},       {"ASA-GF", "ASA-GF"},   {"ASA-CF", "ASA-CF"},
        {"PCTG-CF", "PCTG-CF"},     {"PETG-CF", "PETG-CF"},     {"PET-CF", "PET-CF"},   {"PET-CG", "PET-CF"},
        {"PCTG", "PCTG"},           {"PPS-CF", "PPS-CF"},       {"PPS-GF", "PPS-GF"},   {"PPA-CF", "PPA-CF"},
        {"PPA-GF", "PPA-GF"},       {"PA12-CF", "PA-CF"},       {"PA6-CF", "PA-CF"},    {"PA-CF", "PA-CF"},
        {"PA-GF", "PA-GF"},         {"PC-CF", "PC-CF"},         {"PC-GF", "PC-GF"},     {"PLA", "PLA"},
        {"ABS", "ABS"},             {"PETG", "PETG"},           {"TPU", "TPU"},         {"ASA", "ASA"},
        {"PA", "PA"},               {"NYLON", "PA"},            {"PC", "PC"},           {"PVA", "PVA"},
    };
    for (const auto& [token, family] : families)
        if (has(token))
            return family;
    return upper;
}

int qidi_printer_material_slot(const QidiBoxState& box, const std::string& material)
{
    // The printer's PRINT_START looks at the first Box only, and at each slot's saved state, not its sensor.
    const std::string wanted = boost::to_upper_copy(material);
    int               pick   = -1;
    for (int i = 0; i < std::min(4, int(box.slots.size())); ++i) {
        const QidiBoxSlot& slot = box.slots[i];
        if (wanted.empty() || slot.saved_state <= 0 || boost::to_upper_copy(slot.printer_type) != wanted)
            continue;
        if (pick < 0 || i == box.last_load_slot)
            pick = i;
    }
    return pick;
}

QidiGcodeStart read_qidi_gcode_start(std::istream& gcode)
{
    QidiGcodeStart    start;
    std::vector<int>& tools = start.tools;
    auto add = [&tools](int tool) {
        if (tool >= 0 && tool < max_slots && std::find(tools.begin(), tools.end(), tool) == tools.end())
            tools.push_back(tool);
    };
    auto is_space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
    auto is_digits = [](const std::string& s) {
        return !s.empty() && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    };
    bool        seen_start = false;
    std::string line;
    while (std::getline(gcode, line)) {
        line.erase(std::min(line.find(';'), line.size())); // A comment, or the config block's template
        const auto        begin = std::find_if_not(line.begin(), line.end(), is_space);
        const std::string command(begin, std::find_if(begin, line.end(), is_space));
        if (command.size() > 1 && (command[0] == 'T' || command[0] == 't') && is_digits(command.substr(1))) {
            const int tool = parse_int(command.substr(1), -1);
            if (start.first_tool < 0 && tool >= 0 && tool < max_slots)
                start.first_tool = tool;
            add(tool);
            continue;
        }
        if (seen_start || !boost::algorithm::iequals(command, "PRINT_START"))
            continue;
        seen_start = true;
        // Its arguments, KEY=VALUE separated by whitespace.
        for (auto it = begin + command.size(); it != line.end();) {
            it              = std::find_if_not(it, line.end(), is_space);
            const auto end  = std::find_if(it, line.end(), is_space);
            const std::string word(it, end);
            it = end;
            if (boost::algorithm::istarts_with(word, "EXTRUDER=") && is_digits(word.substr(9)))
                add(parse_int(word.substr(9), -1));
            else if (boost::algorithm::istarts_with(word, "MATERIAL=") && word.size() > 9 && word.find('[') == std::string::npos &&
                     word.find('{') == std::string::npos)
                start.material = word.substr(9);
        }
    }
    return start;
}

QidiGcodeStart read_qidi_gcode_start_file(const std::string& path)
{
    boost::nowide::ifstream gcode(path);
    return gcode ? read_qidi_gcode_start(gcode) : QidiGcodeStart();
}

std::vector<int> read_qidi_gcode_tools(std::istream& gcode)
{
    return read_qidi_gcode_start(gcode).tools;
}

std::vector<int> default_qidi_tool_slots(const QidiBoxState& box, const std::vector<QidiToolFilament>& tools)
{
    auto distance = [](const std::string& a, const std::string& b) {
        ColorRGB first, second;
        if (!decode_color(qidi_display_color(a), first) || !decode_color(qidi_display_color(b), second))
            return std::numeric_limits<float>::max();
        const float dr = first.r() - second.r(), dg = first.g() - second.g(), db = first.b() - second.b();
        return dr * dr + dg * dg + db * db;
    };

    std::vector<int> result;
    std::set<int>    taken;
    for (const QidiToolFilament& tool : tools) {
        const std::string type   = qidi_canonical_type(tool.type);
        const std::string family = qidi_material_family(tool.type);
        auto loaded = [&box](int slot) { return slot >= 0 && slot < int(box.slots.size()) && box.slots[slot].has_filament; };
        auto same_type = [&](const QidiBoxSlot& slot) { return qidi_canonical_type(slot.type) == type; };
        auto same_family = [&](const QidiBoxSlot& slot) { return qidi_material_family(slot.type) == family; };

        int        pick    = -1;
        const auto current = box.tool_slots.find(tool.tool);
        if (current != box.tool_slots.end() && loaded(current->second) &&
            (type.empty() || same_type(box.slots[current->second]) || same_family(box.slots[current->second])))
            pick = current->second;

        if (pick < 0 && !type.empty()) {
            // Same type before same family; an untaken slot before one an earlier tool took.
            for (const bool family_match : {false, true}) {
                for (const bool allow_taken : {false, true}) {
                    float best = std::numeric_limits<float>::max();
                    for (const QidiBoxSlot& slot : box.slots) {
                        if (!slot.has_filament || (!allow_taken && taken.count(slot.index)) ||
                            !(family_match ? same_family(slot) : same_type(slot)))
                            continue;
                        const float d = distance(tool.color, slot.color);
                        if (pick < 0 || d < best) {
                            pick = slot.index;
                            best = d;
                        }
                    }
                    if (pick >= 0)
                        break;
                }
                if (pick >= 0)
                    break;
            }
        }
        if (pick >= 0)
            taken.insert(pick);
        result.push_back(pick);
    }
    return result;
}

std::string qidi_tool_slot_command(int tool, int slot)
{
    return "SAVE_VARIABLE VARIABLE=value_t" + std::to_string(tool) + " VALUE=\"'slot" + std::to_string(slot) + "'\"";
}

std::string build_qidi_box_script(const std::vector<std::pair<int, int>>& tool_slots, bool external)
{
    if (external)
        return "SAVE_VARIABLE VARIABLE=enable_box VALUE=0";
    std::string script;
    for (const auto& [tool, slot] : tool_slots)
        if (tool >= 0 && tool < max_slots && slot >= 0 && slot < max_slots)
            script += "\n" + qidi_tool_slot_command(tool, slot);
    return script.empty() ? script : "SAVE_VARIABLE VARIABLE=enable_box VALUE=1" + script;
}

} // namespace Slic3r
