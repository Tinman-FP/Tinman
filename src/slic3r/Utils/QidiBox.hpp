#pragma once

#include <iosfwd>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

// The upload's extended_info key carrying the commands that save a QIDI job's Box slots before it starts.
inline constexpr char QIDI_BOX_SCRIPT_KEY[] = "qidi_box_script";

// The QIDI Box, read through Moonraker. A job names tools, not slots: PRINT_START's EXTRUDER=<n> and each
// T<n> load the slot the printer's saved variable value_t<n> names ('slot2' is Box 1, position C). QIDI
// Studio writes those variables before each print; Upload and Print does the same for Qidi printers.
//
// The owner's Plus 4 can also pick the slot itself (2026-12-17): a PRINT_START with MATERIAL=<type> loads, as tool 0,
// a loaded slot whose filament on the printer's screen is of that type, from its _CODEX_BOX_MATERIALS macro's table.
// Tinman then shows that slot and leaves value_t0 to the printer, so the two never disagree.

// QIDI's filament list (config/officiall_filas_list.cfg on the printer). The Box's saved variables name
// materials and colours by their number in it.
struct QidiFilamentList
{
    std::map<int, std::string> colors; // [colordict]: number -> "#RRGGBB"
    std::map<int, std::string> names;  // [filaN] filament, e.g. "PLA Matte"
    std::map<int, std::string> types;  // [filaN] type, e.g. "PLA"
};
QidiFilamentList parse_qidi_filament_list(const std::string& content);

// One Box slot, as the printer reports it.
struct QidiBoxSlot
{
    int         index           = 0;     // The firmware's slot<index>
    bool        has_filament    = false; // From the slot's runout sensor, else its saved state
    int         filament_number = 0;     // [filaN] in the filament list; 0 when the firmware names the material itself
    int         vendor          = 0;     // 1 for QIDI
    std::string name;                    // The material's name: the list's filament name, the firmware's type, or "PLA"
    std::string type;                    // The material type to match filaments against: the list's type, else the name
    std::string color;                   // As reported: "#RRGGBB", "RRGGBB" or "RRGGBBAA"
    int         saved_state     = 0;     // The saved slot<index>: 0 when empty
    std::string printer_type;            // The type the printer's material table gives the slot; empty if none
};

struct QidiBoxState
{
    bool                     reported   = false; // The printer has Box variables (box_count), so it has had a Box
    int                      box_count  = 0;
    bool                     enable_box = true; // False only when the printer has enable_box = 0
    std::vector<QidiBoxSlot> slots;             // Four per Box
    std::map<int, int>       tool_slots;        // value_t<tool> -> slot, for each tool naming a slot of these Boxes
    int                      last_load_slot   = -1;    // The slot the printer loaded last, or -1
    bool                     matches_material = false; // The printer picks tool 0's slot from PRINT_START's MATERIAL=
};

// The Moonraker objects query that reads the Box: its saved variables, its controller, each slot's runout sensor and
// the printer's material table, if it has one (Klipper leaves out the objects a printer doesn't have).
std::string qidi_box_query_path();
// Reads a reply to qidi_box_query_path(). False with `error` set when the reply isn't one.
bool parse_qidi_box_status(const std::string& reply, const QidiFilamentList& list, QidiBoxState& state, std::string& error);

// The slot's name on the printer's screen: "1A" for slot 0 to "4D" for slot 15.
std::string qidi_slot_label(int slot);
// A slot colour as "#RRGGBB", or empty when it isn't one.
std::string qidi_display_color(const std::string& color);
// Upper case, with spaces, '_' and '/' as '-': "pla matte" -> "PLA-MATTE".
std::string qidi_canonical_type(const std::string& type);
// The material family a type belongs to, keeping reinforced variants apart: "PAKV" -> "PA", "PA12-CF" -> "PA-CF".
std::string qidi_material_family(const std::string& type);

// The slot a printer that matches by material loads for MATERIAL=`material`, as its PRINT_START picks it: of the first
// Box's loaded slots whose type in its table is `material` (case aside), the one it loaded last, else the first.
// -1 when none is, and the printer refuses the print.
int qidi_printer_material_slot(const QidiBoxState& box, const std::string& material);

// What a job's G-code asks of the Box. Comments don't count, so the config block's copy of the start G-code is skipped.
struct QidiGcodeStart
{
    std::vector<int> tools;           // The tools it loads, in order and once each: the first PRINT_START's EXTRUDER=,
                                      // then each T<n> command
    std::string      material;        // The first PRINT_START's MATERIAL=, empty without one
    int              first_tool = -1; // Its first T<n> command, or -1
};
QidiGcodeStart read_qidi_gcode_start(std::istream& gcode);
// The same, read from the G-code file at `path`; empty when the file can't be read.
QidiGcodeStart read_qidi_gcode_start_file(const std::string& path);
// The tools of read_qidi_gcode_start().
std::vector<int> read_qidi_gcode_tools(std::istream& gcode);

// A tool a job loads, and the material of the filament it carries (empty when not known).
struct QidiToolFilament
{
    int         tool = 0;
    std::string type;
    std::string color; // "#RRGGBB"
};
// The slot each tool loads by default, in the order given, or -1 when no loaded slot holds its material. A tool keeps
// the slot it loads now if that slot holds its material; else it gets a loaded slot of the same type, then of the
// same family, with the closest colour, preferring a slot no earlier tool took. A tool of unknown material keeps its
// slot if that slot is loaded.
std::vector<int> default_qidi_tool_slots(const QidiBoxState& box, const std::vector<QidiToolFilament>& tools);

// The Klipper command that makes `tool` load `slot`. SAVE_VARIABLE reads VALUE as a Python literal, so the slot name
// keeps its own quotes.
std::string qidi_tool_slot_command(int tool, int slot);
// The commands that make each (tool, slot) pair load its slot, after turning the Box on. With `external`, only turns
// the Box off, so the print uses the external spool.
std::string build_qidi_box_script(const std::vector<std::pair<int, int>>& tool_slots, bool external);

} // namespace Slic3r
