#pragma once

#include <istream>
#include <string>
#include <vector>

namespace Slic3r {

// One loaded slot of a Creality CFS, as the Creality Hi reports it in Moonraker's `box` printer object.
struct CrealityCfsSlot {
    int         slot_index = 0;
    std::string material_type;
    std::string color;
};

// Parse a /printer/objects/query?box response without querying printer hardware.
// Empty slots, disconnected boxes and unknown material ids are omitted.
bool parse_creality_cfs_response(const std::string& response, std::vector<CrealityCfsSlot>& slots);

// A slot the CrealityPrint send dialog offers for a project filament: a CFS slot or the external spool.
struct CrealityMappingSlot {
    std::string type;
    std::string color; // "#RRGGBB"
    bool        external = false;
};

// The slot a project filament maps to by default: the `named` slot if it is a CFS slot of the
// filament's type, else among the CFS slots of its type the one with the closest colour, else the same
// among external slots if the plate prints with the filament (`used`), else none (-1). Types compare as
// MaterialType::same does, so "petg" and "PETG" match.
// `named` is the slot the job's start G-code loads itself (see read_creality_start_cfs_slot), or -1.
// A printer whose start macro loads that slot still swaps in the mapped one, so a closer colour elsewhere
// sent a job to a spool the owner hadn't meant (2026-12-16 report).
// A printer rarely reports a spool's colour exactly as the filament profile has it, so the closest
// colour, not an equal one, wins. Mapping any filament to the external spool starts the whole job
// from it, so no other filament defaults to the external spool.
// A slot of another material is never a default: falling back to the slot in the filament's position
// sent jobs to a spool of the wrong material, so the send dialog asks for a slot instead (filament sync
// plan, 2026-12-17). The one exception is a printer listing no CFS slot: it starts every job from its
// spool holder, so that is the default. `position` is no longer used and is kept for callers.
int default_creality_mapping_slot(const std::vector<CrealityMappingSlot>& slots, const std::string& type,
                                  const std::string& color, int position, bool used, int named = -1);

// The CFS slot, such as "T1A", that a job's start G-code loads itself: the CFS_SLOT= argument of its
// first START_PRINT command, upper-cased. Empty when that command names none, or there is none.
// Comments don't count, so the start G-code template in the config block is skipped.
std::string read_creality_start_cfs_slot(std::istream& gcode);
// The same, read from the G-code file at `path`; empty when the file can't be read.
std::string read_creality_start_cfs_slot_file(const std::string& path);

} // namespace Slic3r
