#include "CalibStepsDlg.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <wx/colour.h>
#include <wx/defs.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/utils.h>
#include <wx/valtext.h>
#include <wx/window.h>

#include "GUI.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/LabeledStaticBox.hpp"
#include "Widgets/TextInput.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/TuningGuide.hpp"

namespace Slic3r { namespace GUI {

static constexpr int text_width = 560;

wxString number_text(double value, int precision) { return from_u8(float_to_string_decimal_point(value, precision)); }

bool read_number(const TextInput& input, double& value) { return input.GetTextCtrl()->GetValue().ToCDouble(&value); }

CalibStepsDlg::CalibStepsDlg(wxWindow* parent, Plater* plater, const wxString& title)
    : DPIDialog(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE), m_plater(plater)
{
    SetBackgroundColour(*wxWHITE);
    SetForegroundColour(wxColour("#363636"));
    SetFont(Label::Body_14);
    SetSizer(new wxBoxSizer(wxVERTICAL));
}

wxStaticText* CalibStepsDlg::add_text(wxSizer* to, const wxString& text)
{
    auto* label = new wxStaticText(this, wxID_ANY, text);
    label->Wrap(FromDIP(text_width));
    to->Add(label, 0, wxALL, FromDIP(4));
    return label;
}

wxSizer* CalibStepsDlg::add_step(const wxString& title)
{
    auto* box = new wxStaticBoxSizer(new LabeledStaticBox(this, title), wxVERTICAL);
    GetSizer()->Add(box, 0, wxTOP | wxRIGHT | wxLEFT | wxEXPAND, FromDIP(10));
    return box;
}

Button* CalibStepsDlg::add_button(wxSizer* to, const wxString& label, std::function<void()> action)
{
    auto* button = new Button(this, label);
    button->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    button->Bind(wxEVT_BUTTON, [action = std::move(action)](wxCommandEvent&) { action(); });
    to->Add(button, 0, wxALL, FromDIP(4));
    return button;
}

TextInput* CalibStepsDlg::add_input(wxSizer* to, const wxString& value, int width, const char* characters)
{
    auto*           input = new TextInput(this, value, "", "", wxDefaultPosition, FromDIP(wxSize(width, -1)), wxTE_PROCESS_ENTER);
    wxTextValidator validator(wxFILTER_INCLUDE_CHAR_LIST);
    validator.SetCharIncludes(characters);
    input->GetTextCtrl()->SetValidator(validator);
    to->Add(input, 0, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(2));
    return input;
}

std::vector<TextInput*> CalibStepsDlg::add_fields(wxSizer* to, const std::vector<Field>& fields)
{
    wxSize label_size;
    for (const Field& field : fields)
        label_size.IncTo(GetTextExtent(field.label));
    label_size = wxSize(label_size.x + FromDIP(10), -1);

    std::vector<TextInput*> inputs;
    inputs.reserve(fields.size());
    for (const Field& field : fields) {
        // The label is the first item of the input's own row: that is how assistants name the input.
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(new wxStaticText(this, wxID_ANY, field.label, wxDefaultPosition, label_size, wxALIGN_LEFT), 0, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(2));
        inputs.push_back(add_input(row, wxEmptyString, 200, field.characters));
        inputs.back()->SetToolTip(field.tip);
        to->Add(row, 0, wxLEFT, FromDIP(3));
    }
    return inputs;
}

void CalibStepsDlg::add_bottom_row(const std::string& guide_key)
{
    auto*          bottom   = new wxBoxSizer(wxHORIZONTAL);
    auto*          wiki_btn = new Button(this, "", "toolbar_wiki", 0, 15);
    const wxString wiki_url = from_u8(tuning_guide_url(guide_key));
    wiki_btn->SetToolTip(_L("Wiki Guide") + "\n" + wiki_url);
    wiki_btn->SetStyle(ButtonStyle::Confirm, ButtonType::Circle);
    wiki_btn->SetCanFocus(false);
    wiki_btn->Bind(wxEVT_LEFT_DOWN, [wiki_url](wxMouseEvent&) { wxLaunchDefaultBrowser(wiki_url); });
    bottom->Add(wiki_btn, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(10));
    bottom->AddStretchSpacer();
    auto* buttons = new DialogButtons(this, {"Close"});
    buttons->GetButtonFromIndex(0)->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });
    bottom->Add(buttons, 0, wxEXPAND);
    GetSizer()->Add(bottom, 0, wxEXPAND);
}

void CalibStepsDlg::change_text(wxStaticText* label, const wxString& text)
{
    label->SetLabel(text);
    // wxStaticText ignores a second Wrap() at the same width, even for a new text.
    label->Wrap(-1);
    label->Wrap(FromDIP(text_width));
    Layout();
    Fit();
}

void CalibStepsDlg::warn(const wxString& text) { MessageDialog(this, text, GetTitle(), wxICON_WARNING | wxOK).ShowModal(); }

void CalibStepsDlg::on_dpi_changed(const wxRect& /*suggested_rect*/)
{
    Refresh();
    Fit();
}

}} // namespace Slic3r::GUI
