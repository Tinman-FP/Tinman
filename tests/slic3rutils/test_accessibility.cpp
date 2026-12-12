#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "slic3r/GUI/Accessibility.hpp"

#include <string>
#include <wx/string.h>

using namespace Slic3r::GUI;

TEST_CASE("A widget is named by its label, or by its tooltip's first line when the label is empty", "[Accessibility]")
{
    CHECK(accessible_label("Print plate", "Sends the plate to the printer").utf8_string() == "Print plate");
    // Icon-only buttons: the tooltip's first line, which is its title; the rest stays the help text.
    CHECK(accessible_label("", "Arrange all objects\nShift+A arranges the selection").utf8_string() == "Arrange all objects");
    CHECK(accessible_label("  ", "  Auto orient  ").utf8_string() == "Auto orient");
    // A label laid out on two lines is read on one.
    CHECK(accessible_label("Upload\nand print", "").utf8_string() == "Upload and print");
    CHECK(accessible_label("", "").empty());
}

TEST_CASE("Roles map to the macOS accessibility role and subrole names", "[Accessibility]")
{
    struct Expected
    {
        AccessibleRole role;
        std::string    ax_role;
        std::string    ax_subrole;
    };
    // The values of AppKit's NSAccessibility*Role and *Subrole constants.
    const Expected expected = GENERATE(Expected{AccessibleRole::None, "", ""},
                                       Expected{AccessibleRole::Button, "AXButton", ""},
                                       Expected{AccessibleRole::CheckBox, "AXCheckBox", ""},
                                       Expected{AccessibleRole::Switch, "AXCheckBox", "AXSwitch"},
                                       Expected{AccessibleRole::RadioButton, "AXRadioButton", ""},
                                       Expected{AccessibleRole::PopUpButton, "AXPopUpButton", ""},
                                       Expected{AccessibleRole::TabGroup, "AXTabGroup", ""},
                                       Expected{AccessibleRole::Tab, "AXRadioButton", "AXTabButton"});
    const AccessibleRoleNames names = accessible_role_names(expected.role);
    CAPTURE(expected.ax_role, expected.ax_subrole);
    CHECK(names.role == expected.ax_role);
    CHECK(names.subrole == expected.ax_subrole);
}
