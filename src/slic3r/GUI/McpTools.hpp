#pragma once

#include <map>
#include <string>

#include <nlohmann/json.hpp>

#include "McpControlServer.hpp"

namespace Slic3r {
class ConfigBase;
class ConfigResolutionTrace;
class Model;
} // namespace Slic3r

namespace Slic3r::GUI {

// The assistant tools named in mcp_tool_definitions(), except `dialog`, which the server answers
// itself. Each runs on the GUI thread and does what the matching control in the window does.
std::map<std::string, McpToolHandler> mcp_tool_handlers();

// Tells the user, at the first tool call after a launch, that an assistant is driving Tinman.
void mcp_announce_control();

// Where the value of `key` that slicing uses comes from, as Help > Profile Overview shows it: the last
// step of its resolution (for a filament slot, that slot's preset), and the objects, parts and height
// ranges whose own value overrides it. `slot` is 1-based, or 0 for printer and process settings.
nlohmann::json mcp_setting_source(const std::string& key, const ConfigResolutionTrace& trace, int slot, const Model& model);

// The value of `key` as get_settings reports it. Printer connection secrets and addresses, which
// Help > Profile Overview leaves out too, read "(hidden)" when set, so an assistant never sees them.
std::string mcp_setting_value(const ConfigBase& config, const std::string& key);

} // namespace Slic3r::GUI
