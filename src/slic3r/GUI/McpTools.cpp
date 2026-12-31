#include "McpTools.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>
#include <miniz.h>
#include <nlohmann/json.hpp>

#include <wx/app.h>
#include <wx/event.h>
#include <wx/timer.h>

#include "ActionRegistry.hpp"
#include "BackgroundSlicingProcess.hpp"
#include "Camera.hpp"
#include "Event.hpp"
#include "GCodeViewer.hpp"
#include "GLCanvas3D.hpp"
#include "GLToolbar.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_ObjectList.hpp"
#include "I18N.hpp"
#include "IMSlider.hpp"
#include "Jobs/Job.hpp"
#include "Jobs/Worker.hpp"
#include "MainFrame.hpp"
#include "McpControlServer.hpp"
#include "NativeCommands.hpp"
#include "NotificationManager.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "PresetComboBoxes.hpp"
#include "PrintHostDialogs.hpp"
#include "Tab.hpp"
#include "TinManBuildInfo.hpp"

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ConfigResolutionTrace.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/GCode/BinaryGCode.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r::GUI {

using json   = nlohmann::json;
namespace fs = boost::filesystem;
using Clock  = std::chrono::steady_clock;

namespace {

Plater& plater()
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr || wxGetApp().is_closing() || wxGetApp().mainframe == nullptr)
        throw McpError("Tinman's main window is not ready.");
    return *plater;
}

PresetBundle& bundle() { return *wxGetApp().preset_bundle; }

Preset::Type preset_type(const json& args)
{
    const std::string type = args.value("type", "");
    if (type == "printer")
        return Preset::TYPE_PRINTER;
    if (type == "process")
        return Preset::TYPE_PRINT;
    if (type == "filament")
        return Preset::TYPE_FILAMENT;
    throw McpError("`type` is printer, process or filament.");
}

PresetCollection& collection(Preset::Type type)
{
    switch (type) {
    case Preset::TYPE_PRINTER: return bundle().printers;
    case Preset::TYPE_PRINT: return bundle().prints;
    default: return bundle().filaments;
    }
}

// 1-based filament slot from the arguments, checked against the printer's filament count.
int filament_slot(const json& args)
{
    const int slot  = args.value("slot", 1);
    const int count = static_cast<int>(bundle().filament_presets.size());
    if (slot < 1 || slot > count)
        throw McpError("Filament slot " + std::to_string(slot) + " does not exist; this printer has " + std::to_string(count) + ".");
    return slot;
}

Tab& tab_for(Preset::Type type)
{
    Tab* tab = wxGetApp().get_tab(type);
    if (tab == nullptr)
        throw McpError("That settings tab is not available.");
    return *tab;
}

// The dropdown the user picks this preset from: the sidebar's printer and filament dropdowns and
// the process tab's dropdown.
PresetComboBox& dropdown(Preset::Type type, int slot)
{
    PresetComboBox* combo = nullptr;
    if (type == Preset::TYPE_PRINTER)
        combo = plater().sidebar().printer_combox();
    else if (type == Preset::TYPE_PRINT)
        combo = tab_for(type).get_combo_box();
    else if (auto& combos = plater().sidebar().combos_filament(); slot - 1 < static_cast<int>(combos.size()))
        combo = combos[slot - 1];
    if (combo == nullptr)
        throw McpError("That dropdown is not available.");
    return *combo;
}

bool is_heading(PresetComboBox& combo, int item)
{
    const auto marker = reinterpret_cast<std::size_t>(combo.GetClientData(item));
    return marker >= PresetComboBox::LABEL_ITEM_DISABLED && marker < PresetComboBox::LABEL_ITEM_MAX;
}

std::string item_label(PresetComboBox& combo, int item) { return Preset::remove_suffix_modified(into_u8(combo.GetString(item))); }

std::string item_preset(PresetComboBox& combo, int item)
{
    const std::string alias = Preset::remove_suffix_modified(into_u8(combo.GetItemAlias(item)));
    return alias.empty() ? item_label(combo, item) : alias;
}

// The preset whose settings a type and slot refer to, with its unsaved edits if the tab edits it.
const Preset& settings_preset(Preset::Type type, int slot)
{
    PresetCollection& presets = collection(type);
    if (type != Preset::TYPE_FILAMENT)
        return presets.get_edited_preset();
    const std::string& name = bundle().filament_presets[slot - 1];
    if (presets.get_edited_preset().name == name)
        return presets.get_edited_preset();
    const Preset* preset = presets.find_preset(name);
    if (preset == nullptr)
        throw McpError("Filament slot " + std::to_string(slot) + " has no preset.");
    return *preset;
}

// Makes the filament tab edit the slot's preset, as clicking the slot's edit button does.
void edit_filament_slot(int slot)
{
    Tab&               tab  = tab_for(Preset::TYPE_FILAMENT);
    const std::string& name = bundle().filament_presets[slot - 1];
    if (bundle().filaments.get_edited_preset().name != name && !tab.select_preset(name))
        throw McpError("Switching the filament tab to \"" + name + "\" was cancelled.");
    if (TabPresetComboBox* combo = tab.get_combo_box())
        combo->set_filament_idx(slot - 1);
}

bool any_preset_dirty()
{
    for (Tab* tab : wxGetApp().tabs_list)
        if (tab != nullptr && tab->current_preset_is_dirty())
            return true;
    return false;
}

bool project_unsaved() { return !plater().up_to_date(false, false); }

// Drops unsaved project and preset changes, which the user would otherwise be asked about.
void discard_changes()
{
    bool reload = false;
    for (Tab* tab : wxGetApp().tabs_list) {
        if (tab != nullptr && tab->current_preset_is_dirty()) {
            tab->get_presets()->discard_current_changes();
            reload = true;
        }
    }
    if (reload)
        wxGetApp().load_current_presets(false);
    plater().up_to_date(true, false);
    plater().up_to_date(true, true);
}

std::string format_seconds(double seconds) { return short_time(get_time_dhms(static_cast<float>(seconds))); }

json preset_state(Preset::Type type)
{
    PresetCollection& presets = collection(type);
    json              state   = {{"name", presets.get_edited_preset().name}, {"unsaved_edits", presets.current_is_dirty()}};
    return state;
}

json plate_summary(PartPlate& plate, int index)
{
    return json{{"plate", index + 1},
                {"name", plate.get_plate_name()},
                {"objects", plate.get_objects_on_this_plate().size()},
                {"sliced", plate.is_slice_result_valid()}};
}

