#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Semver.hpp"

#include "test_utils.hpp"

using namespace Slic3r;

namespace {

// A library preset, as saved by the user.
const Preset &library_preset(PresetCollection &presets, const std::string &name)
{
    presets.load_preset({}, name, presets.default_preset().config, false);
    return *presets.find_preset(name, false);
}

// What opening a project does when its preset of that name differs from the library's: it loads a
// project-embedded copy named after the project file.
std::string project_copy(PresetCollection &presets, const std::string &source, const std::string &project_file,
                         const std::string &key, ConfigOption *value, PresetCollection::LoadAndSelect select)
{
    DynamicPrintConfig config = presets.find_preset(source, false)->config;
    config.set_key_value(key, value);
    const Preset *copy = presets.load_external_preset(project_file, project_file, source, config, {}, select, Semver(2, 5, 0)).first;
    REQUIRE(copy != nullptr);
    REQUIRE(copy->is_project_embedded);
    return copy->name;
}

// A project-embedded copy as a saved project restores it, selected.
std::string selected_embedded_copy(PresetCollection &presets, Preset::Type type, const std::string &name)
{
    Preset copy(type, name, false);
    copy.config = presets.default_preset().config;
    copy.config.set_key_value(type == Preset::TYPE_PRINTER ? "printer_settings_id" : "print_settings_id", new ConfigOptionString(name));
    copy.is_project_embedded = true;
    copy.is_external         = true;
    std::vector<Preset *>      inputs{&copy};
    PresetsConfigSubstitutions substitutions;
    presets.load_project_embedded_presets(inputs, Preset::get_type_string(type), substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    REQUIRE(presets.select_preset_by_name(name, true));
    return presets.get_selected_preset_name();
}

} // namespace

TEST_CASE("Clearing a project's filament copies gives each slot back the filament it was copied from", "[Preset][ProjectCopy]")
{
    PresetBundle bundle;
    const std::string tuned = library_preset(bundle.filaments, "TUNED - PCTG - r8").name;
    const std::string copy  = project_copy(bundle.filaments, tuned, "OLSON_A20 (2).3mf", "fan_max_speed", new ConfigOptionFloats{10.},
                                           PresetCollection::LoadAndSelect::Never);
    CHECK(copy == "TUNED - PCTG - r8(OLSON_A20 (2).3mf)");
    CHECK(bundle.filaments.project_copy_source(copy) == tuned);

    const std::string other = bundle.filaments.default_preset().name;
    bundle.filament_presets = {copy, other, copy};
    bundle.reset_project_embedded_presets();
    CHECK(bundle.filaments.find_preset(copy, false) == nullptr);
    CHECK(bundle.filament_presets == std::vector<std::string>{tuned, other, tuned});
}

TEST_CASE("A copy's source is found only for project copies of presets still in the library", "[Preset][ProjectCopy]")
{
    PresetBundle bundle;
    PresetCollection &filaments = bundle.filaments;
    const std::string tuned     = library_preset(filaments, "PLA (matte) r2").name;
    std::vector<Preset> inputs;
    for (const char *name : {"PLA (matte) r2-1(job.3mf)", "PLA (matte) r2(plate_1.gcode)", "Gone PLA(job.3mf)", "PLA (matte) r2(notes)"}) {
        Preset preset(Preset::TYPE_FILAMENT, name, false);
        preset.config = filaments.default_preset().config;
        preset.config.set_key_value("filament_settings_id", new ConfigOptionStrings{name});
        preset.is_project_embedded = true;
        preset.is_external         = true;
        inputs.push_back(preset);
    }
    std::vector<Preset *> pointers;
    for (Preset &preset : inputs)
        pointers.push_back(&preset);
    PresetsConfigSubstitutions substitutions;
    filaments.load_project_embedded_presets(pointers, Preset::get_type_string(Preset::TYPE_FILAMENT), substitutions, ForwardCompatibilitySubstitutionRule::Disable);

    // A numbered copy and a copy from a G-code.
    CHECK(filaments.project_copy_source("PLA (matte) r2-1(job.3mf)") == tuned);
    CHECK(filaments.project_copy_source("PLA (matte) r2(plate_1.gcode)") == tuned);
    // The source is gone, or the parentheses don't name a project file.
    CHECK(filaments.project_copy_source("Gone PLA(job.3mf)").empty());
    CHECK(filaments.project_copy_source("PLA (matte) r2(notes)").empty());
    // A library preset is no copy, whatever its name.
    CHECK(filaments.project_copy_source(tuned).empty());
    CHECK(filaments.project_copy_source("Not loaded(job.3mf)").empty());
}

TEST_CASE("A slot whose copy has no usable source keeps today's fallback", "[Preset][ProjectCopy]")
{
    PresetBundle bundle;
    const std::string tuned = library_preset(bundle.filaments, "TUNED - ABS - r6").name;
    const std::string copy  = project_copy(bundle.filaments, tuned, "job.3mf", "fan_max_speed", new ConfigOptionFloats{10.},
                                           PresetCollection::LoadAndSelect::Never);
    const std::string other = library_preset(bundle.filaments, "Printer default filament").name;
    bundle.printers.get_selected_preset().config.option<ConfigOptionStrings>("default_filament_profile", true)->values = {other};
    // The source no longer fits the printer: the slot takes the printer's default filament, as before.
    bundle.filaments.find_preset(tuned, false, true)->is_compatible = false;
    bundle.filament_presets = {copy};
    bundle.reset_project_embedded_presets();
    CHECK(bundle.filament_presets == std::vector<std::string>{other});
}

TEST_CASE("A slot filled by a project's own filament gets back what it held before the project", "[Preset][ProjectCopy]")
{
    PresetBundle bundle;
    AppConfig    config;
    const std::string tuned    = library_preset(bundle.filaments, "TUNED - PCTG - r8").name;
    const std::string other    = library_preset(bundle.filaments, "TUNED - PETG - r2").name;
    const std::string fallback = library_preset(bundle.filaments, "Printer default filament").name;
    const std::string mine     = library_preset(bundle.printers, "My printer 0.4").name;
    const std::string another  = library_preset(bundle.printers, "Another printer 0.4").name;
    for (const std::string &name : {mine, another})
        bundle.printers.find_preset(name, false, true)->config.option<ConfigOptionStrings>("default_filament_profile", true)->values = {fallback};
    REQUIRE(bundle.printers.select_preset_by_name(mine, true));
    bundle.filament_presets = {other, tuned};

    // A filament that is only in the project, so no library preset has its name.
    const auto open_project = [&bundle, &other] {
        const std::string name = "CANDIDATE 0.25 - r1";
        Preset embedded(Preset::TYPE_FILAMENT, name, false);
        embedded.config = bundle.filaments.default_preset().config;
        embedded.config.set_key_value("filament_settings_id", new ConfigOptionStrings{name});
        embedded.is_project_embedded = true;
        embedded.is_external         = true;
        bundle.load_project_embedded_presets({&embedded}, ForwardCompatibilitySubstitutionRule::Disable);
        REQUIRE(bundle.filaments.find_preset(name, false) != nullptr);
        bundle.filament_presets = {other, name, name};
    };

    SECTION("on the selected printer") {
        bundle.remember_slots_before_project(config, mine);
        open_project();
        bundle.reset_project_embedded_presets();
        // The third slot is new with the project, so it has nothing to go back to.
        CHECK(bundle.filament_presets == std::vector<std::string>{other, tuned, fallback});

        // The next project doesn't get this one's slots.
        open_project();
        bundle.reset_project_embedded_presets();
        CHECK(bundle.filament_presets == std::vector<std::string>{other, fallback, fallback});
    }
    SECTION("on another printer, from the slots the app remembers for it") {
        bundle.export_selections(config);
        REQUIRE(bundle.printers.select_preset_by_name(another, true));
        bundle.filament_presets = {other, other};
        bundle.remember_slots_before_project(config, mine);
        REQUIRE(bundle.printers.select_preset_by_name(mine, true));
        open_project();
        bundle.reset_project_embedded_presets();
        CHECK(bundle.filament_presets == std::vector<std::string>{other, tuned, fallback});
    }
    SECTION("unless that filament no longer fits the printer") {
        bundle.remember_slots_before_project(config, mine);
        open_project();
        bundle.filaments.find_preset(tuned, false, true)->is_compatible = false;
        bundle.reset_project_embedded_presets();
        CHECK(bundle.filament_presets == std::vector<std::string>{other, fallback, fallback});
    }
    SECTION("but a copy of a library preset still goes to that preset") {
        bundle.remember_slots_before_project(config, mine);
        const std::string copy = project_copy(bundle.filaments, other, "job.3mf", "fan_max_speed", new ConfigOptionFloats{10.},
                                              PresetCollection::LoadAndSelect::Never);
        bundle.filament_presets = {tuned, copy};
        bundle.reset_project_embedded_presets();
        CHECK(bundle.filament_presets == std::vector<std::string>{tuned, other});
    }
}

TEST_CASE("Clearing a selected process or printer copy selects the preset it was copied from", "[Preset][ProjectCopy]")
{
    PresetBundle bundle;
    bundle.filament_presets = {bundle.filaments.default_preset().name};

    const std::string process = library_preset(bundle.prints, "PRODUCTION - 0.20mm - r1").name;
    REQUIRE(selected_embedded_copy(bundle.prints, Preset::TYPE_PRINT, process + "(job.3mf)") == process + "(job.3mf)");
    bundle.reset_project_embedded_presets();
    CHECK(bundle.prints.get_selected_preset_name() == process);

    const std::string printer = library_preset(bundle.printers, "My printer 0.4").name;
    REQUIRE(selected_embedded_copy(bundle.printers, Preset::TYPE_PRINTER, printer + "(job.3mf)") == printer + "(job.3mf)");
    bundle.reset_project_embedded_presets();
    CHECK(bundle.printers.get_selected_preset_name() == printer);
}

namespace {

const std::vector<std::string> k2_printers{"Creality K2 Plus 0.6 nozzle - TinMan Codex", "Creality K2 Plus 0.6 nozzle - TinMan Codex - Copy"};

// A parentless user filament limited to two printers, with its own material id, and a project copy of it as
// opening a project makes one: the project file holds no printer list (PresetBundle::full_fff_config).
std::string tuned_filament_and_project_copy(PresetBundle &bundle, const std::string &tuned)
{
    library_preset(bundle.filaments, tuned);
    Preset &library = *bundle.filaments.find_preset(tuned, false);
    library.config.option<ConfigOptionStrings>("compatible_printers", true)->values = k2_printers;
    library.filament_id = "CODEXK2PCTG3DFUELR2MVS280";

    DynamicPrintConfig config = library.config;
    config.erase("compatible_printers");
    config.set_key_value("fan_max_speed", new ConfigOptionFloats{90.});
    const Preset *copy = bundle.filaments.load_external_preset("BRIDGE04.3mf", "BRIDGE04.3mf", tuned, config, {},
                                                               PresetCollection::LoadAndSelect::Never, Semver(2, 5, 0)).first;
    REQUIRE(copy != nullptr);
    REQUIRE(copy->is_project_embedded);
    REQUIRE(copy->config.option<ConfigOptionStrings>("compatible_printers")->values.empty());
    REQUIRE(bundle.filaments.select_preset_by_name(copy->name, true));
    return copy->name;
}

} // namespace

TEST_CASE("A filament saved from a project's copy keeps its source's printers and material id", "[Preset][ProjectCopy]")
{
    const bool detach  = GENERATE(true, false);
    const bool replace = GENERATE(false, true);
    ScopedTemporaryDir temp_dir;
    PresetBundle bundle;
    bundle.filaments.update_user_presets_directory(temp_dir.path().string(), PRESET_FILAMENT_NAME);
    const std::string tuned = "3D Fuels PCTG - K2 Plus 0.6 CM2 - CANDIDATE r11";
    tuned_filament_and_project_copy(bundle, tuned);

    // Save the copy under a new name, or back over the preset it was copied from.
    const std::string name = replace ? tuned : "3D Fuels PCTG - K2 Plus 0.6 CM2 - CANDIDATE r12";
    REQUIRE(bundle.filaments.save_current_preset(name, detach));
    const Preset &saved = bundle.filaments.get_selected_preset();
    CHECK(saved.name == name);
    CHECK(saved.is_user());
    // A parentless source can't be a project copy's parent, so the saved preset stands alone either way.
    CHECK(saved.inherits().empty());
    CHECK(saved.config.option<ConfigOptionStrings>("compatible_printers")->values == k2_printers);
    CHECK(saved.filament_id == "CODEXK2PCTG3DFUELR2MVS280");
    CHECK(saved.config.option<ConfigOptionFloats>("fan_max_speed")->values == std::vector<double>{90.});

    DynamicPrintConfig reloaded;
    std::map<std::string, std::string> metadata;
    std::string reason;
    REQUIRE_NOTHROW(reloaded.load_from_json(saved.file, ForwardCompatibilitySubstitutionRule::Disable, metadata, reason));
    CHECK(reloaded.option<ConfigOptionStrings>("compatible_printers")->values == k2_printers);
    CHECK(metadata[BBL_JSON_KEY_FILAMENT_ID] == "CODEXK2PCTG3DFUELR2MVS280");
}

TEST_CASE("A project's copy keeps a printer list set in the editor, and copies saved to the project keep none", "[Preset][ProjectCopy]")
{
    ScopedTemporaryDir temp_dir;
    PresetBundle bundle;
    bundle.filaments.update_user_presets_directory(temp_dir.path().string(), PRESET_FILAMENT_NAME);
    const std::string copy = tuned_filament_and_project_copy(bundle, "PCTG r11");

    SECTION("a list chosen in the editor") {
        bundle.filaments.get_edited_preset().config.option<ConfigOptionStrings>("compatible_printers", true)->values = {"Creality K2 Plus 0.4 nozzle"};
        REQUIRE(bundle.filaments.save_current_preset("PCTG r12", true));
        CHECK(bundle.filaments.get_selected_preset().config.option<ConfigOptionStrings>("compatible_printers")->values ==
              std::vector<std::string>{"Creality K2 Plus 0.4 nozzle"});
    }
    SECTION("a copy saved inside the project") {
        REQUIRE(bundle.filaments.save_current_preset("PCTG r12 for this job", false, true));
        const Preset &saved = bundle.filaments.get_selected_preset();
        CHECK(saved.is_project_embedded);
        CHECK(saved.config.option<ConfigOptionStrings>("compatible_printers")->values.empty());
    }
}

TEST_CASE("A reopened project's copy takes the material id the project names for its slot", "[Preset][ProjectCopy]")
{
    PresetBundle bundle;
    PresetCollection &filaments = bundle.filaments;
    const std::string name = "Gone PCTG r11(BRIDGE04.3mf)";
    // A saved project restores its copy without a material id, and its source is no longer in the library.
    Preset embedded(Preset::TYPE_FILAMENT, name, false);
    embedded.config = filaments.default_preset().config;
    embedded.config.set_key_value("filament_settings_id", new ConfigOptionStrings{name});
    embedded.is_project_embedded = true;
    embedded.is_external         = true;
    std::vector<Preset *>      inputs{&embedded};
    PresetsConfigSubstitutions substitutions;
    filaments.load_project_embedded_presets(inputs, Preset::get_type_string(Preset::TYPE_FILAMENT), substitutions, ForwardCompatibilitySubstitutionRule::Disable);
    REQUIRE(filaments.find_preset(name, false)->filament_id.empty());

    // The project's settings then name that copy and the slot's material id.
    DynamicPrintConfig config = filaments.find_preset(name, false)->config;
    filaments.load_external_preset("BRIDGE04.3mf", "BRIDGE04.3mf", name, config, {}, PresetCollection::LoadAndSelect::Never,
                                   Semver(2, 5, 0), "CODEXK2PCTG3DFUELR2MVS280");
    CHECK(filaments.find_preset(name, false)->filament_id == "CODEXK2PCTG3DFUELR2MVS280");
}

TEST_CASE("Slots that shared one edited filament still share it when the project is opened again", "[Preset][ProjectCopy][Regression]")
{
    const std::string abs = "CANDIDATE - ABS - r3", petg = "TUNED - PETG - r2";
    const auto        nozzle_temperatures = [](const PresetBundle &bundle) {
        return bundle.full_config().option<ConfigOptionInts>("nozzle_temperature")->values;
    };
    const auto open_library = [&abs, &petg](PresetBundle &bundle) {
        library_preset(bundle.filaments, abs);
        library_preset(bundle.filaments, petg);
        bundle.filaments.find_preset(abs, false, true)->config.option<ConfigOptionInts>("nozzle_temperature")->values  = {250};
        bundle.filaments.find_preset(petg, false, true)->config.option<ConfigOptionInts>("nozzle_temperature")->values = {230};
    };

    // An edit of one filament that four slots use, saved with the project but not to the filament.
    PresetBundle saved;
    open_library(saved);
    REQUIRE(saved.filaments.select_preset_by_name(abs, true));
    saved.filaments.get_edited_preset().config.option<ConfigOptionInts>("nozzle_temperature")->values = {265};
    saved.filament_presets = {abs, abs, petg, abs, abs};
    saved.project_config.option<ConfigOptionStrings>("filament_colour")->values.assign(5, "#112233");
    REQUIRE(nozzle_temperatures(saved) == std::vector<int>{265, 265, 230, 265, 265});
    DynamicPrintConfig project = saved.full_config();
    Preset::normalize(project);

    SECTION("with the same settings in every slot") {
        PresetBundle opened;
        open_library(opened);
        opened.load_config_model("job.3mf", std::move(project));

        CHECK(opened.filament_presets == std::vector<std::string>{abs, abs, petg, abs, abs});
        CHECK(opened.filaments.find_preset(abs + "(job.3mf)", false) == nullptr);
        CHECK(opened.filaments.get_edited_preset().name == abs);
        CHECK(opened.filaments.current_is_dirty());
        CHECK(nozzle_temperatures(opened) == std::vector<int>{265, 265, 230, 265, 265});
        // The next edit reaches them all, as it did before the project was saved.
        opened.filaments.get_edited_preset().config.option<ConfigOptionInts>("nozzle_temperature")->values = {270};
        CHECK(nozzle_temperatures(opened) == std::vector<int>{270, 270, 230, 270, 270});
    }

    SECTION("but not a slot with settings of its own") {
        project.option<ConfigOptionInts>("nozzle_temperature")->values = {265, 265, 230, 255, 265};
        PresetBundle opened;
        open_library(opened);
        opened.load_config_model("job.3mf", std::move(project));

        CHECK(opened.filament_presets == std::vector<std::string>{abs, abs, petg, abs + "(job.3mf)", abs});
        CHECK(nozzle_temperatures(opened) == std::vector<int>{265, 265, 230, 255, 265});
    }
}
