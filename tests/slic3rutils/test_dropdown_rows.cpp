#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/Widgets/DropDown.hpp"

#include <string>
#include <vector>
#include <wx/gdicmn.h>

TEST_CASE("A list row is under the pointer only inside the list", "[DropDown][Regression]")
{
    const wxSize client(200, 150); // five rows of 30 shown

    // Inside: the row under the point, counting the rows scrolled past.
    CHECK(dropdown_row_at({10, 0}, client, 0, 30, 20) == 0);
    CHECK(dropdown_row_at({10, 149}, client, 0, 30, 20) == 4);
    CHECK(dropdown_row_at({10, 45}, client, -90, 30, 20) == 4);

    // The 2026-11-17 report: a stray click with the printer list open chose a printer. On macOS the
    // open list sees the pointer outside itself, and its row followed the pointer's height alone.
    CHECK(dropdown_row_at({-5, 45}, client, 0, 30, 20) == -1);
    CHECK(dropdown_row_at({200, 45}, client, 0, 30, 20) == -1);
    // Just above the list, where the division rounded to row 0, and just below it.
    CHECK(dropdown_row_at({10, -5}, client, 0, 30, 20) == -1);
    CHECK(dropdown_row_at({10, 150}, client, 0, 30, 20) == -1);
    // Below the last row of a short list, and before the rows are measured.
    CHECK(dropdown_row_at({10, 100}, client, 0, 30, 3) == -1);
    CHECK(dropdown_row_at({10, 10}, client, 0, 0, 3) == -1);
}

namespace {

DropDown::Item item(const wxString &text, const wxString &group = {}, int style = 0)
{
    DropDown::Item it;
    it.text        = text;
    it.group_key   = group;
    it.group_label = group;
    it.style       = style;
    return it;
}

DropDown::Item heading(const wxString &text) { return item(text, {}, DD_ITEM_STYLE_SPLIT_ITEM); }

// The rows as text: "# heading", "> group" and an item's own text.
std::vector<std::string> rows_of(const std::vector<DropDown::Item> &items, const wxString &query)
{
    std::vector<std::string> out;
    for (const DropDownFilterRow &row : dropdown_filter_rows(items, query)) {
        const DropDown::Item &it = items[row.item];
        out.push_back(row.kind == DropDownFilterRow::Heading ? "# " + it.text.ToStdString() :
                      row.kind == DropDownFilterRow::Group   ? "> " + it.group_label.ToStdString() :
                                                               it.text.ToStdString());
    }
    return out;
}

using Rows = std::vector<std::string>;

} // namespace

TEST_CASE("A typed search keeps the items that hold every word, in any order and case", "[DropDown]")
{
    const std::vector<DropDown::Item> items{item("Generic PLA"), item("PLA TUNED r3"), item("PETG Tuned r7"),
                                            item("tuned pla candidate"), item("Fiberlogy PCTG TUNED r7 INDX")};

    CHECK(rows_of(items, "pla") == Rows{"Generic PLA", "PLA TUNED r3", "tuned pla candidate"});
    CHECK(rows_of(items, "tuned PLA") == Rows{"PLA TUNED r3", "tuned pla candidate"});
    CHECK(rows_of(items, "  r7   tuned ") == Rows{"PETG Tuned r7", "Fiberlogy PCTG TUNED r7 INDX"});
    // A word inside another word still matches, as in PrusaSlicer's search.
    CHECK(rows_of(items, "andid") == Rows{"tuned pla candidate"});
    CHECK(rows_of(items, "abs").empty());
}

TEST_CASE("A typed search keeps a heading only above a match", "[DropDown]")
{
    const std::vector<DropDown::Item> items{heading("User presets"),        item("PLA TUNED r3"), item("PETG CANDIDATE"),
                                            heading("System presets"),      item("Generic PLA"),  item("Generic ABS"),
                                            heading("Unsupported presets"), item("Generic PLA @Other", {}, DD_ITEM_STYLE_DISABLED)};

    CHECK(rows_of(items, "candidate") == Rows{"# User presets", "PETG CANDIDATE"});
    CHECK(rows_of(items, "abs") == Rows{"# System presets", "Generic ABS"});
    // An item that can't be chosen is still listed, dimmed, under its heading.
    CHECK(rows_of(items, "pla") ==
          Rows{"# User presets", "PLA TUNED r3", "# System presets", "Generic PLA", "# Unsupported presets", "Generic PLA @Other"});
    // A heading's own text doesn't match.
    CHECK(rows_of(items, "system").empty());
}

TEST_CASE("A typed search lists a group's matches under its label", "[DropDown]")
{
    // System filaments come in vendor groups, side lists when unfiltered, whose items need not be next to each other.
    const std::vector<DropDown::Item> items{heading("System presets"), item("Bambu PLA Basic", "Bambu"), item("eSUN PLA+", "eSUN"),
                                            item("Bambu PETG HF", "Bambu"), item("Generic PLA")};

    CHECK(rows_of(items, "pla") == Rows{"# System presets", "> Bambu", "Bambu PLA Basic", "> eSUN", "eSUN PLA+", "Generic PLA"});
    CHECK(rows_of(items, "bambu") == Rows{"# System presets", "> Bambu", "Bambu PLA Basic", "Bambu PETG HF"});
    // A group is listed where its first item is, even when only a later item matches.
    const auto petg = dropdown_filter_rows(items, "petg");
    REQUIRE(petg.size() == 3);
    CHECK(petg[1].kind == DropDownFilterRow::Group);
    CHECK(petg[1].item == 3);
    CHECK(petg[2].kind == DropDownFilterRow::Item);
    CHECK(petg[2].item == 3);
}

TEST_CASE("A typed search finds the list's commands by their text", "[DropDown]")
{
    // The preset lists end with entries such as "Add/Remove filament", which open a wizard. Unfiltered they sit
    // below the last heading's presets, and a search that finds one keeps that heading above it.
    const std::vector<DropDown::Item> items{heading("User presets"), item("PLA TUNED r3"), heading("System presets"),
                                            item("Generic PLA"), item("--Add/Remove filament --")};

    CHECK(rows_of(items, "tuned") == Rows{"# User presets", "PLA TUNED r3"});
    CHECK(rows_of(items, "add") == Rows{"# System presets", "--Add/Remove filament --"});
}