// What the user sees after slicing a plate: time, filament, and the warnings and errors.
json plate_result(PartPlate& plate, int index)
{
    json result = plate_summary(plate, index);
    if (plate.is_slice_result_valid()) {
        if (const GCodeProcessorResult* gcode = plate.get_slice_result()) {
            const auto& stats = gcode->print_statistics;
            const double time = stats.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time;
            result["print_time_s"] = std::lround(time);
            result["print_time"]   = format_seconds(time);
            json   filament        = json::array();
            double total_g         = 0.;
            for (const auto& [extruder, volume] : stats.total_volumes_per_extruder) {
                const double diameter = extruder < gcode->filament_diameters.size() ? gcode->filament_diameters[extruder] : 1.75;
                const double density  = extruder < gcode->filament_densities.size() ? gcode->filament_densities[extruder] : 1.24;
                const double grams    = volume * density / 1000.;
                total_g += grams;
                filament.push_back({{"slot", extruder + 1},
                                    {"length_m", std::round(volume / (PI * diameter * diameter / 4.) / 10.) / 100.},
                                    {"weight_g", std::round(grams * 100.) / 100.}});
            }
            result["filament"]       = filament;
            result["total_weight_g"] = std::round(total_g * 100.) / 100.;
            json processor_warnings  = json::array();
            for (GCodeProcessorResult::SliceWarning warning : gcode->warnings) // A copy: the wording call takes non-const
                if (const std::string text = into_u8(Plater::get_slice_warning_string(warning)); !text.empty())
                    processor_warnings.push_back(text);
            if (!processor_warnings.empty())
                result["gcode_warnings"] = processor_warnings;
        }
    }

    json warnings = json::array();
    if (const Print* print = plate.fff_print()) {
        auto add = [&warnings](const PrintStateBase::StateWithWarnings& state, const std::string& object) {
            for (const PrintStateBase::Warning& warning : state.warnings) {
                if (!warning.current)
                    continue;
                json entry = {{"level", warning.level == PrintStateBase::WarningLevel::CRITICAL ? "critical" : "warning"},
                              {"message", warning.message}};
                if (!object.empty())
                    entry["object"] = object;
                warnings.push_back(entry);
            }
        };
        for (int step = 0; step < psCount; ++step)
            add(print->step_state_with_warnings(static_cast<PrintStep>(step)), {});
        for (const PrintObject* object : print->objects()) {
            for (int step = 0; step < posCount; ++step)
                add(object->step_state_with_warnings(static_cast<PrintObjectStep>(step)), object->model_object()->name);
        }
        // As the G-code and the preview count them: supports may print at heights of their own, between the objects' layers.
        if (const unsigned int layers = print->print_statistics().layer_count; layers > 0 && plate.is_slice_result_valid())
            result["layers"] = layers;
        // The warnings about settings that the notifications show, such as line widths that do not suit the nozzles.
        std::vector<StringObjectException> setting_warnings;
        print->validate(&setting_warnings);
        for (const StringObjectException& warning : setting_warnings) {
            if (warning.string.empty())
                continue;
            json entry = {{"level", "warning"}, {"message", warning.string}};
            if (!warning.opt_key.empty())
                entry["setting"] = warning.opt_key;
            if (const auto* object = dynamic_cast<const PrintObject*>(warning.object))
                entry["object"] = object->model_object()->name;
            warnings.push_back(entry);
        }
    }
    if (plate.is_slice_result_valid())
        if (const GCodeProcessorResult* gcode = plate.get_slice_result(); gcode != nullptr && gcode->conflict_result)
            warnings.push_back(mcp_conflict_warning(*gcode->conflict_result));
    result["warnings"] = warnings;
    return result;
}

// The reason the current plate cannot slice, as the notification shows it, or empty.
std::string validation_error()
{
    try {
        StringObjectException error = plater().background_process().validate();
        return error.string;
    } catch (const std::exception& e) {
        return e.what();
    }
}

std::vector<int> plates_with_objects(bool all_plates)
{
    PartPlateList&   plates = plater().get_partplate_list();
    std::vector<int> indices;
    if (!all_plates) {
        indices.push_back(plates.get_curr_plate_index());
        return indices;
    }
    for (int i = 0; i < plates.get_plate_count(); ++i)
        if (!plates.get_plate(i)->empty())
            indices.push_back(i);
    return indices;
}

// The jobs View > Print Host Upload Queue lists, oldest first.
std::vector<PrintHostQueueDialog::JobStatus> upload_jobs()
{
    PrintHostQueueDialog* queue = wxGetApp().mainframe->printhost_queue_dlg();
    return queue != nullptr ? queue->job_statuses() : std::vector<PrintHostQueueDialog::JobStatus>{};
}

// A printer address without a user and password written into it ("http://user:pw@host").
std::string without_credentials(const std::string& address)
{
    const size_t scheme = address.find("://");
    const size_t start  = scheme == std::string::npos ? 0 : scheme + 3;
    const size_t at     = address.substr(0, address.find('/', start)).rfind('@'); // In the host part only
    return at == std::string::npos || at < start ? address : address.substr(0, start) + address.substr(at + 1);
}

// The host's reason, without the "Error uploading to print host:" line the queue puts first.
std::string upload_error(const PrintHostQueueDialog::JobStatus& job) { return job.error.substr(job.error.find('\n') + 1); }

json upload_json(const PrintHostQueueDialog::JobStatus& job)
{
    json entry = {{"host", without_credentials(job.host)}, {"file", job.file}, {"state", job.starting ? "starting" : job.state}};
    if (job.starting)
        entry["status"] = job.status;
    else if (job.state == "uploading")
        entry.update({{"progress", job.progress}, {"status", job.status}});
    if (!job.error.empty())
        entry["error"] = upload_error(job);
    return entry;
}

// The sources Help > Profile Overview names, as identifiers.
const char* origin_kind(ConfigOriginKind kind)
{
    switch (kind) {
    case ConfigOriginKind::Defaults: return "defaults";
    case ConfigOriginKind::SystemPreset: return "system_preset";
    case ConfigOriginKind::UserPreset: return "user_preset";
    case ConfigOriginKind::ImportedPreset: return "imported_preset";
    case ConfigOriginKind::ProjectPreset: return "project_preset";
    case ConfigOriginKind::UnsavedEdit: return "unsaved_edit";
    case ConfigOriginKind::Project: return "project";
    case ConfigOriginKind::ToolVariant: return "tool_variant";
    case ConfigOriginKind::Generated: return "derived";
    case ConfigOriginKind::HardwareContract: return "hardware_contract";
    case ConfigOriginKind::Normalization: return "normalization";
    }
    return "unknown";
}

// ---- Tools ----

McpToolOutcome status(const json&)
{
    Plater&        p      = plater();
    PartPlateList& plates = p.get_partplate_list();
    json           result;
    result["app"] = {{"version", GUI_App::format_display_version()}, {"build", GIT_COMMIT_HASH}, {"data_dir", data_dir()}};
    result["project"] = {{"name", into_u8(p.get_project_name())},
                         {"file", into_u8(p.get_project_filename(".3mf"))},
                         {"unsaved_changes", project_unsaved()}};
    json printer = preset_state(Preset::TYPE_PRINTER);
    if (bundle().physical_printers.has_selection())
        printer["physical_printer"] = bundle().physical_printers.get_selected_full_printer_name();
    const auto* host = bundle().printers.get_edited_preset().config.option<ConfigOptionString>("print_host");
    if (host != nullptr && !host->value.empty())
        printer["host"] = without_credentials(host->value); // Where `print` sends
    json filaments = json::array();
    for (size_t i = 0; i < bundle().filament_presets.size(); ++i) {
        const Preset& preset = settings_preset(Preset::TYPE_FILAMENT, static_cast<int>(i) + 1);
        filaments.push_back({{"slot", i + 1}, {"name", preset.name}, {"unsaved_edits", preset.is_dirty}});
    }
    result["presets"] = {{"printer", printer}, {"process", preset_state(Preset::TYPE_PRINT)}, {"filaments", filaments}};
    json plate_list   = json::array();
    for (int i = 0; i < plates.get_plate_count(); ++i)
        plate_list.push_back(plate_summary(*plates.get_plate(i), i));
    result["plates"]        = plate_list;
    result["current_plate"] = plates.get_curr_plate_index() + 1;
    result["objects"]       = p.model().objects.size();
    result["view"]          = p.is_preview_shown() ? "preview" : p.is_view3D_shown() ? "prepare" : "other";
    result["slicing"]       = p.is_background_process_slicing();
    result["printing_allowed"] = wxGetApp().app_config->get_bool("assistant_print");
    const auto jobs            = upload_jobs();
    if (!jobs.empty()) {
        json recent = json::array(); // The last few, newest last
        for (size_t i = jobs.size() > 5 ? jobs.size() - 5 : 0; i < jobs.size(); ++i)
            recent.push_back(upload_json(jobs[i]));
        result["uploads"] = recent;
    }
    return {result};
}

