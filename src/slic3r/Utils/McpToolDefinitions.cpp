// The tools Tinman offers to AI assistants over MCP. The bridge lists them even while Tinman is
// closed; McpTools.cpp implements them inside Tinman.
#include "McpBridge.hpp"

#include <string>
#include <utility>

namespace Slic3r {

using json = nlohmann::json;

namespace {

json object_schema(json properties = json::object(), json required = json::array())
{
    json schema = {{"type", "object"}, {"properties", std::move(properties)}, {"additionalProperties", false}};
    if (!required.empty())
        schema["required"] = std::move(required);
    return schema;
}

json tool(const char* name, const char* description, json schema = object_schema())
{
    return json{{"name", name}, {"description", description}, {"inputSchema", std::move(schema)}};
}

const json PRESET_TYPE = {{"type", "string"}, {"enum", {"printer", "process", "filament"}}};
const json SLOT        = {{"type", "integer"}, {"minimum", 1}, {"description", "Filament slot, 1 for the first. Default 1."}};
const json DISCARD     = {{"type", "boolean"},
                          {"description", "Throw away unsaved project changes instead of being asked. Default false: Tinman asks, "
                                          "and the question comes back as a dialog."}};

json build_definitions()
{
    json tools = json::array();
    tools.push_back(tool("status",
                         "What Tinman shows now: version, project, selected printer, process and filaments (and whether they have "
                         "unsaved edits), plates, objects, whether a slice is running, any open dialog, whether the user allows sending "
                         "jobs to printers, and the latest uploads to printers."));
    tools.push_back(tool("list_presets",
                         "The entries of a preset dropdown, as the user sees them, with the selected one marked. For printers this "
                         "includes the physical printers.",
                         object_schema({{"type", PRESET_TYPE}, {"slot", SLOT}}, {"type"})));
    tools.push_back(tool("select_preset",
                         "Picks an entry in the printer, process or filament dropdown, exactly as a click would. Use the name "
                         "list_presets shows. If the current preset has unsaved edits Tinman asks what to do with them; the "
                         "question comes back as a dialog.",
                         object_schema({{"type", PRESET_TYPE}, {"name", {{"type", "string"}}}, {"slot", SLOT}}, {"type", "name"})));
    tools.push_back(tool("get_settings",
                         "Reads settings of the selected printer, process or a filament slot's preset, including unsaved edits. "
                         "Without keys it lists the settings that have unsaved edits. With sources, it also says where the value "
                         "slicing uses comes from, as Help > Profile Overview does: the preset (system, user, imported or project) "
                         "and the system preset it inherits from, an unsaved edit and its saved value, project settings, tool "
                         "variants or derived values; and which objects, parts and height ranges override it. Printer connection "
                         "addresses and secrets read \"(hidden)\".",
                         object_schema({{"type", PRESET_TYPE},
                                        {"keys", {{"type", "array"}, {"items", {{"type", "string"}}}, {"description", "Setting keys, e.g. \"layer_height\"."}}},
                                        {"slot", SLOT},
                                        {"sources", {{"type", "boolean"}, {"description", "Add each value's source. Default false."}}}},
                                       {"type"})));
    tools.push_back(tool("change_settings",
                         "Edits settings in the selected printer, process or a filament slot's preset, as typing them into the "
                         "settings tab would; the preset then shows unsaved edits. Values are given as Tinman writes them in "
                         "its config files, e.g. {\"layer_height\": \"0.2\", \"sparse_infill_density\": \"15%\"}. Nothing is "
                         "changed if any value is refused. A value that Tinman changes because it doesn't fit the other "
                         "settings is listed in `adjusted` with the value it has now.",
                         object_schema({{"type", PRESET_TYPE},
                                        {"values", {{"type", "object"}, {"additionalProperties", {{"type", "string"}}}}},
                                        {"slot", SLOT}},
                                       {"type", "values"})));
    tools.push_back(tool("save_preset",
                         "Saves the edited printer, process or filament preset as a user preset under `name`, as the save "
                         "button does.",
                         object_schema({{"type", PRESET_TYPE}, {"name", {{"type", "string"}}}, {"slot", SLOT}}, {"type", "name"})));
    tools.push_back(tool("open",
                         "Opens a project (.3mf) or adds a model (STL, STEP, OBJ, 3MF) to the plate. `as` defaults to project "
                         "for .3mf and model otherwise.",
                         object_schema({{"path", {{"type", "string"}, {"description", "Absolute path."}}},
                                        {"as", {{"type", "string"}, {"enum", {"project", "model"}}}},
                                        {"discard_changes", DISCARD}},
                                       {"path"})));
    tools.push_back(tool("new_project", "Starts a new, empty project.", object_schema({{"discard_changes", DISCARD}})));
    tools.push_back(tool("save_project",
                         "Saves the project, to `path` if given (a .3mf), otherwise to its current file. A folder that doesn't "
                         "exist yet is created.",
                         object_schema({{"path", {{"type", "string"}}}})));
    tools.push_back(tool("list_objects",
                         "The objects in the project: number, name, plate, filament slot, size, instances, bounds on the plate, "
                         "and each object's parts with their type (part, negative_volume, modifier, support_blocker, "
                         "support_enforcer) and bounds. Bounds are in mm on the object's plate, in the printer's coordinates as "
                         "the G-code uses them, for the object's first instance."));
    tools.push_back(tool("add_part",
                         "Adds a part to an object, as the object list's right-click Add Support Blocker, Add Support Enforcer, "
                         "Add Modifier, Add Negative Part or Add Part > Cube, Cylinder or Sphere does. A support blocker stops "
                         "support from being generated inside it, a support enforcer adds support there, a modifier carries "
                         "settings of its own for the region inside it (these tools can't set them yet), a negative volume cuts "
                         "the object away and a part adds to it. `position` is the part's centre and `size` its extent, in mm on "
                         "the object's plate, in the same coordinates as list_objects' bounds; a cylinder stands upright. On an "
                         "object with several instances the part is placed against the first and repeats on each. Returns the "
                         "new part's number, name, type and bounds. Part numbers follow the object list, which keeps parts "
                         "first, then negative volumes, modifiers, blockers and enforcers, so adding a part can renumber the "
                         "others.",
                         object_schema({{"object", {{"type", "integer"}, {"minimum", 1}}},
                                        {"type",
                                         {{"type", "string"},
                                          {"enum", {"support_blocker", "support_enforcer", "modifier", "negative_volume", "part"}}}},
                                        {"shape", {{"type", "string"}, {"enum", {"box", "cylinder", "sphere"}}, {"description", "Default box."}}},
                                        {"size",
                                         {{"type", "array"},
                                          {"items", {{"type", "number"}, {"exclusiveMinimum", 0}}},
                                          {"minItems", 3},
                                          {"maxItems", 3},
                                          {"description", "[x, y, z] in mm. A cylinder is [diameter, diameter, height], a sphere "
                                                          "[diameter, diameter, diameter]."}}},
                                        {"position",
                                         {{"type", "array"},
                                          {"items", {{"type", "number"}}},
                                          {"minItems", 3},
                                          {"maxItems", 3},
                                          {"description", "[x, y, z] of the part's centre, in mm on the plate."}}}},
                                       {"object", "type", "size", "position"})));
    tools.push_back(tool("set_object_filament",
                         "Prints the given objects with a filament slot (the extruder or tool on multi-tool printers), as the "
                         "object list's filament column does.",
                         object_schema({{"objects", {{"type", "array"}, {"items", {{"type", "integer"}, {"minimum", 1}}}}},
                                        {"slot", {{"type", "integer"}, {"minimum", 1}}}},
                                       {"objects", "slot"})));
    tools.push_back(tool("arrange",
                         "Arranges the objects, on the current plate or on all plates, and waits until it is done. Returns the "
                         "objects afterwards: arranging can renumber them, and Tinman keeps filaments that need different bed "
                         "temperatures on separate plates, so an object may move to another plate, or off the plate when only "
                         "the current plate is arranged (marked off_plate; it is not sliced).",
                         object_schema({{"all_plates", {{"type", "boolean"}}},
                                        {"move_prime_tower",
                                         {{"type", "boolean"},
                                          {"description", "Also move each plate's prime tower, beside the parts. Default: the Arrange "
                                                          "setting \"Arrange the prime tower too\"."}}}})));
    tools.push_back(tool("slice",
                         "Slices the current plate (or all plates), as the Slice button does, and waits. Returns per plate the "
                         "estimated print time, filament used per slot, layer count, and every warning or error Tinman shows.",
                         object_schema({{"all_plates", {{"type", "boolean"}}},
                                        {"timeout_s", {{"type", "integer"}, {"minimum", 10}, {"description", "Default 900."}}}})));
    tools.push_back(tool("show",
                         "Switches the main window to Prepare or Preview, optionally to a plate and a layer, so the user sees it.",
                         object_schema({{"view", {{"type", "string"}, {"enum", {"prepare", "preview"}}}},
                                        {"plate", {{"type", "integer"}, {"minimum", 1}}},
                                        {"layer", {{"type", "integer"}, {"minimum", 1}, {"description", "Preview only."}}}},
                                       {"view"})));
    tools.push_back(tool("screenshot",
                         "A PNG of the 3D view in Prepare or Preview, without toolbars, sliders or legend, drawn at the size asked "
                         "for while Tinman's window may stay in the background. Changes no settings. If the window shows the other "
                         "view, or another plate is asked for, Tinman switches to it first, as `show` does. Camera presets frame the "
                         "plate's objects (in Preview its toolpaths), or with fit \"plate\" the whole plate; \"current\" uses the "
                         "window's own camera. Preview shows the layers its layer slider shows, unless all_layers is true. The reply "
                         "also gives the layers shown and what the toolpath colours show (color_by).",
                         object_schema({{"view", {{"type", "string"}, {"enum", {"prepare", "preview"}}, {"description", "Default: the view the window shows."}}},
                                        {"camera",
                                         {{"type", "string"},
                                          {"enum", {"iso", "top", "bottom", "front", "rear", "left", "right", "current"}},
                                          {"description", "Default iso."}}},
                                        {"fit", {{"type", "string"}, {"enum", {"objects", "plate"}}, {"description", "Default objects."}}},
                                        {"plate", {{"type", "integer"}, {"minimum", 1}, {"description", "Default: the current plate."}}},
                                        {"all_layers", {{"type", "boolean"}, {"description", "Preview: show every layer. Default false."}}},
                                        {"width", {{"type", "integer"}, {"minimum", 64}, {"maximum", 2048}, {"description", "Pixels. Default 1024."}}},
                                        {"height", {{"type", "integer"}, {"minimum", 64}, {"maximum", 2048}, {"description", "Pixels. Default 768."}}}})));
    tools.push_back(tool("export",
                         "Exports the sliced result to `path`: a path ending in .gcode writes the current plate's G-code, one "
                         "ending in .bgcode the same as binary G-code (Prusa printers), and one ending in .gcode.3mf a sliced "
                         "3MF (all plates with all_plates). Slice first. Nothing is sent to a printer.",
                         object_schema({{"path", {{"type", "string"}, {"description", "Absolute path."}}},
                                        {"all_plates", {{"type", "boolean"}}}},
                                       {"path"})));
    tools.push_back(tool("print",
                         "Sends the current plate to the selected printer, as the Print button does. Only works when the user has "
                         "turned on Preferences > General > \"Allow AI assistants to send jobs to printers\", and only for "
                         "printers reached through a print host such as Moonraker, PrusaLink or OctoPrint. Slice first, check the "
                         "warnings, check the printer and its host in `status`, and follow the user's rules for when a print may start. "
                         "Tinman then opens its send dialog: "
                         "read it and answer it with the `dialog` tool. A button such as \"Upload and Print\" starts the printer, "
                         "\"Upload\" only stores the file, Cancel sends nothing. The reply follows the upload until it has finished "
                         "or failed. State `starting` means the printer has the job and is preparing it, which can take many "
                         "minutes: don't send it again, `status` lists it until it prints. If the reply comes before the "
                         "upload ends, the upload carries on and `status` lists it.",
                         object_schema({{"timeout_s", {{"type", "integer"}, {"minimum", 30}, {"description", "Default 900."}}}})));
    tools.push_back(tool("calibrate",
                         "Starts a test from the Calibration menu for the selected printer and the filament in `slot`, and says "
                         "which slot and filament the first object on the plate prints with. Most tests open their "
                         "settings dialog: read it and answer it with the `dialog` tool (fill the fields, press OK). Tuning Guide "
                         "tests are added to a new project directly. \"adaptive_pressure_advance\" has a button for each of its "
                         "steps: print the test, then open it again to save its readings and to print the check tower. "
                         "\"adaptive_layer_height\" has one for its ladder, its limits and its comparison part; the command "
                         "obj_adaptive_layer_height gives the selected objects adaptive layer height. \"adaptive_hole_compensation\" prints "
                         "a plate of holes and \"adaptive_boss_compensation\" a plate of round posts; open either again to enter their "
                         "diameters and save the corrections to the filament. Run them after guide_dimensional, holes first.",
                         object_schema({{"test",
                                         {{"type", "string"},
                                          {"enum",
                                           {"temperature", "max_flowrate", "pressure_advance", "adaptive_pressure_advance", "adaptive_layer_height", "adaptive_hole_compensation", "adaptive_boss_compensation", "flow_ratio", "retraction", "cornering",
                                            "input_shaping_frequency", "input_shaping_damping", "vfa", "guide_benchy",
                                            "guide_first_layer", "guide_full_bed_first_layer", "guide_bond_check", "guide_cooling",
                                            "guide_cooling_to_65", "guide_dimensional", "guide_seams", "guide_top_surface", "guide_top_surface_speed", "guide_val01"}}}},
                                        {"slot",
                                         {{"type", "integer"},
                                          {"minimum", 1},
                                          {"description", "The filament slot to test. Name it when several slots are loaded. Default: the "
                                                          "filament open in the Filament tab, or slot 1 for Tuning Guide tests."}}}},
                                       {"test"})));
    tools.push_back(tool("list_commands",
                         "Tinman's Speed Dial commands (object, plate, view and mode commands), which `run_command` runs."));
    tools.push_back(tool("run_command",
                         "Runs a Speed Dial command by key, e.g. \"obj_center\", \"view_iso\", \"plate_add\". Commands act on the "
                         "current selection or plate, as from Speed Dial.",
                         object_schema({{"command", {{"type", "string"}}}, {"param", {{"type", "string"}}}}, {"command"})));
    tools.push_back(tool("dialog",
                         "Reads the dialog Tinman is showing, or answers it. To answer, give the controls to change by the "
                         "index `read` lists (text fields take text, choices take an option's name, checkboxes take true or "
                         "false) and the button to press. Without a button, the controls are only filled in and the dialog is read "
                         "back, since a choice may change other fields. A button named \"Close\" that the dialog does not "
                         "show closes it the way its title bar's close button does. A tool that was waiting on the dialog then finishes and its "
                         "result is returned.",
                         object_schema({{"action", {{"type", "string"}, {"enum", {"read", "answer"}}}},
                                        {"set", {{"type", "object"}, {"description", "{\"<index>\": value}"}}},
                                        {"button", {{"type", "string"}}}},
                                       {"action"})));
    tools.push_back(tool("quit",
                         "Quits Tinman. Refused while the project or a preset has unsaved changes, unless discard_changes is true.",
                         object_schema({{"discard_changes", DISCARD}})));
    return tools;
}

} // namespace

const json& mcp_tool_definitions()
{
    static const json definitions = build_definitions();
    return definitions;
}

bool mcp_is_tool(const std::string& name)
{
    for (const json& tool : mcp_tool_definitions())
        if (tool["name"] == name)
            return true;
    return false;
}

} // namespace Slic3r
