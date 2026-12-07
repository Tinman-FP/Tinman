#ifndef slic3r_MultiDeviceFleet_hpp_
#define slic3r_MultiDeviceFleet_hpp_

// The printers that the Multi-device page lists. Kept free of wxWidgets and of DeviceManager so that
// the merge rules can be unit-tested: the page converts its MachineObjects into MultiDeviceMachine.

#include "libslic3r/PrintConfig.hpp"

#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class AppConfig;
class PresetBundle;

namespace GUI {

// A printer profile with a network address: a physical printer, or a printer preset whose own
// settings or Tinman's per-model connection overlay (tinman_machine_connections) give it one.
struct MultiDeviceProfile
{
    std::string        name;   // shown in the list: the physical printer's or the printer preset's name
    std::string        preset; // printer preset the profile prints with
    DynamicPrintConfig connection; // printer_model and the connection options in effect for the profile
    bool physical{false};          // a physical printer, or a machine profile owned by one
    bool selected{false};          // the selected physical printer or printer preset
    bool shared_connection{false}; // the address comes from the per-model connection overlay
    bool model_default{false};     // the preset that choosing its machine model opens

    // print_host, else print_host_webui.
    std::string address() const;
};

// A printer that DeviceManager knows: a Bambu printer, or one that a printer agent added.
struct MultiDeviceMachine
{
    std::string dev_id;
    std::string dev_name;
    std::string dev_ip;
    bool        picked{false}; // chosen with "Edit Printers" (app config section "multi_devices")
};

// One row of the Multi-device page, one per printer.
struct MultiDeviceEntry
{
    std::string                       id;     // the host key, or the dev_id of a machine without an address
    std::string                       host;   // host key, empty for a machine without an address
    std::string                       name;   // owner profile's name, else the machine's name
    std::string                       dev_id; // linked DeviceManager machine, empty for a profile-only printer
    std::optional<MultiDeviceProfile> profile; // owner profile
    std::vector<std::string>          urls;    // base URLs for status queries, the owner profile's first
};

// The printer an address names: the host without scheme, credentials, port or path, in lower case,
// with an IPv4 address in its canonical dotted form. Hostnames are not resolved, so a printer reached
// by name and by IP address gives two keys.
std::string multi_device_host_key(const std::string& address);

// Every profile in the bundle with an address. Printer presets of a TinMan catalog machine get the
// address that selecting them would restore from app_config's connection overlay. Cloud services
// (Prusa Connect, SimplyPrint, Obico, 3DPrinterOS) are not printers and are left out.
std::vector<MultiDeviceProfile> multi_device_profiles(const PresetBundle& bundle, const AppConfig* app_config);

// One entry per printer, keyed by host. Profiles that share a host become one entry owned by, in turn,
// a physical printer, the selected profile, a profile that saves the address itself rather than taking
// it from the overlay, the profile its machine model opens, and then the first name. A machine on an
// entry's host is linked to it, a picked machine on a new host gets its own entry, and other machines
// are left out. Entries are sorted by name.
std::vector<MultiDeviceEntry> multi_device_fleet(const std::vector<MultiDeviceProfile>& profiles,
                                                 const std::vector<MultiDeviceMachine>& machines);

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_MultiDeviceFleet_hpp_
