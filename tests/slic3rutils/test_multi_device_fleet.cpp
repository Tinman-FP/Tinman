#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TinManMachineProfileContract.hpp"
#include "slic3r/GUI/MultiDeviceFleet.hpp"

using namespace Slic3r;
using namespace Slic3r::GUI;

namespace {

MultiDeviceProfile profile(const std::string& name, const std::string& print_host, const std::string& webui = {})
{
    MultiDeviceProfile result;
    result.name = result.preset = name;
    result.connection.set_key_value("print_host", new ConfigOptionString(print_host));
    result.connection.set_key_value("print_host_webui", new ConfigOptionString(webui));
    return result;
}

MultiDeviceMachine machine(const std::string& dev_id, const std::string& dev_ip, bool picked)
{
    return {dev_id, "Machine " + dev_id, dev_ip, picked};
}

const MultiDeviceEntry* entry_named(const std::vector<MultiDeviceEntry>& entries, const std::string& name)
{
    const auto it = std::find_if(entries.begin(), entries.end(), [&name](const MultiDeviceEntry& entry) { return entry.name == name; });
    return it == entries.end() ? nullptr : &*it;
}

const MultiDeviceProfile* profile_named(const std::vector<MultiDeviceProfile>& profiles, const std::string& name)
{
    const auto it = std::find_if(profiles.begin(), profiles.end(), [&name](const MultiDeviceProfile& p) { return p.name == name; });
    return it == profiles.end() ? nullptr : &*it;
}

} // namespace

TEST_CASE("A printer address reduces to its host", "[MultiDeviceFleet]")
{
    const auto [address, host] = GENERATE(table<std::string, std::string>({
        {"192.0.2.10", "192.0.2.10"},
        {"  192.0.2.10:80  ", "192.0.2.10"},
        {"http://192.0.2.10:7125/", "192.0.2.10"},
        {"https://user:secret@Printer.Local.:443/api/files?print=1#top", "printer.local"},
        {"[2001:DB8::5]:7125", "2001:db8::5"},
        {"http://[2001:db8::5]/", "2001:db8::5"},
        {"2001:db8::5", "2001:db8::5"},
        {"", ""},
    }));
    CAPTURE(address);
    CHECK(multi_device_host_key(address) == host);
}

TEST_CASE("Profiles that reach one printer are listed once", "[MultiDeviceFleet]")
{
    std::vector<MultiDeviceProfile> profiles{
        profile("Voron 0.4", "192.0.2.10"),
        profile("Voron 0.6", "http://192.0.2.10:7125", "http://192.0.2.10/"),
        profile("Voron ABS", "", "HTTP://192.0.2.10"),
        profile("Other printer", "192.0.2.11"),
    };

    const auto entries = multi_device_fleet(profiles, {});
    REQUIRE(entries.size() == 2);
    const MultiDeviceEntry* voron = entry_named(entries, "Voron 0.4");
    REQUIRE(voron != nullptr);
    CHECK(voron->host == "192.0.2.10");
    CHECK(voron->id == "192.0.2.10");
    CHECK(voron->dev_id.empty());
    REQUIRE(voron->profile.has_value());
    CHECK(voron->profile->preset == "Voron 0.4");
    // The owner's address is queried first, then every other address the profiles give.
    CHECK(voron->urls == std::vector<std::string>{"192.0.2.10", "http://192.0.2.10:7125", "http://192.0.2.10/", "HTTP://192.0.2.10"});
    CHECK(entry_named(entries, "Other printer") != nullptr);
}

TEST_CASE("The owner of a shared address is chosen by the link rules", "[MultiDeviceFleet]")
{
    std::vector<MultiDeviceProfile> profiles{
        profile("A overlay", "192.0.2.20"),
        profile("B overlay default", "192.0.2.20"),
        profile("C own address", "192.0.2.20"),
        profile("D selected", "192.0.2.20"),
        profile("E physical", "192.0.2.20"),
    };
    for (MultiDeviceProfile& p : profiles)
        p.shared_connection = true;
    const auto owner = [&profiles]() {
        const auto entries = multi_device_fleet(profiles, {});
        REQUIRE(entries.size() == 1);
        return entries.front().name;
    };

    // Each step gives one more profile a stronger claim, and that profile takes over.
    CHECK(owner() == "A overlay"); // no claims: the first name
    profiles[1].model_default = true;
    CHECK(owner() == "B overlay default");
    profiles[2].shared_connection = false;
    CHECK(owner() == "C own address");
    profiles[3].selected = true;
    CHECK(owner() == "D selected");
    profiles[4].physical = true;
    CHECK(owner() == "E physical");
}