McpToolOutcome list_presets(const json& args)
{
    const Preset::Type type  = preset_type(args);
    const int          slot  = type == Preset::TYPE_FILAMENT ? filament_slot(args) : 0;
    PresetComboBox&    combo = dropdown(type, slot);
    json               entries = json::array();
    for (int item = 0; item < static_cast<int>(combo.GetCount()); ++item) {
        if (is_heading(combo, item))
            continue;
        json entry = {{"name", item_label(combo, item)}};
        if (const std::string preset = item_preset(combo, item); preset != entry["name"])
            entry["preset"] = preset;
        if (reinterpret_cast<std::size_t>(combo.GetClientData(item)) == PresetComboBox::LABEL_ITEM_PHYSICAL_PRINTER)
            entry["physical_printer"] = true;
        if (item == combo.GetSelection())
            entry["selected"] = true;
        entries.push_back(entry);
    }
    json result = {{"type", args["type"]}, {"entries", entries}};
    if (slot > 0)
        result["slot"] = slot;
    return {result};
}

McpToolOutcome select_preset(const json& args)
{
    const Preset::Type type  = preset_type(args);
    const int          slot  = type == Preset::TYPE_FILAMENT ? filament_slot(args) : 0;
    const std::string  want  = Preset::remove_suffix_modified(args.value("name", ""));
    PresetComboBox&    combo = dropdown(type, slot);
    int                found = -1;
    for (int item = 0; item < static_cast<int>(combo.GetCount()); ++item) {
        if (is_heading(combo, item) || (item_label(combo, item) != want && item_preset(combo, item) != want))
            continue;
        if (found >= 0)
            throw McpError("\"" + want + "\" names more than one entry; use the `preset` name list_presets shows.");
        found = item;
    }
    if (found < 0)
        throw McpError("The dropdown has no entry \"" + want + "\". See list_presets.");

    // What the dropdown does when the user picks an entry.
    combo.SetSelection(found);
    wxCommandEvent event(wxEVT_COMBOBOX, combo.GetId());
    event.SetInt(found);
    event.SetEventObject(&combo);
    combo.GetEventHandler()->ProcessEvent(event);

    json result = {{"type", args["type"]}};
    if (type == Preset::TYPE_FILAMENT) {
        result["slot"]   = slot;
        result["preset"] = bundle().filament_presets[slot - 1];
    } else {
        result["preset"] = collection(type).get_edited_preset().name;
    }
    if (type == Preset::TYPE_PRINTER && bundle().physical_printers.has_selection())
        result["physical_printer"] = bundle().physical_printers.get_selected_full_printer_name();
    return {result};
}

McpToolOutcome get_settings(const json& args)
{
    const Preset::Type type   = preset_type(args);
    const int          slot   = type == Preset::TYPE_FILAMENT ? filament_slot(args) : 0;
    const Preset&      preset = settings_preset(type, slot);
    json               result = {{"type", args["type"]}, {"preset", preset.name}};
    json               values = json::object();
    std::vector<std::string> keys = args.value("keys", std::vector<std::string>());
    if (keys.empty()) {
        if (&preset == &collection(type).get_edited_preset())
            keys = collection(type).current_dirty_options();
        result["note"] = "Settings with unsaved edits.";
    }
    for (const std::string& key : keys) {
        if (!preset.config.has(key))
            throw McpError("The " + args.value("type", "") + " preset has no setting \"" + key + "\".");
        values[key] = mcp_setting_value(preset.config, key);
    }
    result["values"] = values;
    if (args.value("sources", false)) {
        // The resolution Help > Profile Overview shows, which changes nothing.
        ConfigResolutionTrace trace;
        bundle().full_config(true, std::nullopt, std::nullopt, &trace);
        json sources = json::object();
        for (const std::string& key : keys)
            sources[key] = mcp_setting_source(key, trace, slot, plater().model());
        result["sources"] = sources;
    }
    return {result};
}

McpToolOutcome change_settings(const json& args)
{
    const Preset::Type type = preset_type(args);
    if (type == Preset::TYPE_FILAMENT)
        edit_filament_slot(filament_slot(args));
    const std::vector<std::pair<std::string, std::string>> values =
        mcp_ordered_settings(args.value("values", json::object()),
                             type == Preset::TYPE_PRINTER ? Preset::printer_options() :
                             type == Preset::TYPE_PRINT   ? Preset::print_options() :
                                                            Preset::filament_options());
    if (values.empty())
        throw McpError("Give the settings to change in `values`.");
    try {
        tab_for(type).apply_preset_config_values(values);
    } catch (const std::invalid_argument& e) {
        throw McpError(std::string("Nothing changed: ") + e.what());
    }
    PresetCollection& presets = collection(type);
    json              result  = {{"type", args["type"]},
                                 {"preset", presets.get_edited_preset().name},
                                 {"unsaved_edits", presets.current_dirty_options()}};
    if (const json adjusted = mcp_adjusted_settings(presets.get_edited_preset().config, values); !adjusted.empty())
        result["adjusted"] = adjusted;
    return {result};
}

McpToolOutcome save_preset(const json& args)
{
    const Preset::Type type = preset_type(args);
    const std::string  name = args.value("name", "");
    if (name.empty())
        throw McpError("Give the preset a `name`.");
    if (type == Preset::TYPE_FILAMENT)
        edit_filament_slot(filament_slot(args));
    // The save dialog's own name checks run, without showing it.
    if (!tab_for(type).save_preset("", false, false, true, name))
        throw McpError("Tinman did not save the preset.");
    return {json{{"type", args["type"]}, {"saved", collection(type).get_edited_preset().name}}};
}

