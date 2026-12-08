#include "TinmanUpdateCheck.hpp"

#include <optional>
#include <regex>
#include <string>
#include <tuple>
#include <utility>

#include <nlohmann/json.hpp>

namespace Slic3r {

namespace {

using json = nlohmann::json;

std::string string_field(const json& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool bool_field(const json& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_boolean() && it->get<bool>();
}

} // namespace

bool TinmanVersion::operator<(const TinmanVersion& rhs) const
{
    return std::tie(year, month, day, final_release, preview) <
           std::tie(rhs.year, rhs.month, rhs.day, rhs.final_release, rhs.preview);
}

std::optional<TinmanVersion> parse_tinman_version(const std::string& tag)
{
    static const std::regex pattern(R"(v?(\d{4})\.(\d{1,2})\.(\d{1,2})(?:-(?:[a-z]+-)*preview\.(\d{1,6}))?)",
                                    std::regex::ECMAScript | std::regex::icase);
    std::smatch match;
    if (!std::regex_match(tag, match, pattern))
        return std::nullopt;

    TinmanVersion version;
    version.year          = std::stoi(match[1].str());
    version.month         = std::stoi(match[2].str());
    version.day           = std::stoi(match[3].str());
    version.final_release = !match[4].matched;
    version.preview       = match[4].matched ? std::stoi(match[4].str()) : 0;
    if (version.month < 1 || version.month > 12 || version.day < 1 || version.day > 31)
        return std::nullopt;
    return version;
}

std::optional<TinmanRelease> newest_tinman_release(const std::string& releases_json, const std::string& current_tag,
                                                   bool include_prereleases)
{
    const std::optional<TinmanVersion> current = parse_tinman_version(current_tag);
    if (!current)
        return std::nullopt;
    const json releases = json::parse(releases_json, nullptr, /*allow_exceptions=*/false);
    if (!releases.is_array())
        return std::nullopt;

    std::optional<TinmanRelease> newest;
    TinmanVersion                newest_version = *current;
    for (const json& release : releases) {
        if (!release.is_object() || bool_field(release, "draft") || (!include_prereleases && bool_field(release, "prerelease")))
            continue;
        std::string                        tag     = string_field(release, "tag_name");
        const std::optional<TinmanVersion> version = parse_tinman_version(tag);
        if (!version || !(newest_version < *version))
            continue;
        newest_version = *version;
        // The dialog opens this link in the browser, so only a GitHub page is taken from the reply.
        std::string url = string_field(release, "html_url");
        if (url.rfind("https://github.com/", 0) != 0)
            url = TINMAN_RELEASES_PAGE_URL;
        newest = TinmanRelease{std::move(tag), string_field(release, "name"), string_field(release, "body"), std::move(url)};
    }
    return newest;
}

} // namespace Slic3r
