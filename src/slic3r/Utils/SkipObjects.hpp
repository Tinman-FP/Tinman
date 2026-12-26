#pragma once

#include <string>
#include <vector>

#include "libslic3r/Point.hpp"

// Skipping one object of a running print on a Klipper printer, for the Device tab's Skip Object window.
//
// A job names its objects with EXCLUDE_OBJECT_DEFINE when "Exclude objects" is on in its process. Klipper then lists
// them in its exclude_object status, and EXCLUDE_OBJECT NAME=<name> leaves one out for the rest of the print.

namespace Slic3r {

class DynamicPrintConfig;

struct PrintedObject
{
    std::string name;    // As the printer reports it, in capitals
    Pointfs     outline; // On the plate, in mm; empty if the job gave none
    bool        skipped  = false;
    bool        printing = false; // The one being printed now
};

// A printer's running job and its objects.
struct ObjectsPrint
{
    bool                       supported = false; // The printer's Klipper has exclude_object set up
    bool                       running   = false; // Printing or paused
    std::string                filename;
    double                     duration = 0.; // Seconds since the job started
    std::vector<PrintedObject> objects;
};

// Whether Tinman can ask the selected printer: it runs Klipper, and is reached through Moonraker, which also answers
// under the OctoPrint host type. Creality's and Elegoo's own hosts don't take the command.
bool can_skip_objects(const DynamicPrintConfig& printer_config);

// The Moonraker query for the running job's objects.
std::string printed_objects_query_path();
// Reads a reply to printed_objects_query_path(). False with `error` set when it isn't one.
bool parse_printed_objects(const std::string& reply, ObjectsPrint& print, std::string& error);

// Whether an object can still be skipped. A choice is made from an earlier read, so it is checked against a new one just
// before it is sent: a job that has started since can have an object of the same name.
enum class SkipObjectCheck { Ok, NotRunning, OtherJob, NotFound, AlreadySkipped, LastObject, UnusableName };
SkipObjectCheck check_skip_object(const ObjectsPrint& seen, const ObjectsPrint& now, const std::string& name);

// The command that skips the object; empty for a name that would not reach Klipper as one word.
std::string skip_object_script(const std::string& name);

// The name without the "_id_3_copy_0" Tinman adds to tell instances apart.
std::string printed_object_label(const std::string& name);

// The object at a point on the plate, the smallest if several are; -1 if none.
int printed_object_at(const std::vector<PrintedObject>& objects, const Vec2d& point);

} // namespace Slic3r