McpToolOutcome open(const json& args)
{
    const std::string path = args.value("path", "");
    if (path.empty() || !fs::exists(fs::path(path)))
        throw McpError("No file at \"" + path + "\".");
    const bool        is_3mf = boost::algorithm::iends_with(path, ".3mf");
    const std::string as     = args.value("as", is_3mf ? "project" : "model");
    Plater&           p      = plater();
    if (args.value("discard_changes", false))
        discard_changes();
    if (as == "project") {
        if (!is_3mf)
            throw McpError("Only a .3mf opens as a project.");
        p.load_project(from_u8(path), "<loadall>");
    } else if (as == "model") {
        // File > Import's path: an undo step, and an Untitled project takes the model's name.
        if (!p.add_model(false, path))
            throw McpError("Tinman loaded nothing from \"" + path + "\".");
    } else {
        throw McpError("`as` is project or model.");
    }
    return {json{{"opened", path},
                 {"as", as},
                 {"project", into_u8(p.get_project_name())},
                 {"objects", p.model().objects.size()},
                 {"plates", p.get_partplate_list().get_plate_count()}}};
}

McpToolOutcome new_project(const json& args)
{
    const bool discard = args.value("discard_changes", false);
    if (discard)
        discard_changes();
    if (plater().new_project(discard) == wxID_CANCEL)
        throw McpError("Starting a new project was cancelled.");
    return {json{{"objects", 0}}};
}

McpToolOutcome save_project(const json& args)
{
    Plater&           p    = plater();
    const std::string path = args.value("path", "");
    if (path.empty() && p.get_project_filename(".3mf").IsEmpty())
        throw McpError("The project has no file yet; give a `path` ending in .3mf.");
    if (!path.empty() && !boost::algorithm::iends_with(path, ".3mf"))
        throw McpError("A project `path` ends in .3mf.");
    mcp_make_parent_folder(path);
    if (p.save_project(false, from_u8(path)) != wxID_YES)
        throw McpError("Tinman did not save the project.");
    return {json{{"saved", into_u8(p.get_project_filename(".3mf"))}}};
}

// The part types the object list's add menus make, by the names add_part and list_objects use.
constexpr std::array<std::pair<ModelVolumeType, const char*>, 5> PART_TYPES = {{
    {ModelVolumeType::MODEL_PART, "part"},
    {ModelVolumeType::NEGATIVE_VOLUME, "negative_volume"},
    {ModelVolumeType::PARAMETER_MODIFIER, "modifier"},
    {ModelVolumeType::SUPPORT_BLOCKER, "support_blocker"},
    {ModelVolumeType::SUPPORT_ENFORCER, "support_enforcer"},
}};

double round_mm(double value)
{
    const double rounded = std::round(value * 100.) / 100.;
    return rounded == 0. ? 0. : rounded; // Not -0
}

json mm(const Vec3d& value) { return {round_mm(value.x()), round_mm(value.y()), round_mm(value.z())}; }

json bounds_on_plate(const BoundingBoxf3& box, const Vec3d& origin) { return {{"min", mm(box.min - origin)}, {"max", mm(box.max - origin)}}; }

// The corner of the plate the object's first instance is on, which positions on that plate count from.
Vec3d plate_origin(int object_idx)
{
    PartPlateList& plates = plater().get_partplate_list();
    const int      plate  = plates.find_instance(object_idx, 0);
    return plate >= 0 ? plates.get_plate(plate)->get_origin() : Vec3d::Zero();
}

// An [x, y, z] argument.
Vec3d vec3_arg(const json& args, const std::string& key)
{
    const json value = args.value(key, json());
    if (!value.is_array() || value.size() != 3 || !std::all_of(value.begin(), value.end(), [](const json& v) { return v.is_number(); }))
        throw McpError("Give `" + key + "` as [x, y, z] in mm.");
    return {value[0].get<double>(), value[1].get<double>(), value[2].get<double>()};
}

json object_list()
{
    Plater&        p       = plater();
    PartPlateList& plates  = p.get_partplate_list();
    json           objects = json::array();
    for (size_t i = 0; i < p.model().objects.size(); ++i) {
        const ModelObject*  object = p.model().objects[i];
        const BoundingBoxf3 box    = object->instance_bounding_box(0);
        const auto&         config = object->config.get();
        const int           slot   = config.has("extruder") ? config.opt_int("extruder") : 0;
        const int           plate  = plates.find_instance(static_cast<int>(i), 0);
        const Vec3d         origin = plate_origin(static_cast<int>(i));
        json                entry  = {{"object", i + 1},
                                      {"name", object->name},
                                      {"plate", plate >= 0 ? json(plate + 1) : json()},
                                      {"filament_slot", std::max(slot, 1)},
                                      {"size_mm", mm(box.size())},
                                      {"bounds_mm", bounds_on_plate(box, origin)},
                                      {"instances", object->instances.size()},
                                      {"parts", mcp_object_parts(*object, origin)}};
        if (plate < 0)
            entry["off_plate"] = true; // Outside every plate, so it is not sliced
        objects.push_back(entry);
    }
    return objects;
}

McpToolOutcome list_objects(const json&) { return {json{{"objects", object_list()}}}; }

// The object list's right-click Add Support Blocker, Add Support Enforcer, Add Modifier, Add Negative Part and Add Part
// menus, with the size given instead of asked for and the part placed where it is given.
McpToolOutcome add_part(const json& args)
{
    Plater&   p      = plater();
    const int number = args.value("object", 0);
    if (number < 1 || number > static_cast<int>(p.model().objects.size()))
        throw McpError("There is no object " + std::to_string(number) + "; see list_objects.");
    const std::string type_name = args.value("type", "");
    const auto type = std::find_if(PART_TYPES.begin(), PART_TYPES.end(), [&type_name](const auto& t) { return type_name == t.second; });
    if (type == PART_TYPES.end())
        throw McpError("`type` is support_blocker, support_enforcer, modifier, negative_volume or part.");
    const auto [primitive, size] = mcp_primitive(args.value("shape", "box"), vec3_arg(args, "size"));
    const Vec3d origin = plate_origin(number - 1);
    const Vec3d center = origin + vec3_arg(args, "position");

    ModelObject&           object = *p.model().objects[number - 1];
    ObjectList&            list   = *wxGetApp().obj_list();
    Plater::SingleSnapshot single(&p); // One undo step, as from the menu
    list.select_items({{&object, nullptr}});
    ModelVolume* volume = list.get_selected_obj_idx() == number - 1 ? list.add_generic_subobject(primitive, type->first, size, center) : nullptr;
    if (volume == nullptr)
        throw McpError("Tinman could not select object " + std::to_string(number) + " to add the part to.");
    const auto index  = static_cast<size_t>(std::find(object.volumes.begin(), object.volumes.end(), volume) - object.volumes.begin());
    json       result = mcp_object_parts(object, origin)[index];
    result["object"]  = number;
    return {result};
}

McpToolOutcome set_object_filament(const json& args)
{
    Plater&                     p    = plater();
    const int                   slot = args.value("slot", 0);
    std::vector<ObjectVolumeID> ids;
    for (int number : args.value("objects", std::vector<int>())) {
        if (number < 1 || number > static_cast<int>(p.model().objects.size()))
            throw McpError("There is no object " + std::to_string(number) + "; see list_objects.");
        ids.push_back({p.model().objects[number - 1], nullptr});
    }
    if (ids.empty())
        throw McpError("Name the `objects`.");
    if (slot < 1 || slot > static_cast<int>(bundle().filament_presets.size()))
        throw McpError("Filament slot " + std::to_string(slot) + " does not exist.");
    ObjectList* list = wxGetApp().obj_list();
    list->select_items(ids);
    list->set_extruder_for_selected_items(slot);
    return {json{{"objects", args["objects"]}, {"slot", slot}}};
}

