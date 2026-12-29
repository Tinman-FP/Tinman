#include "HoleSizeDlg.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>

#include <wx/defs.h>
#include <wx/event.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/window.h>

#include "CalibStepsDlg.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/TextInput.hpp"
#include "format.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/HoleCompensation.hpp"
#include "libslic3r/HoleSizeTest.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r { namespace GUI {

static const char* const hole_size_section = "hole_size_test";

static std::string selected_printer_and_filament()
{
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    return bundle->printers.get_selected_preset_name() + " | " + bundle->filaments.get_selected_preset_name();
}

// The corrections of the filament open for editing, or nothing if its text is not a table.
static std::optional<HoleCorrections> filament_corrections(std::string* error = nullptr)
{
    const auto* text = wxGetApp().preset_bundle->filaments.get_edited_preset().config.option<ConfigOptionStrings>("filament_hole_corrections");
    return parse_hole_corrections(text == nullptr || text->empty() ? std::string() : text->get_at(0), error);
}

static wxString corrections_text(const HoleCorrections& corrections)
{
    wxString text;
    for (const HoleCorrection& entry : corrections)
        text += (text.empty() ? "" : ",  ") + format_wxstr("%1%:%2%%3%", number_text(entry.diameter), entry.correction > 0. ? "+" : "", number_text(entry.correction, 2));
    return text;
}

static wxString present_corrections_text()
{
    const std::optional<HoleCorrections> present = filament_corrections();
    return !present || present->empty() ? _L("The filament has no hole corrections yet.") :
                                          format_wxstr(_L("The plate prints with the filament's present corrections (mm):  %1%"), corrections_text(*present));
}

static wxString hole_test_issue_text(HoleTestIssue issue, double diameter)
{
    const wxString size = number_text(diameter);
    switch (issue) {
    case HoleTestIssue::NoReadings: return _L("Enter the measured diameters of at least two sizes.");
    case HoleTestIssue::Unlikely: return format_wxstr(_L("%1% mm: the reading is too far off to be this hole's."), size);
    case HoleTestIssue::CorrectionTooBig: return format_wxstr(_L("%1% mm: the correction would be over %2% mm. Look for another cause first, such as the flow ratio."), size, number_text(max_hole_correction));
    case HoleTestIssue::RowsDiffer: return format_wxstr(_L("%1% mm: rows A and B differ by more than %2% mm. Measure both again."), size, number_text(hole_test_noise));
    case HoleTestIssue::Uneven: return format_wxstr(_L("%1% mm: its correction is out of line with the sizes next to it. Measure it again."), size);
    }
    return {};
}

HoleSizeDlg::HoleSizeDlg(wxWindow* parent, Plater* plater) : CalibStepsDlg(parent, plater, _L("Adaptive hole compensation")), m_key(selected_printer_and_filament())
{
    if (std::optional<HoleSizeTest> stored = hole_size_test_from_json(wxGetApp().app_config->get(hole_size_section, m_key))) {
        m_test    = std::move(*stored);
        m_printed = true;
    }

    add_text(GetSizer(), _L("Round holes usually print too small, and small ones by more than large ones. This test measures by how much and gives the filament a correction for each size."));

    auto* print = add_step(_L("1. Print the hole plate"));
    add_text(print, _L("Do the dimensional accuracy test first and save the filament's shrinkage. Print the plate with the process you use for parts: its walls, layer height, polyholes and X-Y hole compensation all change how large holes print."));
    m_present = add_text(print, present_corrections_text());
    add_button(print, _L("Print the hole plate"), [this]() { on_print(); });

    auto* readings = add_step(_L("2. Enter the diameters you measure (mm)"));
    add_text(readings, _L("Let the plate cool for 30 minutes. Measure sizes up to 6 mm with pin gauges or drill shanks, because caliper jaws read small holes too small. Leave out what you can't measure: it keeps the correction it has. Row A is the front one."));
    auto* grid = new wxFlexGridSizer(int(hole_test_diameters.size()), FromDIP(4), FromDIP(4));
    for (size_t row = 0; row < hole_test_rows; ++row)
        for (size_t size = 0; size < hole_test_diameters.size(); ++size) {
            // The label is the first item of the input's own sizer: that is how assistants name the input.
            auto* cell = new wxBoxSizer(wxVERTICAL);
            cell->Add(new wxStaticText(this, wxID_ANY, format_wxstr(_L("%1%: %2% mm"), row == 0 ? "A" : "B", number_text(hole_test_diameters[size]))), 0, wxLEFT, FromDIP(2));
            const std::optional<double>& reading = m_test.readings[size][row];
            TextInput*                   input   = add_input(cell, reading ? number_text(*reading) : wxString(), 60, "0123456789.");
            input->GetTextCtrl()->Bind(wxEVT_TEXT, [this, size, row, input](wxCommandEvent& event) {
                double value = 0.;
                if (read_number(*input, value))
                    m_test.readings[size][row] = value;
                else
                    m_test.readings[size][row].reset();
                show_review();
                event.Skip();
            });
            grid->Add(cell);
        }
    readings->Add(grid, 0, wxALL, FromDIP(4));
    m_review = add_text(readings, wxEmptyString);
    m_save   = add_button(readings, _L("Save to filament"), [this]() { on_save(); });

    auto* check = add_step(_L("3. Print the plate again"));
    add_text(check, format_wxstr(_L("After you save, the plate prints with the corrections. If every size is then within %1% mm, you are done. If not, enter the new diameters and save again: Tinman adds what is still missing to the corrections."), number_text(hole_test_tolerance)));

    add_bottom_row("adaptive_hole_calib");
    show_review();
    wxGetApp().UpdateDlgDarkUI(this);
    CenterOnParent();
}

