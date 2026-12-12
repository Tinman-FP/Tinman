#pragma once

// Accessibility for the widgets Orca draws itself (Widgets/), so that VoiceOver and UI automation can
// find and use them. macOS sees such a widget as an anonymous view, and a bitmap toggle button as an
// unnamed toggle button; wxWidgets' wxAccessible is Windows-only. The widgets register themselves when
// created, so their uses need no code of their own. Only macOS is implemented: elsewhere the calls do
// nothing.

#include <functional>
#include <wx/string.h>

class wxWindow;

namespace Slic3r::GUI {

enum class AccessibleRole { None, Button, CheckBox, Switch, RadioButton, PopUpButton, TabGroup, Tab };

struct Accessible
{
    AccessibleRole            role = AccessibleRole::None; // None: not an element, as a plain wxWindow
    std::function<void()>     press;   // what a click does; without it the element has no press action
    std::function<bool()>     checked; // the state of a checkable role
    std::function<wxString()> value;   // the text a pop-up button shows, which is then not its title
};

// The macOS accessibility role and subrole names (NSAccessibility*Role) of a role; "" for none.
struct AccessibleRoleNames
{
    const char* role;
    const char* subrole;
};
AccessibleRoleNames accessible_role_names(AccessibleRole role);

// The name read out for a widget: its label on one line, or the first line of its tooltip when the label
// is empty, as on an icon-only button.
wxString accessible_label(const wxString& label, const wxString& tooltip);

#ifdef __APPLE__
// Makes a window Orca draws an accessibility element with the given role. Its label is its title, as on
// a native button; an element without one, such as an icon-only button, is described by its tooltip's
// first line. Title, description, value, enabled state and press action are read from the window and the
// callbacks whenever a client asks, so later label, tooltip, value and enable changes need no call. A
// press runs after the request returns, like a click, and only while the window is enabled. A native
// control (a bitmap toggle button) only gets the role: AppKit keeps its value and press, and only
// set_accessible_label() names it.
void set_accessible(wxWindow* window, Accessible accessible);

// Describes a window whose name is a separate text, such as a checkbox or a pop-up button. Takes
// precedence over the tooltip.
void set_accessible_label(wxWindow* window, const wxString& label);
#else
inline void set_accessible(wxWindow*, Accessible) {}
inline void set_accessible_label(wxWindow*, const wxString&) {}
#endif

} // namespace Slic3r::GUI