McpToolOutcome arrange(const json& args)
{
    Plater& p = plater();
    if (!p.get_ui_job_worker().is_idle())
        throw McpError("Tinman is busy with another job; try again shortly.");
    p.set_prepare_state(args.value("all_plates", false) ? Job::PREPARE_STATE_DEFAULT : Job::PREPARE_STATE_MENU);
    if (args.contains("move_prime_tower"))
        p.arrange(args.at("move_prime_tower").get<bool>());
    else
        p.arrange();
    McpToolOutcome outcome;
    outcome.timeout = std::chrono::seconds(300);
    outcome.poll    = []() -> std::optional<json> {
        if (!plater().get_ui_job_worker().is_idle())
            return std::nullopt;
        // Arranging can renumber objects, and moves objects whose filaments need another bed temperature to their
        // own plate, or off the plate when only the current plate is arranged.
        return json{{"arranged", true}, {"plates", plater().get_partplate_list().get_plate_count()}, {"objects", object_list()}};
    };
    return outcome;
}

McpToolOutcome slice(const json& args)
{
    Plater& p = plater();
    if (p.model().objects.empty())
        throw McpError("There is nothing to slice.");
    const bool all_plates = args.value("all_plates", false);
    wxGetApp().mainframe->slice(all_plates); // The Slice button

    McpToolOutcome outcome;
    outcome.timeout = std::chrono::seconds(std::max(10, args.value("timeout_s", 900)));
    outcome.poll    = [all_plates, started = Clock::now()]() -> std::optional<json> {
        Plater& p = plater();
        if (p.is_background_process_slicing())
            return std::nullopt;
        const std::vector<int> indices = plates_with_objects(all_plates);
        PartPlateList&         plates  = p.get_partplate_list();
        const bool             done    = std::all_of(indices.begin(), indices.end(),
                                                     [&plates](int i) { return plates.get_plate(i)->is_slice_result_valid(); });
        // A slice that cannot start (an invalid setup) never sets the slicing flag.
        if (!done && Clock::now() - started < std::chrono::milliseconds(1500))
            return std::nullopt;
        json results = json::array();
        for (int i : indices)
            results.push_back(plate_result(*plates.get_plate(i), i));
        json result = {{"sliced", done}, {"plates", results}};
        if (!done) {
            std::string error = p.last_slicing_error();
            if (error.empty())
                error = validation_error();
            result["error"] = error.empty() ? "Tinman did not slice; see the window for the reason." : error;
        }
        return result;
    };
    return outcome;
}

McpToolOutcome show(const json& args)
{
    Plater&           p    = plater();
    MainFrame&        main = *wxGetApp().mainframe;
    const std::string view = args.value("view", "");
    if (args.contains("plate")) {
        const int plate = args["plate"].get<int>();
        if (plate < 1 || plate > p.get_partplate_list().get_plate_count())
            throw McpError("There is no plate " + std::to_string(plate) + ".");
        p.select_plate(plate - 1);
    }
    if (view == "prepare") {
        main.select_tab(wxString(TAB_ID_PREPARE));
        return {json{{"view", view}, {"plate", p.get_partplate_list().get_curr_plate_index() + 1}}};
    }
    if (view != "preview")
        throw McpError("`view` is prepare or preview.");
    main.select_tab(wxString(TAB_ID_PREVIEW));

    // The preview loads after the tab switch is processed, so the layer is set when it is there.
    const int      layer = args.value("layer", 0);
    McpToolOutcome outcome;
    outcome.timeout = std::chrono::seconds(30);
    outcome.poll    = [layer, started = Clock::now()]() -> std::optional<json> {
        Plater& p = plater();
        json    result = {{"view", "preview"}, {"plate", p.get_partplate_list().get_curr_plate_index() + 1}};
        GLCanvas3D* canvas = p.get_preview_canvas3D();
        IMSlider*   slider = canvas != nullptr ? canvas->get_gcode_viewer().get_layers_slider() : nullptr;
        const bool  loaded = p.is_preview_shown() && slider != nullptr && slider->GetMaxValue() > 0;
        if (!loaded) {
            if (Clock::now() - started < std::chrono::seconds(5))
                return std::nullopt;
            result["note"] = "The plate has no sliced preview yet; slice it first.";
            return result;
        }
        result["layers"] = slider->GetMaxValue() + 1;
        if (layer > 0) {
            canvas->get_gcode_viewer().show_layer(std::min(layer, slider->GetMaxValue() + 1) - 1);
            canvas->set_as_dirty();
            canvas->request_extra_frame();
            result["layer"] = std::min(layer, slider->GetMaxValue() + 1);
        }
        return result;
    };
    return outcome;
}

// The longest side `screenshot` draws, in pixels.
constexpr int SCREENSHOT_MAX_SIDE = 2048;