HoleSizeDlg::~HoleSizeDlg()
{
    if (m_printed)
        wxGetApp().app_config->set(hole_size_section, m_key, hole_size_test_to_json(m_test));
}

void HoleSizeDlg::show_review()
{
    m_save->Enable(m_printed);
    if (!m_printed)
        return change_text(m_review, _L("Print the plate first, then open this window again and enter what you measure."));

    const HoleTestReview review = review_hole_size_test(m_test);
    wxString             text;
    if (!review.corrections.empty()) {
        text = format_wxstr(_L("Corrections (mm):  %1%"), corrections_text(review.corrections));
        if (review.largest_error <= hole_test_tolerance)
            text += "\n" + format_wxstr(_L("Every measured size is within %1% mm."), number_text(hole_test_tolerance));
    }
    for (const auto& [issue, diameter] : review.issues)
        text += (text.empty() ? "" : "\n") + hole_test_issue_text(issue, diameter);
    change_text(m_review, text);
}

void HoleSizeDlg::on_print()
{
    std::string                          error;
    const std::optional<HoleCorrections> present = filament_corrections(&error);
    if (!present)
        return warn(from_u8(error));
    const HoleCorrections measured = review_hole_size_test(m_test).corrections;
    if (m_printed && !measured.empty() && !(measured == *present) &&
        MessageDialog(this, _L("The diameters you entered are not saved to the filament. Print the plate again without them?"), GetTitle(), wxICON_QUESTION | wxYES_NO | wxNO_DEFAULT).ShowModal() != wxID_YES)
        return;
    if (!m_plater->calib_hole_size())
        return;
    // The new project may have dropped unsaved changes of the filament.
    m_test    = {filament_corrections().value_or(HoleCorrections()), {}};
    m_printed = true;
    EndModal(wxID_OK);
}

void HoleSizeDlg::on_save()
{
    const HoleTestReview review = review_hole_size_test(m_test);
    wxString             text;
    for (const auto& [issue, diameter] : review.issues)
        text += hole_test_issue_text(issue, diameter) + "\n\n";
    if (review.has_error())
        return warn(text.Trim());
    if (!text.empty() && MessageDialog(this, text + _L("Save these corrections anyway?"), GetTitle(), wxICON_QUESTION | wxYES_NO | wxNO_DEFAULT).ShowModal() != wxID_YES)
        return;

    PresetBundle* bundle = wxGetApp().preset_bundle;
    bundle->filaments.get_edited_preset().config.set_key_value("filament_hole_corrections", new ConfigOptionStrings{hole_corrections_to_string(review.corrections)});
    Tab* tab = wxGetApp().get_tab(Preset::TYPE_FILAMENT);
    tab->update_dirty();
    tab->reload_config();
    if (!tab->save_preset())
        return;
    // Saving under another name selects it: its test is this one.
    m_key = selected_printer_and_filament();
    change_text(m_present, present_corrections_text());
    text  = format_wxstr(_L("Saved to %1%. Now print the plate again."), from_u8(bundle->filaments.get_selected_preset_name()));
    if (!bundle->prints.get_edited_preset().config.opt_bool("adaptive_hole_compensation"))
        text += "\n" + _L("The process has Adaptive hole compensation turned off. The plate prints with it, but your parts don't until you turn it on.");
    change_text(m_review, text);
}

}} // namespace Slic3r::GUI
