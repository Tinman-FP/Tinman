#ifndef slic3r_CalibStepsDlg_hpp_
#define slic3r_CalibStepsDlg_hpp_

#include <functional>
#include <string>
#include <vector>

#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/window.h>

#include "GUI_Utils.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/TextInput.hpp"

namespace Slic3r { namespace GUI {

class Plater;

// Tinman: a calibration that takes several prints. Each step has its own box, and the window is opened again for the next one.
class CalibStepsDlg : public DPIDialog
{
public:
    CalibStepsDlg(wxWindow* parent, Plater* plater, const wxString& title);
    void on_dpi_changed(const wxRect& suggested_rect) override;

protected:
    struct Field
    {
        wxString    label;
        wxString    tip;
        const char* characters; // the ones that can be typed
    };

    wxStaticText*           add_text(wxSizer* to, const wxString& text);
    wxSizer*                add_step(const wxString& title);
    Button*                 add_button(wxSizer* to, const wxString& label, std::function<void()> action);
    // The fields below each other, with their labels aligned.
    std::vector<TextInput*> add_fields(wxSizer* to, const std::vector<Field>& fields);
    TextInput*              add_input(wxSizer* to, const wxString& value, int width, const char* characters);
    void                    add_bottom_row(const std::string& guide_key);
    // Changes a text from add_text() and fits the window to it.
    void                    change_text(wxStaticText* label, const wxString& text);
    void                    warn(const wxString& text);

    Plater* m_plater;
};

wxString number_text(double value, int precision = -1);
bool     read_number(const TextInput& input, double& value);

}} // namespace Slic3r::GUI

#endif