// A PNG of the 3D view, drawn off screen at the size asked for, so it works while the window is in the
// background. It changes no settings; like `show`, it switches the window to the view and plate first.
McpToolOutcome screenshot(const json& args)
{
    static const std::set<std::string> cameras = {"iso", "top", "bottom", "front", "rear", "left", "right", "current"};
    Plater&           p          = plater();
    const std::string view       = args.value("view", p.is_preview_shown() ? "preview" : "prepare");
    const std::string camera     = args.value("camera", "iso");
    const std::string fit        = args.value("fit", "objects");
    const bool        all_layers = args.value("all_layers", false);
    const int         width      = std::clamp(args.value("width", 1024), 64, SCREENSHOT_MAX_SIDE);
    const int         height     = std::clamp(args.value("height", 768), 64, SCREENSHOT_MAX_SIDE);
    if (view != "prepare" && view != "preview")
        throw McpError("`view` is prepare or preview.");
    if (cameras.count(camera) == 0)
        throw McpError("`camera` is iso, top, bottom, front, rear, left, right or current.");
    if (fit != "objects" && fit != "plate")
        throw McpError("`fit` is objects or plate.");

    // A plate that is already current is not selected again: selecting one adds an undo step.
    json show_args = {{"view", view}};
    if (args.contains("plate") && args["plate"].get<int>() != p.get_partplate_list().get_curr_plate_index() + 1)
        show_args["plate"] = args["plate"];
    const McpToolOutcome shown = show(show_args);

    McpToolOutcome outcome;
    outcome.timeout = std::chrono::seconds(30);
    outcome.poll    = [shown, view, camera, fit, all_layers, width, height, started = Clock::now()]() -> std::optional<json> {
        std::optional<json> state = shown.poll ? shown.poll() : std::optional<json>(shown.result);
        if (!state)
            return std::nullopt;
        Plater&     p       = plater();
        const bool  preview = view == "preview";
        GLCanvas3D* canvas  = preview ? p.get_preview_canvas3D() : p.get_view3D_canvas3D();
        if (canvas == nullptr)
            throw McpError("That view is not available.");
        GCodeViewer&  gcode = canvas->get_gcode_viewer();
        PartPlate&    plate = *p.get_partplate_list().get_curr_plate();
        BoundingBoxf3 box   = preview && gcode.has_data() ? gcode.get_paths_bounding_box() : plate.get_objects_bounding_box();
        if (fit == "plate" || !box.defined) {
            BoundingBoxf3 bed = plate.get_bounding_box(true);
            bed.min.z() = bed.max.z() = 0.;
            box.merge(bed);
        }
        const Size window = canvas->get_canvas_size();
        const auto place  = [&camera, &box, &window](Camera& image_camera) {
            if (camera == "current") { // The window's view, fitted into the image
                const std::array<int, 4>& image = image_camera.get_viewport();
                image_camera.set_zoom(image_camera.get_zoom() * std::min(static_cast<double>(image[2]) / std::max(1, window.get_width()),
                                                                         static_cast<double>(image[3]) / std::max(1, window.get_height())));
            } else {
                image_camera.select_view(camera);
                image_camera.zoom_to_box(box);
            }
        };
        std::vector<unsigned char> rgb;
        bool                       drawn = false;
        const auto draw = [&]() { drawn = canvas->render_offscreen(rgb, static_cast<unsigned int>(width), static_cast<unsigned int>(height), place); };
        if (preview && all_layers)
            gcode.with_all_layers(draw);
        else
            draw();
        if (!drawn) {
            if (Clock::now() - started < std::chrono::seconds(5)) // A view just switched to may not be drawn yet
                return std::nullopt;
            throw McpError("Tinman could not draw the view off screen. Its window may be hidden, or OpenGL lacks framebuffer objects.");
        }

        size_t png_size = 0; // Flipped, since OpenGL's rows start at the bottom
        void*  png      = tdefl_write_image_to_png_file_in_memory_ex(rgb.data(), width, height, 3, &png_size, MZ_DEFAULT_LEVEL, MZ_TRUE);
        if (png == nullptr)
            throw McpError("Tinman could not encode the image.");
        std::string data(boost::beast::detail::base64::encoded_size(png_size), '\0');
        data.resize(boost::beast::detail::base64::encode(data.data(), png, png_size));
        mz_free(png);

        json result      = std::move(*state); // The view and plate, and in Preview its layer count or why it has none
        result["camera"] = camera;
        result["size"]   = {width, height};
        if (preview && gcode.has_data()) {
            const auto& range      = gcode.get_layers_z_range();
            result["layers_shown"] = all_layers ? json{1, gcode.get_layers_count()} : json{range[0] + 1, range[1] + 1};
            result["color_by"]     = GCodeViewer::view_type_to_config_name(gcode.get_view_type());
        }
        // The bridge hands this to the assistant as an image.
        result["image"] = {{"data", std::move(data)}, {"mimeType", "image/png"}};
        return result;
    };
    return outcome;
}

McpToolOutcome export_sliced(const json& args)
{
    Plater&           p          = plater();
    const std::string path       = args.value("path", "");
    const bool        all_plates = args.value("all_plates", false);
    if (path.empty() || !fs::path(path).is_absolute())
        throw McpError("Give an absolute `path`.");
    PartPlateList&         plates  = p.get_partplate_list();
    const std::vector<int> indices = plates_with_objects(all_plates);
    for (int i : indices)
        if (!plates.get_plate(i)->is_slice_result_valid())
            throw McpError("Plate " + std::to_string(i + 1) + " is not sliced; slice first.");

    if (boost::algorithm::iends_with(path, ".gcode.3mf")) {
        mcp_make_parent_folder(path);
        SaveStrategy strategy = SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::WithGcode | SaveStrategy::SkipModel;
        if (wxGetApp().app_config->get_bool("export_statistics"))
            strategy = strategy | SaveStrategy::WithStatistics;
        if (p.export_3mf(fs::path(path), strategy, all_plates ? PLATE_ALL_IDX : plates.get_curr_plate_index()) < 0)
            throw McpError("Tinman could not write \"" + path + "\".");
        return {json{{"exported", path}, {"bytes", fs::file_size(fs::path(path))}}};
    }
    if (!boost::algorithm::iends_with(path, ".gcode") && !is_binary_gcode_path(path))
        throw McpError("The `path` ends in .gcode, .bgcode or .gcode.3mf.");
    if (all_plates)
        throw McpError("G-code is exported one plate at a time; select the plate with `show`.");

    mcp_make_parent_folder(path);
    boost::system::error_code ignored;
    fs::remove(fs::path(path), ignored); // So a finished export is the new file
    p.export_gcode(false, fs::path(path));
    McpToolOutcome outcome;
    outcome.timeout = std::chrono::seconds(300);
    outcome.poll    = [path]() -> std::optional<json> {
        // The export stays scheduled until Tinman has finished with it, written or not.
        const BackgroundSlicingProcess& process = plater().background_process();
        if (process.running() || process.is_export_scheduled())
            return std::nullopt;
        boost::system::error_code ec;
        if (!fs::exists(fs::path(path), ec))
            throw McpError("The export did not write \"" + path + "\"; see the window for the reason.");
        return json{{"exported", path}, {"bytes", fs::file_size(fs::path(path), ec)}};
    };
    return outcome;
}

// The Print button for a printer reached through its print host (Moonraker, PrusaLink, OctoPrint and
// the like): the same handler asks about G-code conflicts and running uploads, then opens the send
// dialog, which the assistant answers. The upload is then followed until it ends.
McpToolOutcome print_plate(const json& args)
{
    if (!wxGetApp().app_config->get_bool("assistant_print"))
        throw McpError("Sending jobs to printers is off. Only the user can turn it on, in Preferences > General > "
                       "\"Allow AI assistants to send jobs to printers\".");
    Plater&    p    = plater();
    MainFrame& main = *wxGetApp().mainframe;
    if (bundle().use_bbl_network() || wxGetApp().app_config->get_bool("use_printer_agents"))
        throw McpError("This printer is sent to through the Bambu Lab print dialog, which these tools don't use. Press Print in Tinman.");
    if (!main.can_send_gcode())
        throw McpError("The selected printer has no connection to send to. Pick a printer that has one.");
    // Print sends only what Tinman slices. An opened sliced file (.gcode.3mf) or G-code keeps no objects,
    // so its plate shows as sliced yet the send stops without a word.
    if (p.model().objects.empty())
        throw McpError(p.using_exported_file() || p.only_gcode_mode() ?
                           "This plate was opened from a sliced file, which keeps the G-code but not the models, and Print "
                           "sends only plates Tinman slices. Open the project or the models, slice them, then print." :
                           "The plate has no objects. Open or add the models and slice them first.");
    PartPlateList& plates = p.get_partplate_list();
    if (!plates.get_curr_plate()->is_slice_result_valid())
        throw McpError("Plate " + std::to_string(plates.get_curr_plate_index() + 1) + " is not sliced; slice it and check its warnings first.");

    const size_t jobs_before = upload_jobs().size();
    SimpleEvent  event(EVT_GLTOOLBAR_SEND_GCODE);
    p.GetEventHandler()->ProcessEvent(event); // Returns once its dialogs are answered
    if (!p.background_process().is_upload_scheduled() && upload_jobs().size() == jobs_before)
        return {json{{"sent", false},
                     {"note", "Nothing was sent: a question or the send dialog was answered with No or Cancel, or Tinman "
                              "stopped with a message in its window."}}};

    McpToolOutcome outcome;
    outcome.timeout = std::chrono::seconds(std::max(30, args.value("timeout_s", 900)));
    outcome.poll    = [jobs_before]() -> std::optional<json> {
        const auto jobs = upload_jobs();
        if (jobs.size() <= jobs_before) {
            // The G-code is written for the upload before it joins the queue.
            const BackgroundSlicingProcess& process = plater().background_process();
            if (process.running() || process.is_upload_scheduled())
                return std::nullopt;
            throw McpError("Tinman stopped before uploading, while writing the G-code; see the window for the reason.");
        }
        return mcp_print_reply(upload_json(jobs[jobs_before]));
    };
    return outcome;
}

