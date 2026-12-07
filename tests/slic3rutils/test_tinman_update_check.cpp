#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <optional>
#include <string>

#include "slic3r/Utils/TinmanUpdateCheck.hpp"

using namespace Slic3r;

namespace {

bool newer(const std::string& a, const std::string& b)
{
    const std::optional<TinmanVersion> va = parse_tinman_version(a);
    const std::optional<TinmanVersion> vb = parse_tinman_version(b);
    REQUIRE(va);
    REQUIRE(vb);
    return *vb < *va;
}

// The shape of GitHub's "list releases" reply, cut down to the fields the check reads.
std::string release_json(const std::string& tag, bool prerelease, bool draft = false)
{
    return R"({"tag_name": ")" + tag + R"(", "name": "Release )" + tag + R"(", "body": "Notes for )" + tag +
           R"(", "html_url": "https://github.com/Tinman-FP/Tinman/releases/tag/)" + tag +
           R"(", "draft": )" + (draft ? "true" : "false") + R"(, "prerelease": )" + (prerelease ? "true" : "false") + "}";
}

// Tinman's releases as GitHub listed them on 6 December 2026, newest first.
const std::string PUBLISHED = "[" + release_json("v2026.10.22-preview.6", true) + "," +
                              release_json("v2026.10.19-preview.5", false) + "," +
                              release_json("v2026.10.17-preview.4", false) + "," +
                              release_json("v2026.10.17-preview.3", false) + "," +
                              release_json("v2026.10.17-preview.2", false) + "," +
                              release_json("v2026.09.27-preview.1", false) + "]";

} // namespace

TEST_CASE("Tinman release tags are read as versions", "[TinmanUpdateCheck]")
{
    const std::optional<TinmanVersion> preview = parse_tinman_version("v2026.10.22-preview.6");
    REQUIRE(preview);
    CHECK(preview->year == 2026);
    CHECK(preview->month == 10);
    CHECK(preview->day == 22);
    CHECK_FALSE(preview->final_release);
    CHECK(preview->preview == 6);

    const std::optional<TinmanVersion> final_release = parse_tinman_version("v2026.12.01");
    REQUIRE(final_release);
    CHECK(final_release->final_release);

    // The build's own revision names a channel; a tag without "v" or with a one-digit month also reads.
    CHECK(parse_tinman_version("v2026.10.22-general-preview.6"));
    CHECK(parse_tinman_version("2026.10.22-preview.6"));
    CHECK(parse_tinman_version("v2026.9.27-Preview.1"));
}

TEST_CASE("Tags that are not Tinman versions are not read", "[TinmanUpdateCheck]")
{
    const std::string tag = GENERATE(as<std::string>{}, "", "v2.5.1", "2.6.0-beta", "nightly", "2026.10.22.6",
                                     "v2026.10.22-beta.1", "v2026.10.22-preview", "v2026.10.22-preview.x",
                                     "v2026.10.22-preview.6-hotfix", "v2026.13.01", "v2026.10.00",
                                     " v2026.10.22-preview.6", "v26.10.22-preview.6");
    CAPTURE(tag);
    CHECK_FALSE(parse_tinman_version(tag));
}

TEST_CASE("Tinman versions order by date, then preview number, then final release", "[TinmanUpdateCheck]")
{
    CHECK(newer("v2026.10.22-preview.6", "v2026.10.19-preview.5"));
    CHECK(newer("v2026.10.17-preview.4", "v2026.10.17-preview.3"));
    // Numbers, not text: preview 10 is after preview 9.
    CHECK(newer("v2026.11.30-preview.10", "v2026.11.30-preview.9"));
    // The date comes first, whatever the preview number.
    CHECK(newer("v2026.10.22-preview.1", "v2026.10.19-preview.5"));
    CHECK(newer("v2026.10.17-preview.2", "v2026.09.27-preview.9"));
    CHECK(newer("v2027.01.01-preview.1", "v2026.12.31-preview.9"));
    // A final release comes after the previews of its date and before the next date.
    CHECK(newer("v2026.12.01", "v2026.12.01-preview.9"));
    CHECK(newer("v2026.12.02-preview.1", "v2026.12.01"));

    // The channel name isn't part of the version.
    CHECK_FALSE(newer("v2026.10.22-preview.6", "v2026.10.22-general-preview.6"));
    CHECK_FALSE(newer("v2026.10.22-general-preview.6", "v2026.10.22-preview.6"));
    CHECK_FALSE(newer("v2026.10.19-preview.5", "v2026.10.22-preview.6"));
}

