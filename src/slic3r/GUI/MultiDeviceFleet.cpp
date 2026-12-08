#include "MultiDeviceFleet.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TinManMachineProfileContract.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/trim.hpp>

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Slic3r {
namespace GUI {

namespace {

std::string string_option(const DynamicPrintConfig& config, const char* key)
{
    const auto* option = config.option<ConfigOptionString>(key);
    return option ? option->value : std::string();
}

// print_host, else print_host_webui.
std::string address_of(const DynamicPrintConfig& config)
{
    const std::string host = string_option(config, "print_host");
    return host.empty() ? string_option(config, "print_host_webui") : host;
}

const ConfigOptionEnum<PrintHostType>* host_type(const DynamicPrintConfig& config)
{
    return config.option<ConfigOptionEnum<PrintHostType>>("host_type");
}

// The address of a cloud service names the service, which many printers share, not a printer.
bool is_cloud_host(const DynamicPrintConfig& config)
{
    const auto* type = host_type(config);
    return type && (type->value == htPrusaConnect || type->value == htSimplyPrint || type->value == htObico ||
                    type->value == ht3DPrinterOS);
}

DynamicPrintConfig connection_options(const DynamicPrintConfig& config)
{
    DynamicPrintConfig connection;
    for (const std::string& key : PhysicalPrinter::printer_options())
        if (const ConfigOption* option = config.option(key))
            connection.set_key_value(key, option->clone());
    if (const ConfigOption* model = config.option("printer_model"))
        connection.set_key_value("printer_model", model->clone());
    return connection;
}

std::string profile_key(const MultiDeviceProfile& profile)
{
    std::string key = multi_device_host_key(profile.address());
    // Repetier Server drives several printers from one host; printhost_port names the profile's one.
    const auto*       type    = host_type(profile.connection);
    const std::string printer = string_option(profile.connection, "printhost_port");
    if (!key.empty() && type && type->value == htRepetier && !printer.empty())
        key += "/" + printer;
    return key;
}

bool owns_before(const MultiDeviceProfile* lhs, const MultiDeviceProfile* rhs)
{
    const auto rank = [](const MultiDeviceProfile& profile) {
        return std::make_tuple(!profile.physical, !profile.selected, profile.shared_connection, !profile.model_default);
    };
    return rank(*lhs) != rank(*rhs) ? rank(*lhs) < rank(*rhs) : lhs->name < rhs->name;
}

void add_url(std::vector<std::string>& urls, std::string url)
{
    boost::algorithm::trim(url);
    if (!url.empty() && std::find(urls.begin(), urls.end(), url) == urls.end())
        urls.push_back(std::move(url));
}

} // namespace

std::string MultiDeviceProfile::address() const { return address_of(connection); }

std::string multi_device_host_key(const std::string& address)
{
    std::string host = boost::algorithm::trim_copy(address);
    if (const size_t scheme = host.find("://"); scheme != std::string::npos)
        host.erase(0, scheme + 3);
    if (const size_t path = host.find_first_of("/?#"); path != std::string::npos)
        host.erase(path);
    if (const size_t userinfo = host.rfind('@'); userinfo != std::string::npos)
        host.erase(0, userinfo + 1);

    if (!host.empty() && host.front() == '[') {
        const size_t end = host.find(']');
        host             = host.substr(1, end == std::string::npos ? std::string::npos : end - 1);
    } else if (std::count(host.begin(), host.end(), ':') == 1) {
        host.erase(host.find(':')); // a port; more than one colon is a bare IPv6 address
    }

    boost::algorithm::to_lower(host);
    while (!host.empty() && host.back() == '.')
        host.pop_back();
    return host;
}

std::vector<MultiDeviceProfile> multi_device_profiles(const PresetBundle& bundle, const AppConfig* app_config)
{
    std::vector<MultiDeviceProfile> profiles;
    const auto add = [&profiles](MultiDeviceProfile&& profile) {
        if (!profile.address().empty() && !is_cloud_host(profile.connection))
            profiles.push_back(std::move(profile));
    };

    const std::string selected_physical = bundle.physical_printers.get_selected_printer_name();
    for (const PhysicalPrinter& printer : bundle.physical_printers) {
        MultiDeviceProfile profile;
        profile.name     = printer.name;
        profile.physical = true;
        profile.selected = !selected_physical.empty() && printer.name == selected_physical;
        if (profile.selected)
            profile.preset = bundle.physical_printers.get_selected_printer_preset_name();
        else if (!printer.preset_names.empty())
            profile.preset = *printer.preset_names.begin();
        profile.connection = connection_options(printer.config);
        add(std::move(profile));
    }

    const std::string selected_preset = bundle.printers.get_selected_preset_name();
    for (const Preset& preset : bundle.printers) {
        if (preset.is_default)
            continue;
        const bool selected = preset.name == selected_preset;
        // The edited copy of the selected preset holds the connection the app uses, overlay included.
        const DynamicPrintConfig& config = selected ? bundle.printers.get_edited_preset().config : preset.config;
        const std::string         model  = string_option(config, "printer_model");
        // What selecting the preset would restore (tinmanx_restore_selected_printer_connection).
        const bool overlay = app_config != nullptr && !selected && tinmanx_runtime_connection_machine(preset.name, model);
        const std::string own_address = address_of(config);
        if (own_address.empty() && !overlay)
            continue;

        MultiDeviceProfile profile;
        profile.name = profile.preset = preset.name;
        profile.selected              = selected;
        profile.physical              = !string_option(config, "tinman_physical_printer_id").empty();
        profile.connection            = connection_options(config);
        if (overlay) {
            tinmanx_restore_machine_connection(*app_config, preset.name, profile.connection);
            profile.shared_connection = profile.address() != own_address;
            profile.model_default =
                preset.name == tinmanx_model_pick_machine_preset_name(app_config, model.empty() ? preset.name : model, {}, {});
        }
        add(std::move(profile));
    }
    return profiles;
}

std::vector<MultiDeviceEntry> multi_device_fleet(const std::vector<MultiDeviceProfile>& profiles,
                                                 const std::vector<MultiDeviceMachine>& machines)
{
    std::map<std::string, std::vector<const MultiDeviceProfile*>> by_host;
    for (const MultiDeviceProfile& profile : profiles)
        if (std::string key = profile_key(profile); !key.empty())
            by_host[key].push_back(&profile);

    std::vector<MultiDeviceEntry>   entries;
    std::map<std::string, size_t>   entry_of_host;
    for (auto& [key, group] : by_host) {
        std::sort(group.begin(), group.end(), owns_before);
        MultiDeviceEntry entry;
        entry.id = entry.host = key;
        entry.name            = group.front()->name;
        entry.profile         = *group.front();
        for (const MultiDeviceProfile* profile : group) {
            add_url(entry.urls, string_option(profile->connection, "print_host"));
            add_url(entry.urls, string_option(profile->connection, "print_host_webui"));
        }
        entry_of_host.emplace(key, entries.size());
        entries.push_back(std::move(entry));
    }

    // Picked machines first, so that one of them is the machine linked to a shared host.
    std::vector<const MultiDeviceMachine*> ordered;
    for (const MultiDeviceMachine& machine : machines)
        ordered.push_back(&machine);
    std::sort(ordered.begin(), ordered.end(), [](const MultiDeviceMachine* lhs, const MultiDeviceMachine* rhs) {
        return lhs->picked != rhs->picked ? lhs->picked : lhs->dev_id < rhs->dev_id;
    });

    for (const MultiDeviceMachine* machine : ordered) {
        const std::string key = multi_device_host_key(machine->dev_ip);
        if (auto it = key.empty() ? entry_of_host.end() : entry_of_host.find(key); it != entry_of_host.end()) {
            MultiDeviceEntry& entry = entries[it->second];
            if (entry.dev_id.empty()) {
                entry.dev_id = machine->dev_id;
                add_url(entry.urls, machine->dev_ip);
            }
            continue;
        }
        if (!machine->picked)
            continue;
        MultiDeviceEntry entry;
        entry.id     = key.empty() ? machine->dev_id : key;
        entry.host   = key;
        entry.name   = machine->dev_name;
        entry.dev_id = machine->dev_id;
        add_url(entry.urls, machine->dev_ip);
        if (!key.empty())
            entry_of_host.emplace(key, entries.size());
        entries.push_back(std::move(entry));
    }

    std::sort(entries.begin(), entries.end(), [](const MultiDeviceEntry& lhs, const MultiDeviceEntry& rhs) {
        return std::tie(lhs.name, lhs.id) < std::tie(rhs.name, rhs.id);
    });
    return entries;
}

} // namespace GUI
} // namespace Slic3r