McpToolOutcome calibrate(const json& args)
{
    static const std::map<std::string, std::string> speed_dial = {
        {"temperature", "calib_temperature"},
        {"max_flowrate", "calib_max_volumetric"},
        {"pressure_advance", "calib_pressure_advance"},
        {"adaptive_pressure_advance", "calib_adaptive_pressure_advance"},
        {"adaptive_layer_height", "calib_adaptive_layer_height"},
        {"adaptive_hole_compensation", "calib_adaptive_hole_compensation"},
        {"adaptive_boss_compensation", "calib_adaptive_boss_compensation"},
        {"flow_ratio", "calib_flow_ratio"},
        {"retraction", "calib_retraction"},
        {"cornering", "calib_cornering"},
        {"input_shaping_frequency", "calib_input_shaping_freq"},
        {"input_shaping_damping", "calib_input_shaping_damp"},
        {"vfa", "calib_vfa"},
    };
    static const std::map<std::string, std::pair<TuningGuideTest, const char*>> guide = {
        {"guide_benchy", {TuningGuideTest::Benchy, "3DBenchy"}},
        {"guide_first_layer", {TuningGuideTest::FirstLayer, "First layer"}},
        {"guide_full_bed_first_layer", {TuningGuideTest::FullBedFirstLayer, "Full-bed first layer"}},
        {"guide_bond_check", {TuningGuideTest::BondCheck, "Bond check"}},
        {"guide_cooling", {TuningGuideTest::Cooling, "Cooling and bridges"}},
        {"guide_cooling_to_65", {TuningGuideTest::CoolingTo65, "Cooling and bridges, fins to 65°"}},
        {"guide_dimensional", {TuningGuideTest::Dimensional, "Dimensional accuracy"}},
        {"guide_seams", {TuningGuideTest::Seams, "Seams"}},
        {"guide_top_surface", {TuningGuideTest::TopSurface, "Top surface A/B"}},
        {"guide_top_surface_speed", {TuningGuideTest::TopSurfaceSpeed, "Top surface speed"}},
        {"guide_val01", {TuningGuideTest::VAL01, "VAL01 v2"}},
    };
    const std::string test = args.value("test", "");
    Plater&           p    = plater();
    const int         slot = args.contains("slot") ? filament_slot(args) : 0;
    if (slot > static_cast<int>(bundle().num_physical_filaments()))
        throw McpError("Filament slot " + std::to_string(slot) + " is a mix of other filaments; test one of those instead.");
    if (auto it = speed_dial.find(test); it != speed_dial.end()) {
        // These tests change the filament open for editing and print with its slot, so the slot asked for is opened first.
        if (slot > 0)
            edit_filament_slot(slot);
        // The Calibration menu's path; the test's dialog comes back to the assistant.
        const AppActionRunResult run = NativeCommands::run(it->second);
        if (run.level == AppActionRunResult::Level::Error || run.level == AppActionRunResult::Level::Busy)
            throw McpError(into_u8(run.message));
    } else if (auto guide_test = guide.find(test); guide_test != guide.end()) {
        p.add_tuning_guide_test(guide_test->second.first, _L(guide_test->second.second), std::max(slot, 1));
    } else {
        throw McpError("Unknown test \"" + test + "\".");
    }
    json result = {{"test", test}, {"project", into_u8(p.get_project_name())}, {"objects", p.model().objects.size()}};
    if (!p.model().objects.empty()) {
        const auto& config = p.model().objects.front()->config;
        const int   used   = config.has("extruder") ? std::max(config.opt_int("extruder"), 1) : 1;
        result["slot"]     = used;
        if (used <= static_cast<int>(bundle().filament_presets.size()))
            result["filament"] = bundle().filament_presets[used - 1];
    }
    return {result};
}

McpToolOutcome list_commands(const json&)
{
    json commands = json::array();
    for (const NativeCommand& command : NativeCommands::catalog()) {
        json entry = {{"command", command.key}, {"title", command.title}, {"group", command.group}};
        if (!command.input.empty())
            entry["param"] = command.input;
        commands.push_back(entry);
    }
    return {json{{"commands", commands}}};
}

McpToolOutcome run_command(const json& args)
{
    const std::string key      = args.value("command", "");
    const auto&       catalog  = NativeCommands::catalog();
    if (std::none_of(catalog.begin(), catalog.end(), [&key](const NativeCommand& c) { return c.key == key; }))
        throw McpError("Unknown command \"" + key + "\"; see list_commands.");
    plater();
    const AppActionRunResult run = NativeCommands::run(key, args.value("param", ""));
    static const char* const levels[] = {"success", "info", "error", "busy"};
    json result = {{"command", key}, {"result", levels[static_cast<int>(run.level)]}};
    if (!run.message.empty())
        result["message"] = into_u8(run.message);
    if (run.level == AppActionRunResult::Level::Error)
        throw McpError(into_u8(run.message));
    return {result};
}

McpToolOutcome quit(const json& args)
{
    if (!args.value("discard_changes", false) && (project_unsaved() || any_preset_dirty()))
        throw McpError("The project or a preset has unsaved changes. Save them, or pass discard_changes: true.");
    // Closed after this reply is sent: Close(true) skips every question.
    auto* timer = new wxTimer();
    timer->Bind(wxEVT_TIMER, [timer](wxTimerEvent&) {
        wxTheApp->CallAfter([timer] { delete timer; });
        if (MainFrame* main = wxGetApp().mainframe)
            main->Close(true);
    });
    timer->StartOnce(500);
    return {json{{"quitting", true}}};
}

} // namespace

std::map<std::string, McpToolHandler> mcp_tool_handlers()
{
    return {{"status", status},
            {"list_presets", list_presets},
            {"select_preset", select_preset},
            {"get_settings", get_settings},
            {"change_settings", change_settings},
            {"save_preset", save_preset},
            {"open", open},
            {"new_project", new_project},
            {"save_project", save_project},
            {"list_objects", list_objects},
            {"add_part", add_part},
            {"set_object_filament", set_object_filament},
            {"arrange", arrange},
            {"slice", slice},
            {"show", show},
            {"screenshot", screenshot},
            {"export", export_sliced},
            {"print", print_plate},
            {"calibrate", calibrate},
            {"list_commands", list_commands},
            {"run_command", run_command},
            {"quit", quit}};
}

void mcp_announce_control()
{
    if (NotificationManager* notifications = wxGetApp().notification_manager())
        notifications->push_notification(_u8L("An AI assistant is controlling Tinman. Turn this off in Preferences."));
}