TEST_CASE("The newest release above the running build is offered", "[TinmanUpdateCheck]")
{
    SECTION("an older build is offered preview 6, a pre-release, with its name, notes and page")
    {
        const std::optional<TinmanRelease> release = newest_tinman_release(PUBLISHED, "v2026.10.19-general-preview.5", true);
        REQUIRE(release);
        CHECK(release->tag == "v2026.10.22-preview.6");
        CHECK(release->name == "Release v2026.10.22-preview.6");
        CHECK(release->notes == "Notes for v2026.10.22-preview.6");
        CHECK(release->url == "https://github.com/Tinman-FP/Tinman/releases/tag/v2026.10.22-preview.6");
    }
    SECTION("the same version is not an update")
    {
        CHECK_FALSE(newest_tinman_release(PUBLISHED, "v2026.10.22-general-preview.6", true));
        CHECK_FALSE(newest_tinman_release(PUBLISHED, "v2026.10.22-preview.6", true));
    }
    SECTION("a newer build is not offered an older release")
    {
        CHECK_FALSE(newest_tinman_release(PUBLISHED, "v2026.11.30-general-preview.7", true));
    }
    SECTION("stable only leaves out releases GitHub marks as pre-releases")
    {
        CHECK_FALSE(newest_tinman_release(PUBLISHED, "v2026.10.19-general-preview.5", false));
        const std::optional<TinmanRelease> release = newest_tinman_release(PUBLISHED, "v2026.10.17-general-preview.4", false);
        REQUIRE(release);
        CHECK(release->tag == "v2026.10.19-preview.5");
    }
    SECTION("the highest version wins whatever the order, and drafts and unreadable tags are skipped")
    {
        const std::string releases = "[" + release_json("v2026.11.30-preview.9", true) + "," +
                                     release_json("v2026.12.01-preview.1", true, /*draft=*/true) + "," +
                                     release_json("nightly", true) + "," + release_json("v2026.12.24-beta.1", true) + "," +
                                     release_json("v2026.11.30-preview.10", true) + "," +
                                     release_json("v2026.11.29", false) + "]";
        const std::optional<TinmanRelease> release = newest_tinman_release(releases, "v2026.10.22-general-preview.6", true);
        REQUIRE(release);
        CHECK(release->tag == "v2026.11.30-preview.10");
    }
}

TEST_CASE("A reply the check can't use offers nothing", "[TinmanUpdateCheck]")
{
    const std::string current = "v2026.10.19-general-preview.5";
    CHECK_FALSE(newest_tinman_release("", current, true));
    CHECK_FALSE(newest_tinman_release("not json", current, true));
    CHECK_FALSE(newest_tinman_release("[]", current, true));
    // GitHub's error replies are objects.
    CHECK_FALSE(newest_tinman_release(R"({"message": "API rate limit exceeded"})", current, true));
    CHECK_FALSE(newest_tinman_release(R"([1, "v2026.10.22-preview.6", null, {"tag_name": 7}])", current, true));
    // A build whose revision isn't a Tinman tag is offered nothing.
    CHECK_FALSE(newest_tinman_release(PUBLISHED, "v2.5.1", true));
}

TEST_CASE("Missing fields are empty, and only a GitHub page is opened", "[TinmanUpdateCheck]")
{
    const std::optional<TinmanRelease> release = newest_tinman_release(
        R"([{"tag_name": "v2026.10.22-preview.6", "name": null, "html_url": "https://example.com/tinman.exe"}])",
        "v2026.10.19-general-preview.5", true);
    REQUIRE(release);
    CHECK(release->name.empty());
    CHECK(release->notes.empty());
    CHECK(release->url == TINMAN_RELEASES_PAGE_URL);
}
