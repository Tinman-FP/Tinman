#include "BinaryGCode.hpp"

#include "../Exception.hpp"
#include "../Utils.hpp"

#include <LibBGCode/binarize/binarize.hpp>
#include <LibBGCode/core/core.hpp>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ios>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

bool is_binary_gcode_path(const std::string &path) { return boost::iends_with(path, ".bgcode"); }

namespace {

using namespace std::literals;
using bgcode::core::EResult;
using bgcode::core::EThumbnailFormat;

// The printer metadata block, in PrusaSlicer's order: its key, then where Tinman writes the value, from the
// config block or from a comment outside it. The firmware reads the print time, the filament types and amounts,
// the extruder colours and the tool changes.
struct PrinterKey
{
    std::string_view key;
    std::string_view tinman_key;
    bool             from_config;
};
constexpr PrinterKey printer_keys[] = {
    {"printer_model"sv, "printer_model"sv, true},
    {"filament_type"sv, "filament_type"sv, true},
    {"nozzle_diameter"sv, "nozzle_diameter"sv, true},
    {"brim_width"sv, "brim_width"sv, true},
    {"fill_density"sv, "sparse_infill_density"sv, true},
    {"layer_height"sv, "layer_height"sv, true},
    {"temperature"sv, "nozzle_temperature"sv, true},
    {"support_material"sv, "enable_support"sv, true},
    {"max_layer_z"sv, "max_layer_z"sv, false},
    {"extruder_colour"sv, "extruder_colour"sv, true},
    {"filament used [mm]"sv, "filament used [mm]"sv, false},
    {"filament used [cm3]"sv, "filament used [cm3]"sv, false},
    {"filament used [g]"sv, "filament used [g]"sv, false},
    {"filament cost"sv, "filament cost"sv, false},
    {"estimated printing time (normal mode)"sv, "estimated printing time (normal mode)"sv, false},
    {"estimated printing time (silent mode)"sv, "estimated printing time (silent mode)"sv, false},
    {"total filament used for wipe tower [g]"sv, "total filament used for wipe tower [g]"sv, false},
    {"total toolchanges"sv, "total toolchanges"sv, false},
    {"objects_info"sv, "objects_info"sv, false},
};

// The print metadata block, in PrusaSlicer's order.
constexpr std::string_view print_keys[] = {
    "total toolchanges"sv, "filament used [mm]"sv, "filament used [cm3]"sv, "filament used [g]"sv, "filament cost"sv,
    "total filament used [g]"sv, "total filament cost"sv, "total filament used for wipe tower [g]"sv,
    "estimated printing time (normal mode)"sv, "estimated printing time (silent mode)"sv,
    "estimated first layer printing time (normal mode)"sv, "estimated first layer printing time (silent mode)"sv};

// A filament_type line after the config block holds the names on the printer (each filament's "Name on printer"),
// and goes into the printer metadata in place of the block's material types.
constexpr std::string_view printer_names_key = "filament_type"sv;

// Whether Tinman writes the key as a "; key = value" comment outside the config block, as PrusaSlicer does.
bool is_stat_key(std::string_view key)
{
    return key == printer_names_key || std::find(std::begin(print_keys), std::end(print_keys), key) != std::end(print_keys) ||
           std::any_of(std::begin(printer_keys), std::end(printer_keys),
                       [key](const PrinterKey &k) { return ! k.from_config && k.tinman_key == key; });
}

struct ThumbnailMarker
{
    std::string_view begin;
    std::string_view end;
    EThumbnailFormat format;
};
constexpr ThumbnailMarker thumbnail_markers[] = {
    {"thumbnail begin "sv, "thumbnail end"sv, EThumbnailFormat::PNG},
    {"thumbnail_JPG begin "sv, "thumbnail_JPG end"sv, EThumbnailFormat::JPG},
    {"thumbnail_QOI begin "sv, "thumbnail_QOI end"sv, EThumbnailFormat::QOI},
};

std::string_view trim(std::string_view s)
{
    const size_t first = s.find_first_not_of(" \t\r");
    if (first == std::string_view::npos)
        return {};
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

// The text of a comment line, without the ';' and the spaces around it; nullopt for any other line.
std::optional<std::string_view> comment_text(std::string_view line)
{
    line = trim(line);
    if (line.empty() || line.front() != ';')
        return std::nullopt;
    return trim(line.substr(1));
}

bool split_key_value(std::string_view text, std::string_view &key, std::string_view &value)
{
    const size_t eq = text.find('=');
    if (eq == std::string_view::npos)
        return false;
    key   = trim(text.substr(0, eq));
    value = trim(text.substr(eq + 1));
    return ! key.empty();
}

[[noreturn]] void fail(const std::string &what) { throw ExportError("Binary G-code: " + what); }

void check(EResult res, const char *step)
{
    if (res != EResult::Success)
        fail(std::string(step) + ": " + std::string(bgcode::core::translate_result(res)));
}

// Reads the G-code text line by line, without the line ends.
template<typename Fn> void for_each_line(const std::string &path, Fn &&fn)
{
    boost::nowide::ifstream in(path, std::ios::binary);
    if (! in)
        fail("cannot open " + path);
    std::string line;
    for (size_t n = 0; std::getline(in, line); ++ n) {
        if (! line.empty() && line.back() == '\r')
            line.pop_back();
        fn(n, line);
    }
    if (in.bad())
        fail("cannot read " + path);
}

// The metadata, the thumbnails and the config block, and which lines they came from.
struct Parsed
{
    bgcode::binarize::BinaryData       data;
    std::map<std::string, std::string> config;
    std::map<std::string, std::string> stats;
    std::vector<bool>                  claimed;
};

Parsed parse(const std::string &src_path)
{
    Parsed                                  parsed;
    bool                                    in_config          = false;
    bool                                    in_thumbnail_block = false;
    const ThumbnailMarker                  *thumbnail          = nullptr;
    size_t                                  thumbnail_size     = 0;
    std::string                             thumbnail_base64;
    std::vector<bgcode::binarize::ThumbnailBlock> &thumbnails = parsed.data.thumbnails;

    for_each_line(src_path, [&](size_t n, const std::string &line) {
        parsed.claimed.push_back(false);
        const std::optional<std::string_view> text = comment_text(line);
        if (! text)
            return;
        auto claim = [&parsed, n]() { parsed.claimed[n] = true; };
        std::string_view key, value;
        if (in_config) {
            claim();
            if (*text == "CONFIG_BLOCK_END"sv)
                in_config = false;
            else if (split_key_value(*text, key, value)) {
                parsed.data.slicer_metadata.raw_data.emplace_back(std::string(key), std::string(value));
                parsed.config.emplace(key, value);
            }
            return;
        }
        if (thumbnail != nullptr) {
            claim();
            if (*text != thumbnail->end) {
                thumbnail_base64 += *text;
                return;
            }
            if (thumbnail_base64.size() != thumbnail_size)
                fail("a thumbnail's size does not match its header");
            std::vector<std::byte> &bytes = thumbnails.back().data;
            bytes.resize(boost::beast::detail::base64::decoded_size(thumbnail_base64.size()));
            bytes.resize(boost::beast::detail::base64::decode(bytes.data(), thumbnail_base64.data(), thumbnail_base64.size()).first);
            thumbnail = nullptr;
            return;
        }
        if (*text == "CONFIG_BLOCK_START"sv) {
            claim();
            in_config = true;
            return;
        }
        if (*text == "THUMBNAIL_BLOCK_START"sv || *text == "THUMBNAIL_BLOCK_END"sv) {
            claim();
            in_thumbnail_block = *text == "THUMBNAIL_BLOCK_START"sv;
            return;
        }
        for (const ThumbnailMarker &marker : thumbnail_markers)
            if (boost::starts_with(*text, marker.begin)) {
                // "<width>x<height> <base64 size>"
                unsigned width = 0, height = 0;
                size_t   size  = 0;
                if (std::sscanf(std::string(text->substr(marker.begin.size())).c_str(), "%ux%u %zu", &width, &height, &size) != 3 ||
                    width == 0 || height == 0 || width > 0xFFFF || height > 0xFFFF || size == 0)
                    fail("a thumbnail header is malformed");
                claim();
                bgcode::binarize::ThumbnailBlock &block = thumbnails.emplace_back();
                block.params.format = uint16_t(marker.format);
                block.params.width  = uint16_t(width);
                block.params.height = uint16_t(height);
                thumbnail           = &marker;
                thumbnail_size      = size;
                thumbnail_base64.clear();
                return;
            }
        if (in_thumbnail_block && text->empty()) {
            claim();
            return;
        }
        if (split_key_value(*text, key, value) && is_stat_key(key)) {
            claim();
            // The first wins: Tinman repeats the print time at the top of the file.
            parsed.stats.emplace(key, value);
        }
    });
    if (in_config || thumbnail != nullptr)
        fail("the G-code ends inside its config block or a thumbnail");
    return parsed;
}

void fill_metadata(Parsed &parsed)
{
    bgcode::binarize::BinaryData &data = parsed.data;
    data.file_metadata.raw_data.emplace_back("Producer", header_slic3r_generated());
    auto value_of = [&parsed](std::string_view key, bool from_config) -> const std::string * {
        const std::map<std::string, std::string> &from = from_config ? parsed.config : parsed.stats;
        auto it = from.find(std::string(key));
        return it == from.end() || it->second.empty() ? nullptr : &it->second;
    };
    for (const PrinterKey &k : printer_keys) {
        const std::string *value = k.tinman_key == printer_names_key ? value_of(k.tinman_key, false) : nullptr;
        if (value == nullptr)
            value = value_of(k.tinman_key, k.from_config);
        if (value != nullptr)
            data.printer_metadata.raw_data.emplace_back(std::string(k.key), *value);
    }
    for (std::string_view key : print_keys)
        if (const std::string *value = value_of(key, false))
            data.print_metadata.raw_data.emplace_back(std::string(key), *value);
}

} // namespace

void convert_to_binary_gcode(const std::string &src_path, const std::string &dst_path)
{
    Parsed parsed = parse(src_path);
    fill_metadata(parsed);

    bgcode::binarize::Binarizer binarizer;
    binarizer.set_enabled(true);
    binarizer.get_binary_data() = std::move(parsed.data);

    // PrusaSlicer's settings.
    bgcode::binarize::BinarizerConfig config;
    config.compression.file_metadata    = bgcode::core::ECompressionType::None;
    config.compression.printer_metadata = bgcode::core::ECompressionType::None;
    config.compression.print_metadata   = bgcode::core::ECompressionType::Deflate;
    config.compression.slicer_metadata  = bgcode::core::ECompressionType::Deflate;
    config.compression.gcode            = bgcode::core::ECompressionType::Heatshrink_12_4;
    config.gcode_encoding               = bgcode::core::EGCodeEncodingType::MeatPackComments;
    config.metadata_encoding            = bgcode::core::EMetadataEncodingType::INI;
    config.checksum                     = bgcode::core::EChecksumType::CRC32;

    FILE *file = boost::nowide::fopen(dst_path.c_str(), "wb");
    if (file == nullptr)
        fail("cannot create " + dst_path);
    try {
        check(binarizer.initialize(*file, config), "writing the header");
        for_each_line(src_path, [&](size_t n, const std::string &line) {
            if (n >= parsed.claimed.size() || ! parsed.claimed[n])
                check(binarizer.append_gcode(line + "\n"), "writing the G-code");
        });
        check(binarizer.finalize(), "finishing the file");
        if (std::fclose(file) != 0) {
            file = nullptr;
            fail("cannot write " + dst_path);
        }
    } catch (...) {
        if (file != nullptr)
            std::fclose(file);
        boost::system::error_code ec;
        boost::filesystem::remove(dst_path, ec);
        throw;
    }
}

} // namespace Slic3r
