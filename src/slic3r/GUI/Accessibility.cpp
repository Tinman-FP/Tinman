#include "Accessibility.hpp"

#include <wx/string.h>

namespace Slic3r::GUI {

AccessibleRoleNames accessible_role_names(AccessibleRole role)
{
    switch (role) {
    case AccessibleRole::None: break;
    case AccessibleRole::Button: return {"AXButton", ""};
    case AccessibleRole::CheckBox: return {"AXCheckBox", ""};
    case AccessibleRole::Switch: return {"AXCheckBox", "AXSwitch"};
    case AccessibleRole::RadioButton: return {"AXRadioButton", ""};
    case AccessibleRole::PopUpButton: return {"AXPopUpButton", ""};
    case AccessibleRole::TabGroup: return {"AXTabGroup", ""};
    case AccessibleRole::Tab: return {"AXRadioButton", "AXTabButton"};
    }
    return {"", ""};
}

wxString accessible_label(const wxString& label, const wxString& tooltip)
{
    wxString name = label;
    name.Replace("\n", " ");
    name.Trim(true).Trim(false);
    if (name.empty()) {
        name = tooltip.BeforeFirst('\n');
        name.Trim(true).Trim(false);
    }
    return name;
}

} // namespace Slic3r::GUI