TEST_CASE("A machine on a profile's host joins that profile's entry", "[MultiDeviceFleet]")
{
    const std::vector<MultiDeviceProfile> profiles{
        profile("Bambu X1C", "192.0.2.30"),
        profile("Qidi Plus 4", "http://192.0.2.31"),
    };
    const std::vector<MultiDeviceMachine> machines{
        machine("00M00A000000001", "192.0.2.30", true), // a picked Bambu LAN printer
        machine("192.0.2.31:7125", "192.0.2.31:7125", false), // added by a printer agent, not picked
    };

    const auto entries = multi_device_fleet(profiles, machines);
    REQUIRE(entries.size() == 2);
    const MultiDeviceEntry* bambu = entry_named(entries, "Bambu X1C");
    REQUIRE(bambu != nullptr);
    CHECK(bambu->dev_id == "00M00A000000001");
    CHECK(bambu->id == "192.0.2.30");
    const MultiDeviceEntry* qidi = entry_named(entries, "Qidi Plus 4");
    REQUIRE(qidi != nullptr);
    CHECK(qidi->dev_id == "192.0.2.31:7125");
    CHECK(qidi->urls == std::vector<std::string>{"http://192.0.2.31", "192.0.2.31:7125"});
}

TEST_CASE("Picked machines without a profile keep their own entry", "[MultiDeviceFleet]")
{
    const std::vector<MultiDeviceMachine> machines{
        machine("CLOUD01", "", true),                         // a cloud printer with no LAN address
        machine("192.0.2.40:7125", "192.0.2.40:7125", true),  // one printer saved under two addresses
        machine("192.0.2.40", "192.0.2.40", true),
        machine("192.0.2.41", "192.0.2.41", false),           // not picked, no profile
    };

    const auto entries = multi_device_fleet({}, machines);
    REQUIRE(entries.size() == 2);
    const MultiDeviceEntry* cloud = entry_named(entries, "Machine CLOUD01");
    REQUIRE(cloud != nullptr);
    CHECK(cloud->id == "CLOUD01");
    CHECK(cloud->host.empty());
    CHECK_FALSE(cloud->profile.has_value());
    const MultiDeviceEntry* lan = entry_named(entries, "Machine 192.0.2.40");
    REQUIRE(lan != nullptr);
    CHECK(lan->id == "192.0.2.40");
    CHECK(lan->dev_id == "192.0.2.40");
}

TEST_CASE("Printers on different hosts stay separate", "[MultiDeviceFleet]")
{
    MultiDeviceProfile first  = profile("Repetier printer A", "192.0.2.50");
    MultiDeviceProfile second = profile("Repetier printer B", "192.0.2.50");
    for (auto [p, printer] : {std::pair{&first, "printer_a"}, std::pair{&second, "printer_b"}}) {
        p->connection.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htRepetier));
        p->connection.set_key_value("printhost_port", new ConfigOptionString(printer));
    }
    const std::vector<MultiDeviceProfile> profiles{
        profile("Same model, first unit", "192.0.2.51"),
        profile("Same model, second unit", "192.0.2.52"),
        // A hostname is not resolved, so it does not match the address it stands for.
        profile("By name", "voron.local"),
        profile("By address", "192.0.2.53"),
        first,
        second,
    };

    const auto entries = multi_device_fleet(profiles, {});
    CHECK(entries.size() == profiles.size());
    const MultiDeviceEntry* repetier = entry_named(entries, "Repetier printer B");
    REQUIRE(repetier != nullptr);
    CHECK(repetier->id == "192.0.2.50/printer_b");
}

