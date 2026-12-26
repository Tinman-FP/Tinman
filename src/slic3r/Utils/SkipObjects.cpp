#include "SkipObjects.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <regex>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace Slic3r {

bool can_skip_objects(const DynamicPrintConfig& printer_config)
{
    const auto* flavor = printer_config.option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    const auto* type   = printer_config.option<ConfigOptionEnum<PrintHostType>>("host_type");
    const auto* host   = printer_config.option<ConfigOptionString>("print_host");
    return flavor != nullptr && flavor->value == gcfKlipper && host != nullptr && !host->value.empty() &&
           (type == nullptr || type->value == htOctoPrint || type->value == htMoonraker);
}

std::string printed_objects_query_path() { return "printer/objects/query?print_stats&exclude_object"; }

bool parse_printed_objects(const std::string& reply, ObjectsPrint& print, std::string& error)
{
    print = {};
    try {
        const auto json   = nlohmann::json::parse(reply);
        const auto status = json.at("result").at("status");
        const auto stats  = status.at("print_stats");
        const auto state  = stats.at("state").get<std::string>();
        print.running     = state == "printing" || state == "paused";
        if (const auto name = stats.find("filename"); name != stats.end() && name->is_string())
            print.filename = name->get<std::string>();
        if (const auto time = stats.find("total_duration"); time != stats.end() && time->is_number())
            print.duration = time->get<double>();

        // Klipper answers {} for a section its configuration doesn't have.
        const auto section = status.find("exclude_object");
        if (section == status.end() || !section->is_object() || !section->contains("objects"))
            return true;
        print.supported    = true;
        const auto skipped = section->value("excluded_objects", nlohmann::json::array());
        const auto current = section->value("current_object", nlohmann::json());
        for (const auto& entry : section->at("objects")) {
            PrintedObject object;
            object.name = entry.at("name").get<std::string>();
            for (const auto& point : entry.value("polygon", nlohmann::json::array()))
                object.outline.emplace_back(point.at(0).get<double>(), point.at(1).get<double>());
            const nlohmann::json name = object.name;
            object.skipped            = std::find(skipped.begin(), skipped.end(), name) != skipped.end();
            object.printing           = !object.skipped && current == name;
            print.objects.push_back(std::move(object));
        }
    } catch (const nlohmann::json::exception& e) {
        print = {};
        error = std::string("Not a print status reply: ") + e.what();
        return false;
    }
    return true;
}

SkipObjectCheck check_skip_object(const ObjectsPrint& seen, const ObjectsPrint& now, const std::string& name)
{
    if (!now.running)
        return SkipObjectCheck::NotRunning;
    // The same file printed again starts its time anew.
    if (now.filename != seen.filename || now.duration < seen.duration)
        return SkipObjectCheck::OtherJob;
    const auto object = std::find_if(now.objects.begin(), now.objects.end(), [&name](const PrintedObject& o) { return o.name == name; });
    if (object == now.objects.end())
        return SkipObjectCheck::NotFound;
    if (object->skipped)
        return SkipObjectCheck::AlreadySkipped;
    // The printer would run the rest of the job without printing anything.
    if (std::count_if(now.objects.begin(), now.objects.end(), [](const PrintedObject& o) { return !o.skipped; }) < 2)
        return SkipObjectCheck::LastObject;
    return skip_object_script(name).empty() ? SkipObjectCheck::UnusableName : SkipObjectCheck::Ok;
}

std::string skip_object_script(const std::string& name)
{
    // Klipper splits its commands at spaces, unquotes them, and ends them at a comment or a checksum. A line break would
    // start another command.
    const bool one_word = !name.empty() && std::none_of(name.begin(), name.end(), [](unsigned char c) {
        return c <= ' ' || c == 0x7f || std::string("\"'\\;#*").find(static_cast<char>(c)) != std::string::npos;
    });
    return one_word ? "EXCLUDE_OBJECT NAME=" + name : std::string();
}

std::string printed_object_label(const std::string& name)
{
    static const std::regex suffix("_id_[0-9]+_copy_[0-9]+$", std::regex::icase);
    const std::string       label = std::regex_replace(name, suffix, "");
    return label.empty() ? name : label;
}

int printed_object_at(const std::vector<PrintedObject>& objects, const Vec2d& point)
{
    int    found = -1;
    double least = 0.;
    for (size_t i = 0; i < objects.size(); ++i) {
        const Pointfs& outline = objects[i].outline;
        bool           inside  = false;
        double         area    = 0.;
        for (size_t a = 0, b = outline.size() - 1; a < outline.size(); b = a++) {
            const Vec2d &p = outline[a], &q = outline[b];
            area += q.x() * p.y() - p.x() * q.y();
            if ((p.y() > point.y()) != (q.y() > point.y()) &&
                point.x() < (q.x() - p.x()) * (point.y() - p.y()) / (q.y() - p.y()) + p.x())
                inside = !inside;
        }
        area = std::abs(area);
        if (inside && (found < 0 || area < least)) {
            found = int(i);
            least = area;
        }
    }
    return found;
}

} // namespace Slic3r
