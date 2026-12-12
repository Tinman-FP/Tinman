#include <catch2/catch_test_macros.hpp>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/StarredSettings.hpp"

#include <cstddef>
#include <string>
#include <vector>

using namespace Slic3r;

using Keys = std::vector<std::string>;

TEST_CASE("Starred settings lists parse and serialize", "[StarredSettings]")
{
    CHECK(StarredSettings::parse("").empty());
    CHECK(StarredSettings::parse("layer_height") == Keys{"layer_height"});
    CHECK(StarredSettings::parse("wall_loops;layer_height;sparse_infill_density") == Keys{"wall_loops", "layer_height", "sparse_infill_density"});

    SECTION("serialize is the inverse of parse")
    {
        const Keys keys{"wall_loops", "layer_height", "nozzle_temperature"};
        CHECK(StarredSettings::serialize(keys) == "wall_loops;layer_height;nozzle_temperature");
        CHECK(StarredSettings::parse(StarredSettings::serialize(keys)) == keys);
        CHECK(StarredSettings::serialize({}).empty());
    }

    SECTION("empty entries, entries that are not option keys and repeats are dropped")
    {
        CHECK(StarredSettings::parse(";;wall_loops;;") == Keys{"wall_loops"});
        CHECK(StarredSettings::parse("wall_loops; layer_height;nozzle_temperature#0;a=b;sparse_infill_density") ==
              Keys{"wall_loops", "sparse_infill_density"});
        CHECK(StarredSettings::parse("wall_loops;layer_height;wall_loops") == Keys{"wall_loops", "layer_height"});
    }
}

TEST_CASE("Starring toggles a key and keeps the order of the others", "[StarredSettings]")
{
    Keys keys;
    CHECK(StarredSettings::toggle(keys, "wall_loops"));
    CHECK(StarredSettings::toggle(keys, "layer_height"));
    CHECK(StarredSettings::toggle(keys, "sparse_infill_density"));
    CHECK(keys == Keys{"wall_loops", "layer_height", "sparse_infill_density"});
    CHECK(StarredSettings::contains(keys, "layer_height"));

    CHECK_FALSE(StarredSettings::toggle(keys, "layer_height"));
    CHECK(keys == Keys{"wall_loops", "sparse_infill_density"});
    CHECK_FALSE(StarredSettings::contains(keys, "layer_height"));

    // Starring it again puts it last: the list keeps the order the keys were starred in.
    CHECK(StarredSettings::toggle(keys, "layer_height"));
    CHECK(keys == Keys{"wall_loops", "sparse_infill_density", "layer_height"});
}

TEST_CASE("The Starred page shows the starred keys a tab has, in page order", "[StarredSettings]")
{
    const Keys available{"layer_height", "line_width", "wall_loops", "sparse_infill_density", "enable_support"};

    // Page order, not starring order.
    CHECK(StarredSettings::select({"enable_support", "layer_height"}, available) == std::vector<size_t>{0, 4});
    // Unknown or removed keys, and keys of another tab, are ignored.
    CHECK(StarredSettings::select({"no_such_option", "nozzle_temperature", "wall_loops"}, available) == std::vector<size_t>{2});
    CHECK(StarredSettings::select({}, available).empty());
    CHECK(StarredSettings::select({"wall_loops"}, {}).empty());
    // A key on two lines is shown once, at its first line.
    CHECK(StarredSettings::select({"wall_loops"}, {"wall_loops", "layer_height", "wall_loops"}) == std::vector<size_t>{0});
}

TEST_CASE("Starred settings live in the app config, one list per tab", "[StarredSettings][AppConfig]")
{
    AppConfig config;
    CHECK(StarredSettings::load(config, "process").empty());

    StarredSettings::save(config, "process", {"wall_loops", "layer_height"});
    StarredSettings::save(config, "filament", {"nozzle_temperature"});
    CHECK(config.get("starred_settings", "process") == "wall_loops;layer_height");
    CHECK(StarredSettings::load(config, "process") == Keys{"wall_loops", "layer_height"});
    CHECK(StarredSettings::load(config, "filament") == Keys{"nozzle_temperature"});
    CHECK(StarredSettings::load(config, "machine").empty());
    // Nothing in the app section, where the other preferences are.
    CHECK_FALSE(config.has("app", "process"));

    // A hand-edited list loads without its malformed entries.
    config.set("starred_settings", "machine", "retraction_length;;bad key;retraction_length");
    CHECK(StarredSettings::load(config, "machine") == Keys{"retraction_length"});

    // Unstarring the last key removes the list.
    StarredSettings::save(config, "filament", {});
    CHECK_FALSE(config.has("starred_settings", "filament"));
    CHECK(StarredSettings::load(config, "filament").empty());
}
