#include "slic3r/GUI/Search.hpp"
#include "slic3r/GUI/SettingsIndex.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <set>
#include <string>
#include <tuple>
#include <vector>
#include <wx/string.h>

using namespace Slic3r;

namespace {
// The process Speed page's "Overhang speed" group: the "Bridge" row packs bridge_speed and
// internal_bridge_speed, whose own labels are only "External" and "Internal".
struct SpeedPageSearch
{
    DynamicPrintConfig      config;
    Search::OptionsSearcher searcher;

    explicit SpeedPageSearch(bool row_labels)
    {
        searcher.set_printer_technology(ptFFF);
        for (const char* key : {"bridge_speed", "internal_bridge_speed", "enable_overhang_speed"}) {
            config.set_key_value(key, print_config_def.get(key)->create_default_option());
            searcher.index().add_key(std::string(key) + "#0", Preset::TYPE_PRINT, "Overhang speed", "Speed");
        }
        if (row_labels) {
            const wxString external = Search::compose_display_label("Bridge", "External", true);
            const wxString internal = Search::compose_display_label("Bridge", "Internal", true);
            searcher.index().set_line_label("bridge_speed#0", Preset::TYPE_PRINT, external, external);
            searcher.index().set_line_label("internal_bridge_speed#0", Preset::TYPE_PRINT, internal, internal);
            searcher.index().set_line_label("enable_overhang_speed#0", Preset::TYPE_PRINT, "Slow down for overhangs",
                                            "Slow down for overhangs");
        }
        searcher.init({{&config, Preset::TYPE_PRINT, comDevelop}});
    }

    // (option key, displayed label, score) of every result, in result order.
    std::vector<std::tuple<std::string, std::string, int>> search(const std::string& query)
    {
        searcher.search(query, true);
        std::vector<std::tuple<std::string, std::string, int>> out;
        for (size_t i = 0; i < searcher.size(); ++i)
            out.emplace_back(searcher.get_option(i).opt_key(), searcher[i].label, searcher[i].outScore);
        return out;
    }

    std::set<std::string> keys(const std::string& query)
    {
        std::set<std::string> out;
        for (const auto& result : search(query))
            out.insert(std::get<0>(result));
        return out;
    }
};
} // namespace

TEST_CASE("Settings search matches the label of a row that packs several settings", "[Search]")
{
    SpeedPageSearch with_rows(true);
    CHECK(with_rows.keys("bridge speed") == std::set<std::string>{"bridge_speed#0", "internal_bridge_speed#0"});
    for (const auto& result : with_rows.search("bridge speed"))
        CHECK(std::get<1>(result).find("Bridge") != std::string::npos);

    // Without the row label there is no "bridge" to match.
    SpeedPageSearch without_rows(false);
    CHECK(without_rows.keys("bridge speed").empty());
}

TEST_CASE("Settings search keeps results that matched before row labels", "[Search]")
{
    SpeedPageSearch with_rows(true);
    SpeedPageSearch without_rows(false);
    for (const char* query : {"external", "internal", "overhang speed", "speed", "slow down"}) {
        CAPTURE(query);
        const auto before = without_rows.search(query);
        CHECK_FALSE(before.empty());
        CHECK(with_rows.search(query) == before);
    }
}
