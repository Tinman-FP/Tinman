#include "SnapmakerHeads.hpp"

#include "SnapmakerPrinterAgent.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/MaterialType.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r {

// Two feeder units with two heads each: "extruder0" and "extruder1" on the left, "extruder2" and "extruder3" on the right.
static constexpr const char* SNAPMAKER_FEEDERS[] = {"filament_feed left", "filament_feed right"};

std::string snapmaker_heads_query_path()
{
    return "printer/objects/query?print_task_config&filament_feed%20left&filament_feed%20right";
}

bool parse_snapmaker_heads(const std::string& reply, SnapmakerHeadState& state, std::string& error)
{
    state = {};
    try {
        const auto json = nlohmann::json::parse(reply);
        const auto status = json.at("result").at("status");
        const auto ptc    = status.at("print_task_config");
        auto list = [&ptc](const char* key) { return ptc.contains(key) && ptc[key].is_array() ? ptc[key] : nlohmann::json::array(); };
        const auto exist    = list("filament_exist");
        const auto types    = list("filament_type");
        const auto subtypes = list("filament_sub_type");
        const auto colors   = list("filament_color_rgba");
        // Only what the feeder says: a printer without this status, or a head without a feeder, gets no warning.
        auto read_feeder = [&status](SnapmakerHead& head) {
            const std::string key = "extruder" + std::to_string(head.index);
            for (const char* name : SNAPMAKER_FEEDERS) {
                const auto feeder = status.find(name);
                if (feeder == status.end() || !feeder->is_object() || !feeder->contains(key) || !(*feeder)[key].is_object())
                    continue;
                const auto& channel = (*feeder)[key];
                auto        is      = [&channel](const char* field, bool value) {
                    return channel.contains(field) && channel[field].is_boolean() && channel[field].get<bool>() == value;
                };
                if (is("module_exist", false))
                    return;
                head.feeder_empty = is("filament_detected", false);
                // "ok" or what went wrong, such as "residual_filament"; the next load, unload or filament change clears it.
                head.feeder_error = is("filament_detected", true) && channel.contains("channel_error") &&
                                    channel["channel_error"].is_string() && channel["channel_error"].get<std::string>() != "ok";
                return;
            }
        };
        for (size_t i = 0; i < exist.size(); ++i) {
            SnapmakerHead head;
            head.index  = int(i);
            head.loaded = exist[i].is_boolean() && exist[i].get<bool>();
            read_feeder(head);
            auto text   = [i](const nlohmann::json& values) {
                return i < values.size() && values[i].is_string() ? values[i].get<std::string>() : std::string();
            };
            std::string type = text(types);
            if (boost::iequals(type, "NONE"))
                type.clear();
            head.type = SnapmakerPrinterAgent::combine_filament_type(type, text(subtypes));
            // "RRGGBBAA"
            const std::string rgba = text(colors);
            if (rgba.size() >= 6 && std::all_of(rgba.begin(), rgba.begin() + 6, [](unsigned char c) { return std::isxdigit(c) != 0; }))
                head.color = "#" + rgba.substr(0, 6);
            state.heads.push_back(std::move(head));
        }
        for (const auto& head : list("extruder_map_table"))
            state.extruder_map.push_back(head.is_number_integer() ? head.get<int>() : -1);
    } catch (const nlohmann::json::exception& e) {
        error = std::string("Not a print_task_config reply: ") + e.what();
        return false;
    }
    if (state.heads.empty()) {
        error = "The printer reports no print heads.";
        return false;
    }
    return true;
}

std::vector<int> default_snapmaker_heads(const SnapmakerHeadState& state, const std::vector<SnapmakerToolFilament>& tools)
{
    auto distance = [](const std::string& a, const std::string& b) {
        ColorRGB first, second;
        if (!decode_color(a, first) || !decode_color(b, second))
            return std::numeric_limits<float>::max();
        const float dr = first.r() - second.r(), dg = first.g() - second.g(), db = first.b() - second.b();
        return dr * dr + dg * dg + db * db;
    };
    std::vector<int> result;
    std::set<int>    taken;
    for (const SnapmakerToolFilament& tool : tools) {
        const std::string key    = MaterialType::key(tool.type);
        const std::string family = MaterialType::family(tool.type);
        // 2: the head holds the tool's material; 1: a material of its family ("PLA MATTE" for PLA); 0: neither.
        auto rank = [&](const SnapmakerHead& head) {
            if (!head.loaded || key.empty())
                return 0;
            if (MaterialType::key(head.type) == key)
                return 2;
            return MaterialType::family(head.type) == family ? 1 : 0;
        };
        int pick = -1;
        // The tool's own head first, so a job loaded the way it was sliced keeps the printer's identity map.
        if (tool.tool >= 0 && tool.tool < int(state.heads.size()) && rank(state.heads[tool.tool]) == 2)
            pick = tool.tool;
        for (int wanted = 2; wanted >= 1 && pick < 0; --wanted)
            for (const bool allow_taken : {false, true}) {
                float best = 0;
                for (const SnapmakerHead& head : state.heads) {
                    if (rank(head) != wanted || (!allow_taken && taken.count(head.index) != 0))
                        continue;
                    if (const float d = distance(head.color, tool.color); pick < 0 || d < best) {
                        pick = head.index;
                        best = d;
                    }
                }
                if (pick >= 0)
                    break;
            }
        if (pick >= 0)
            taken.insert(pick);
        result.push_back(pick);
    }
    return result;
}

std::string build_snapmaker_extruder_map_script(const std::vector<std::pair<int, int>>& tool_heads)
{
    std::string   script;
    std::set<int> heads;
    for (const auto& [tool, head] : tool_heads) {
        script += "SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=" + std::to_string(tool) + " MAP_EXTRUDER=" + std::to_string(head) + "\n";
        heads.insert(head);
    }
    // Heads, not tools. Firmware without this command only reports it as unknown.
    std::string used;
    for (const int head : heads)
        used += (used.empty() ? "SET_PRINT_USED_EXTRUDERS EXTRUDERS=" : ",") + std::to_string(head);
    return script + used;
}

std::vector<std::pair<int, int>> parse_snapmaker_extruder_map_script(const std::string& script)
{
    std::vector<std::pair<int, int>> result;
    std::istringstream               lines(script);
    std::string                      line;
    while (std::getline(lines, line)) {
        int tool = -1, head = -1;
        std::istringstream words(line);
        std::string        word;
        while (words >> word) {
            if (boost::istarts_with(word, "CONFIG_EXTRUDER="))
                tool = std::atoi(word.c_str() + 16);
            else if (boost::istarts_with(word, "MAP_EXTRUDER="))
                head = std::atoi(word.c_str() + 13);
        }
        if (tool >= 0 && head >= 0)
            result.emplace_back(tool, head);
    }
    return result;
}

bool snapmaker_extruder_map_matches(const std::vector<int>& extruder_map, const std::vector<std::pair<int, int>>& tool_heads)
{
    return std::all_of(tool_heads.begin(), tool_heads.end(), [&extruder_map](const std::pair<int, int>& tool_head) {
        return tool_head.first >= 0 && tool_head.first < int(extruder_map.size()) && extruder_map[tool_head.first] == tool_head.second;
    });
}

} // namespace Slic3r
