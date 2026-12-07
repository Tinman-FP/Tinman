#ifndef slic3r_TinmanUpdateCheck_hpp_
#define slic3r_TinmanUpdateCheck_hpp_

// Help > Check for Updates and the startup check compare Tinman's own GitHub
// releases with the running build. The request and the dialog live in GUI_App;
// reading the reply is here so it can be unit tested without the network.

#include <optional>
#include <string>

namespace Slic3r {

// Tinman's public releases, read through GitHub's REST API without signing in.
inline constexpr const char* TINMAN_RELEASES_API_URL = "https://api.github.com/repos/Tinman-FP/Tinman/releases";
inline constexpr const char* TINMAN_RELEASES_PAGE_URL = "https://github.com/Tinman-FP/Tinman/releases";

// A Tinman version read from a release tag or from TINMANX1_REVISION:
// "v2026.10.22-preview.6", "v2026.10.22-general-preview.6" or "v2026.12.01".
struct TinmanVersion
{
    int  year{0};
    int  month{0};
    int  day{0};
    // A tag without a preview part is a final release. It comes after every preview of its date.
    bool final_release{false};
    int  preview{0};

    bool operator<(const TinmanVersion& rhs) const;
};

// Accepts an optional "v", a YYYY.MM.DD date, then either nothing or "-preview.N", where "preview" may
// carry a channel prefix ("general-preview"). The channel is ignored, so "v2026.10.22-preview.6" and
// "v2026.10.22-general-preview.6" are the same version. Anything else gives nullopt.
std::optional<TinmanVersion> parse_tinman_version(const std::string& tag);

struct TinmanRelease
{
    std::string tag;
    std::string name;
    std::string notes;
    std::string url;
};

// Picks, from the body of GitHub's "list releases" reply, the highest release above current_tag.
// Drafts and tags parse_tinman_version() can't read are skipped, and so are releases GitHub marks as
// pre-releases unless include_prereleases is set. Returns nullopt when nothing is newer, when
// current_tag can't be read, or when the body isn't a JSON array.
std::optional<TinmanRelease> newest_tinman_release(const std::string& releases_json, const std::string& current_tag,
                                                   bool include_prereleases);

} // namespace Slic3r

#endif // slic3r_TinmanUpdateCheck_hpp_
