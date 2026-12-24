#pragma once

#include <string>
#include <utility>
#include <vector>

// The Snapmaker U1's four print heads and the map from a job's tools to them, for Upload and Print.
//
// A U1 job names tools T0 to T3, one per project filament. The printer runs each tool on the head its extruder map
// (print_task_config's extruder_map_table) gives, identity unless set, and resets the map when a print ends.
// Upload and Print therefore picks a head for each tool and sets the map with SET_PRINT_EXTRUDER_MAP just before it
// starts the print, as Snapmaker's own slicer does (filament sync plan, 2026-12-17). It also marks the job's heads with
// SET_PRINT_USED_EXTRUDERS: the start G-code checks, heats, loads and purges only marked heads, and a plain print start
// marks none. What a head holds comes from
// print_task_config only: the saved u1_tN_filament variables echo the slicer, not what is loaded. That is what was set
// for the head, though, and a piece of filament left in the toolhead keeps the head listed as loaded, so the feeders
// (filament_feed) say whether any is there and whether it loaded.

namespace Slic3r {

// The extended-info key holding the map Upload and Print sets before it starts the print: one
// "SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=<tool> MAP_EXTRUDER=<head>" line per tool, then one
// "SET_PRINT_USED_EXTRUDERS EXTRUDERS=<head>,<head>" line.
inline constexpr char SNAPMAKER_EXTRUDER_MAP_KEY[] = "snapmaker_extruder_map";

// One print head as print_task_config and its feeder report it.
struct SnapmakerHead
{
    int         index  = 0;           // 0-based; the printer's screen numbers heads from 1
    bool        loaded = false;       // filament_exist
    bool        feeder_empty = false; // Its feeder detects no filament. Only a warning: a spool may bypass the feeder.
    bool        feeder_error = false; // Its feeder has filament, but its last load or unload failed. Only a warning too.
    std::string type;                 // filament_type with its sub type ("PLA", "HT-PLA-GF"); empty if not known
    std::string color;                // "#RRGGBB"; empty if not known
};

struct SnapmakerHeadState
{
    std::vector<SnapmakerHead> heads;
    std::vector<int>           extruder_map; // The head each tool runs on, by tool
};

// The Moonraker query for the heads, their feeders and the map.
std::string snapmaker_heads_query_path();
// Reads a reply to snapmaker_heads_query_path(). False with `error` set when it isn't one.
bool parse_snapmaker_heads(const std::string& reply, SnapmakerHeadState& state, std::string& error);

struct SnapmakerToolFilament
{
    int         tool = 0;
    std::string type;  // The filament's material
    std::string color; // "#RRGGBB"
};

// The head each tool defaults to: the tool's own head when it holds the tool's material, else a loaded head of that
// material with the closest colour, else one of its family (MaterialType::family: "PLA MATTE" for PLA, never PLA-CF),
// a head no earlier tool took before one that did. -1 when none: never a head of another material.
std::vector<int> default_snapmaker_heads(const SnapmakerHeadState& state, const std::vector<SnapmakerToolFilament>& tools);

// The script that maps each tool to its head and marks those heads used, and the tool-head pairs read back out of one.
std::string                      build_snapmaker_extruder_map_script(const std::vector<std::pair<int, int>>& tool_heads);
std::vector<std::pair<int, int>> parse_snapmaker_extruder_map_script(const std::string& script);
// Whether `extruder_map` runs every tool on its head.
bool snapmaker_extruder_map_matches(const std::vector<int>& extruder_map, const std::vector<std::pair<int, int>>& tool_heads);

} // namespace Slic3r