std::optional<json> mcp_print_reply(json upload)
{
    const std::string state = upload.at("state").get<std::string>();
    if (state == "queued" || state == "uploading" || state == "cancelling")
        return std::nullopt;
    if (state == "error")
        throw McpError("The upload to " + upload.at("host").get<std::string>() + " failed: " + upload.value("error", std::string()) +
                       " Tinman shows this in a dialog too; close it with `dialog` (OK).");
    upload["sent"] = state == "completed" || state == "starting";
    if (state == "starting")
        upload["note"] = "The file is on the printer and its start was sent, so don't send it again. The printer is preparing the "
                         "job, which can take many minutes. `uploads` in `status` shows it as completed once it prints.";
    return upload;
}

void mcp_make_parent_folder(const std::string& path)
{
    const fs::path            folder = fs::path(path).parent_path();
    boost::system::error_code ec;
    if (!folder.empty() && !fs::is_directory(folder, ec) && !fs::create_directories(folder, ec) && ec)
        throw McpError("Tinman could not create the folder \"" + folder.string() + "\": " + ec.message());
}

std::vector<std::pair<std::string, std::string>> mcp_ordered_settings(const json& values, const std::vector<std::string>& options)
{
    std::vector<std::pair<std::string, std::string>> ordered;
    for (const auto& [key, value] : values.items())
        ordered.emplace_back(key, value.is_string() ? value.get<std::string>() : value.dump());
    const auto position = [&options](const std::string& key) { return std::find(options.begin(), options.end(), key) - options.begin(); };
    std::stable_sort(ordered.begin(), ordered.end(), [&position](const auto& a, const auto& b) { return position(a.first) < position(b.first); });
    return ordered;
}

json mcp_adjusted_settings(const DynamicPrintConfig& config, const std::vector<std::pair<std::string, std::string>>& values)
{
    json               adjusted = json::object();
    DynamicPrintConfig asked(config);
    for (const auto& [key, value] : values) {
        asked.set_deserialize_strict(key, value);
        if (!(*asked.option(key) == *config.option(key)))
            adjusted[key] = mcp_setting_value(config, key);
    }
    return adjusted;
}

std::string mcp_setting_value(const ConfigBase& config, const std::string& key)
{
    std::string value = config.opt_serialize(key);
    return value.empty() || ConfigResolutionTrace::reportable(key) ? value : "(hidden)";
}

json mcp_conflict_warning(const ConflictResult& conflict)
{
    // The conflict check names the prime tower "WipeTower" and gives it no object.
    const auto name = [](const std::string& object, const void* instance) {
        return instance == nullptr ? std::string("the prime tower") : object;
    };
    const std::string first  = name(conflict._objName1, conflict._obj1);
    const std::string second = name(conflict._objName2, conflict._obj2);
    std::array<char, 32> z{};
    std::snprintf(z.data(), z.size(), "%.2f", conflict._height);
    return {{"level", "critical"},
            {"message", "G-code paths conflict at Z = " + std::string(z.data()) + " mm: " + first + " and " + second +
                            " print into each other. Move them apart before printing."},
            {"conflict", {{"objects", json::array({first, second})}, {"z_mm", std::round(conflict._height * 100.) / 100.}}}};
}

json mcp_object_parts(const ModelObject& object, const Vec3d& origin)
{
    json parts = json::array();
    if (object.instances.empty())
        return parts;
    const Transform3d& instance = object.instances.front()->get_matrix();
    for (size_t i = 0; i < object.volumes.size(); ++i) {
        const ModelVolume& volume = *object.volumes[i];
        const auto type = std::find_if(PART_TYPES.begin(), PART_TYPES.end(), [&volume](const auto& t) { return volume.type() == t.first; });
        parts.push_back({{"part", i + 1},
                         {"name", volume.name},
                         {"type", type != PART_TYPES.end() ? type->second : ModelVolume::type_to_string(volume.type())},
                         {"bounds_mm", bounds_on_plate(volume.mesh().transformed_bounding_box(instance * volume.get_matrix()), origin)}});
    }
    return parts;
}

std::pair<std::string, std::vector<double>> mcp_primitive(const std::string& shape, const Vec3d& size)
{
    if (!size.allFinite() || size.minCoeff() <= 0.)
        throw McpError("Each `size` value is a length in mm, above 0.");
    if (shape == "box")
        return {"Cube", {size.x(), size.y(), size.z()}};
    if (shape == "cylinder") {
        if (std::abs(size.x() - size.y()) > EPSILON)
            throw McpError("A cylinder stands upright: its `size` is [diameter, diameter, height].");
        return {"Cylinder", {size.x(), size.z()}};
    }
    if (shape == "sphere") {
        if (std::abs(size.x() - size.y()) > EPSILON || std::abs(size.x() - size.z()) > EPSILON)
            throw McpError("A sphere's `size` is [diameter, diameter, diameter].");
        return {"Sphere", {size.x()}};
    }
    throw McpError("`shape` is box, cylinder or sphere.");
}

json mcp_setting_source(const std::string& key, const ConfigResolutionTrace& trace, int slot, const Model& model)
{
    json source = json::object();
    if (const auto found = trace.settings().find(key); found != trace.settings().end() && !found->second.empty()) {
        const ConfigResolutionStep& step = found->second.back();
        // A filament setting has an origin per slot; only the slot asked about is reported.
        const auto in_slot  = [slot](const ConfigValueOrigin& origin) { return slot > 0 && origin.material == static_cast<size_t>(slot); };
        const bool per_slot = std::any_of(step.origins.begin(), step.origins.end(), in_slot);
        json       from     = json::array();
        for (const ConfigValueOrigin& origin : step.origins) {
            if (per_slot && !in_slot(origin))
                continue;
            json entry = {{"kind", origin_kind(origin.kind)}};
            if (!origin.preset.empty())
                entry["preset"] = origin.preset;
            if (!origin.parent.empty())
                entry["parent"] = origin.parent;
            if (origin.material != 0)
                entry["slot"] = origin.material;
            if (origin.projected)
                entry["tool_variant"] = true;
            if (origin.kind == ConfigOriginKind::UnsavedEdit)
                entry["saved_value"] = origin.saved_value;
            from.push_back(std::move(entry));
        }
        source["effective_value"] = step.value;
        source["from"]            = std::move(from);
    }

    // What the object list shows as an object's, part's or height range's own settings.
    json overrides = json::array();
    for (size_t i = 0; i < model.objects.size(); ++i) {
        const ModelObject& object = *model.objects[i];
        const auto         add    = [&](const ModelConfig& config, json entry) {
            if (!config.has(key))
                return;
            entry["object"] = i + 1;
            entry["value"]  = config.opt_serialize(key);
            overrides.push_back(std::move(entry));
        };
        add(object.config, {{"name", object.name}});
        for (const ModelVolume* volume : object.volumes)
            add(volume->config, {{"part", volume->name}});
        for (const auto& [range, config] : object.layer_config_ranges)
            add(config, {{"height_range_mm", {range.first, range.second}}});
    }
    if (!overrides.empty())
        source["overrides"] = std::move(overrides);
    return source;
}

} // namespace Slic3r::GUI