TEST_CASE("Printer profiles with an address are read from the preset bundle", "[MultiDeviceFleet]")
{
    PresetBundle bundle;
    AppConfig    app_config;
    const auto add = [&bundle](const std::string& name, const std::string& model, const std::string& print_host, bool system) {
        DynamicPrintConfig config(bundle.printers.default_preset().config);
        config.set_key_value("printer_model", new ConfigOptionString(model));
        config.set_key_value("print_host", new ConfigOptionString(print_host));
        bundle.printers.load_preset(std::string(), name, config, false).is_system = system;
    };

    // A TinMan catalog machine whose connection lives in the app config overlay, for every nozzle.
    add("Qidi X-Plus 4 0.4 nozzle - TinMan Codex", "Qidi X-Plus 4", "", true);
    add("Qidi X-Plus 4 0.6 nozzle - TinMan Codex", "Qidi X-Plus 4", "", true);
    DynamicPrintConfig saved_connection(bundle.printers.default_preset().config);
    saved_connection.set_key_value("printer_model", new ConfigOptionString("Qidi X-Plus 4"));
    saved_connection.set_key_value("print_host", new ConfigOptionString("192.0.2.145"));
    REQUIRE(tinmanx_remember_machine_connection(app_config, "Qidi X-Plus 4 0.6 nozzle - TinMan Codex", saved_connection));

    add("Workshop Voron", "Voron 2.4", "http://192.0.2.60:7125", false);
    add("No connection", "Voron 2.4", "", false);
    add("Prusa Connect printer", "Prusa MK4", "https://connect.prusa3d.example", false);
    bundle.printers.find_preset("Prusa Connect printer", false)
        ->config.set_key_value("host_type", new ConfigOptionEnum<PrintHostType>(htPrusaConnect));

    DynamicPrintConfig bench(bundle.physical_printers.default_config());
    bench.set_key_value("print_host", new ConfigOptionString("192.0.2.70"));
    bench.set_key_value("preset_names", new ConfigOptionStrings({"Workshop Voron"}));
    bundle.physical_printers.load_printer(std::string(), "Bench printer", std::move(bench), false);

    // The app connects with the selected preset's edited copy, unsaved changes included.
    REQUIRE(bundle.printers.select_preset_by_name("Workshop Voron", true));
    bundle.printers.get_edited_preset().config.set_key_value("print_host", new ConfigOptionString("192.0.2.61"));

    const auto profiles = multi_device_profiles(bundle, &app_config);
    REQUIRE(profiles.size() == 4);
    CHECK(profile_named(profiles, "No connection") == nullptr);
    CHECK(profile_named(profiles, "Prusa Connect printer") == nullptr);

    const MultiDeviceProfile* physical = profile_named(profiles, "Bench printer");
    REQUIRE(physical != nullptr);
    CHECK(physical->physical);
    CHECK(physical->preset == "Workshop Voron");
    CHECK(physical->address() == "192.0.2.70");

    const MultiDeviceProfile* selected = profile_named(profiles, "Workshop Voron");
    REQUIRE(selected != nullptr);
    CHECK(selected->selected);
    CHECK(selected->address() == "192.0.2.61");

    const MultiDeviceProfile* qidi_04 = profile_named(profiles, "Qidi X-Plus 4 0.4 nozzle - TinMan Codex");
    const MultiDeviceProfile* qidi_06 = profile_named(profiles, "Qidi X-Plus 4 0.6 nozzle - TinMan Codex");
    REQUIRE(qidi_04 != nullptr);
    REQUIRE(qidi_06 != nullptr);
    CHECK(qidi_04->address() == "192.0.2.145");
    CHECK(qidi_04->shared_connection);
    CHECK(qidi_04->model_default); // choosing the model opens the first catalog nozzle
    CHECK_FALSE(qidi_06->model_default);

    // Both Qidi nozzle profiles are one printer, linked to the profile its model opens.
    const auto entries = multi_device_fleet(profiles, {});
    REQUIRE(entries.size() == 3);
    const MultiDeviceEntry* qidi = entry_named(entries, "Qidi X-Plus 4 0.4 nozzle - TinMan Codex");
    REQUIRE(qidi != nullptr);
    CHECK(qidi->host == "192.0.2.145");
    CHECK(entry_named(entries, "Bench printer") != nullptr);
    CHECK(entry_named(entries, "Workshop Voron") != nullptr);
}
