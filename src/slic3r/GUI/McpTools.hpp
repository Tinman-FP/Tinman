#pragma once

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "McpControlServer.hpp"

#include "libslic3r/Point.hpp"

namespace Slic3r {
struct ConflictResult;
class ConfigBase;
class ConfigResolutionTrace;
class DynamicPrintConfig;
class Model;
class ModelObject;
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

// The object's parts as list_objects reports them: number, name, type (part, negative_volume, modifier, support_blocker,
// support_enforcer) and bounds on its first instance, in mm from `origin`, the corner of the plate it is on.
nlohmann::json mcp_object_parts(const ModelObject& object, const Vec3d& origin);

// add_part's shape and size, [x, y, z] in mm, as the add menus' primitive and the values of its size dialog. Throws
// McpError when the size does not fit the shape.
std::pair<std::string, std::vector<double>> mcp_primitive(const std::string& shape, const Vec3d& size);

// A G-code path conflict the slice found, as an entry of slice's `warnings`. The window shows it only as a
// notification, so without it an assistant slices a plate whose prime tower or objects print into each other.
nlohmann::json mcp_conflict_warning(const ConflictResult& conflict);

// What `print` replies for the job it sent, an entry of status's `uploads`; empty while the upload is still running. A
// printer that is preparing a started job ends the wait: a FibreSeek takes 10 to 15 minutes to report printing, and a
// call that ran out of time there looked like a failed send. Throws McpError when the upload failed.
std::optional<nlohmann::json> mcp_print_reply(nlohmann::json upload);

// Makes the folder a file is about to be written to, as `mkdir -p` would, if it doesn't exist yet. Otherwise saving a
// project fails without naming the folder, and an export on macOS blames a write-locked SD card. Throws McpError when
// the folder can't be made.
void mcp_make_parent_folder(const std::string& path);

// change_settings' `values` in the order of `options`, the preset type's settings, where a setting comes before the ones
// that changing it resets: support_type resets support_style.
std::vector<std::pair<std::string, std::string>> mcp_ordered_settings(const nlohmann::json& values, const std::vector<std::string>& options);

// The settings of `values` that `config` holds another value for, with that value: the tab adjusts what doesn't fit the
// other settings.
nlohmann::json mcp_adjusted_settings(const DynamicPrintConfig& config, const std::vector<std::pair<std::string, std::string>>& values);

// The value of `key` as get_settings reports it. Printer connection secrets and addresses, which
// Help > Profile Overview leaves out too, read "(hidden)" when set, so an assistant never sees them.
std::string mcp_setting_value(const ConfigBase& config, const std::string& key);

} // namespace Slic3r::GUI
