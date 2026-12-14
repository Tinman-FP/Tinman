#pragma once

#include <string>

namespace Slic3r {

// Tinman: binary G-code (.bgcode), the compressed format Prusa's firmware reads. The same G-code in a few
// times fewer bytes, so it uploads to PrusaLink that much faster. A file name ending in .bgcode means binary.
bool is_binary_gcode_path(const std::string &path);

// Writes the finished G-code at src_path, as Tinman exports it, to dst_path as binary G-code, the way
// PrusaSlicer writes it. The thumbnails, the config block and the "; key = value" metadata Prusa's firmware,
// PrusaLink and Prusa Connect read go into their own blocks; every other line, comments included, stays in
// the G-code, in order. Throws Slic3r::ExportError, leaving no file at dst_path.
void convert_to_binary_gcode(const std::string &src_path, const std::string &dst_path);

} // namespace Slic3r
