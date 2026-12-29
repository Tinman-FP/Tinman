#include "RoundSizeDlg.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/RoundCompensation.hpp"
#include "libslic3r/RoundSizeTest.hpp"

namespace Slic3r { namespace GUI {

namespace {
// What the two tests do not share.
struct ShapeTexts
{
    const char* section;     // of the app's settings
    const char* corrections; // the filament's setting
    const char* enabled;     // the process's setting
    const char* help;
    wxString    title, intro, print, prepare, measure, none, off;
};
} // namespace

static ShapeTexts shape_texts(RoundShape shape)
{
    if (shape == RoundShape::Hole)
        return {"hole_size_test", "filament_hole_corrections", "adaptive_hole_compensation", "adaptive_hole_calib",
                _L("Adaptive hole compensation"),
                _L("Round holes usually print too small, and small ones by more than large ones. This test measures by how much and gives the filament a correction for each size."),
                _L("Print the hole plate"),
                _L("Do the dimensional accuracy test first and save the filament's shrinkage. Print the plate with the process you use for parts: its walls, layer height, polyholes and X-Y hole compensation all change how large holes print."),
                _L("Let the plate cool for 30 minutes. Measure sizes up to 6 mm with pin gauges or drill shanks, because caliper jaws read small holes too small. Leave out what you can't measure: it keeps the correction it has. Row A is the front one."),
                _L("The filament has no hole corrections yet."),
                _L("The process has Adaptive hole compensation turned off. The plate prints with it, but your parts don't until you turn it on.")};
    return {"boss_size_test", "filament_boss_corrections", "adaptive_boss_compensation", "adaptive_boss_calib",
            _L("Adaptive boss compensation"),
            _L("Round bosses, pins and posts usually print too small, and small ones by the most, while straight walls come out right. This test measures by how much and gives the filament a correction for each size."),
            _L("Print the boss plate"),
            _L("Do the dimensional accuracy test and the hole test first. Print the plate with the process you use for parts: its walls, wall order, layer height and X-Y contour compensation all change how large bosses print."),
            _L("Let the plate cool for 30 minutes. Measure each boss from left to right, with the caliper jaws down to its middle. The seam is at the back, and a reading across it is 0.1 to 0.2 mm too large. Leave out what you can't measure: it keeps the correction it has. Row A is the front one."),
            _L("The filament has no boss corrections yet."),
            _L("The process has Adaptive boss compensation turned off. The plate prints with it, but your parts don't until you turn it on.")};
}

static std::string selected_printer_and_filament()
{
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    return bundle->printers.get_selected_preset_name() + " | " + bundle->filaments.get_selected_preset_name();
}

// The corrections of the filament open for editing, or nothing if its text is not a table.
static std::optional<SizeCorrections> filament_corrections(RoundShape shape, std::string* error = nullptr)
{
    const auto* text = wxGetApp().preset_bundle->filaments.get_edited_preset().config.option<ConfigOptionStrings>(shape_texts(shape).corrections);
    return parse_size_corrections(text == nullptr || text->empty() ? std::string() : text->get_at(0), error);
}

static wxString corrections_text(const SizeCorrections& corrections)
{
    wxString text;
    for (const SizeCorrection& entry : corrections)
        text += (text.empty() ? "" : ",  ") + format_wxstr("%1%:%2%%3%", number_text(entry.diameter), entry.correction > 0. ? "+" : "", number_text(entry.correction, 2));
    return text;
}

static wxString present_corrections_text(RoundShape shape)
{
    const std::optional<SizeCorrections> present = filament_corrections(shape);
    return !present || present->empty() ? shape_texts(shape).none :
                                          format_wxstr(_L("The plate prints with the filament's present corrections (mm):  %1%"), corrections_text(*present));
}

static wxString size_test_issue_text(SizeTestIssue issue, double diameter)
{
    const wxString size = number_text(diameter);
    switch (issue) {
    case SizeTestIssue::NoReadings: return _L("Enter the measured diameters of at least two sizes.");
    case SizeTestIssue::Unlikely: return format_wxstr(_L("%1% mm: the reading is too far off to belong to this size."), size);
    case SizeTestIssue::CorrectionTooBig: return format_wxstr(_L("%1% mm: the correction would be over %2% mm. Look for another cause first, such as the flow ratio."), size, number_text(max_size_correction));
    case SizeTestIssue::RowsDiffer: return format_wxstr(_L("%1% mm: rows A and B differ by more than %2% mm. Measure both again."), size, number_text(size_test_noise));
    case SizeTestIssue::Uneven: return format_wxstr(_L("%1% mm: its correction is out of line with the sizes next to it. Measure it again."), size);
    }
    return {};
}

RoundSizeDlg::RoundSizeDlg(wxWindow* parent, Plater* plater, RoundShape shape)
    : CalibStepsDlg(parent, plater, shape_texts(shape).title), m_key(selected_printer_and_filament()), m_test(shape)
{
    const ShapeTexts texts = shape_texts(shape);
    if (std::optional<RoundSizeTest> stored = round_size_test_from_json(wxGetApp().app_config->get(texts.section, m_key), shape)) {
        m_test    = std::move(*stored);
        m_printed = true;
    }

    add_text(GetSizer(), texts.intro);

    auto* print = add_step(format_wxstr("1. %1%", texts.print));
    add_text(print, texts.prepare);
    m_present = add_text(print, present_corrections_text(shape));
    add_button(print, texts.print, [this]() { on_print(); });

    auto* readings = add_step(_L("2. Enter the diameters you measure (mm)"));
    add_text(readings, texts.measure);
    const std::vector<double>& diameters = size_test_diameters(shape);
    auto*                      grid      = new wxFlexGridSizer(int(diameters.size()), FromDIP(4), FromDIP(4));
    for (size_t row = 0; row < size_test_rows; ++row)
        for (size_t size = 0; size < diameters.size(); ++size) {
            // The label is the first item of the input's own sizer: that is how assistants name the input.
            auto* cell = new wxBoxSizer(wxVERTICAL);
            cell->Add(new wxStaticText(this, wxID_ANY, format_wxstr(_L("%1%: %2% mm"), row == 0 ? "A" : "B", number_text(diameters[size]))), 0, wxLEFT, FromDIP(2));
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
    add_text(check, format_wxstr(_L("After you save, the plate prints with the corrections. If every size is then within %1% mm, you are done. If not, enter the new diameters and save again: Tinman adds what is still missing to the corrections."), number_text(size_test_tolerance)));

    add_bottom_row(texts.help);
    show_review();
    wxGetApp().UpdateDlgDarkUI(this);
    CenterOnParent();
}

RoundSizeDlg::~RoundSizeDlg()
{
    if (m_printed)
        wxGetApp().app_config->set(shape_texts(m_test.shape).section, m_key, round_size_test_to_json(m_test));
}

void RoundSizeDlg::show_review()
{
    m_save->Enable(m_printed);
    if (!m_printed)
        return change_text(m_review, _L("Print the plate first, then open this window again and enter what you measure."));

    const SizeTestReview review = review_round_size_test(m_test);
    wxString             text;
    if (!review.corrections.empty()) {
        text = format_wxstr(_L("Corrections (mm):  %1%"), corrections_text(review.corrections));
        if (review.largest_error <= size_test_tolerance)
            text += "\n" + format_wxstr(_L("Every measured size is within %1% mm."), number_text(size_test_tolerance));
    }
    for (const auto& [issue, diameter] : review.issues)
        text += (text.empty() ? "" : "\n") + size_test_issue_text(issue, diameter);
    change_text(m_review, text);
}

void RoundSizeDlg::on_print()
{
    std::string                          error;
    const std::optional<SizeCorrections> present = filament_corrections(m_test.shape, &error);
    if (!present)
        return warn(from_u8(error));
    const SizeCorrections measured = review_round_size_test(m_test).corrections;
    if (m_printed && !measured.empty() && !(measured == *present) &&
        MessageDialog(this, _L("The diameters you entered are not saved to the filament. Print the plate again without them?"), GetTitle(), wxICON_QUESTION | wxYES_NO | wxNO_DEFAULT).ShowModal() != wxID_YES)
        return;
    if (!m_plater->calib_round_size(m_test.shape))
        return;
    // The new project may have dropped unsaved changes of the filament.
    m_test    = RoundSizeTest(m_test.shape, filament_corrections(m_test.shape).value_or(SizeCorrections()));
    m_printed = true;
    EndModal(wxID_OK);
}

void RoundSizeDlg::on_save()
{
    const SizeTestReview review = review_round_size_test(m_test);
    wxString             text;
    for (const auto& [issue, diameter] : review.issues)
        text += size_test_issue_text(issue, diameter) + "\n\n";
    if (review.has_error())
        return warn(text.Trim());
    if (!text.empty() && MessageDialog(this, text + _L("Save these corrections anyway?"), GetTitle(), wxICON_QUESTION | wxYES_NO | wxNO_DEFAULT).ShowModal() != wxID_YES)
        return;

    const ShapeTexts texts  = shape_texts(m_test.shape);
    PresetBundle*    bundle = wxGetApp().preset_bundle;
    bundle->filaments.get_edited_preset().config.set_key_value(texts.corrections, new ConfigOptionStrings{size_corrections_to_string(review.corrections)});
    Tab* tab = wxGetApp().get_tab(Preset::TYPE_FILAMENT);
    tab->update_dirty();
    tab->reload_config();
    if (!tab->save_preset())
        return;
    // Saving under another name selects it: its test is this one.
    m_key = selected_printer_and_filament();
    change_text(m_present, present_corrections_text(m_test.shape));
    text  = format_wxstr(_L("Saved to %1%. Now print the plate again."), from_u8(bundle->filaments.get_selected_preset_name()));
    if (!bundle->prints.get_edited_preset().config.opt_bool(texts.enabled))
        text += "\n" + texts.off;
    if (m_test.shape == RoundShape::Boss && filament_corrections(RoundShape::Hole).value_or(SizeCorrections()).empty())
        text += "\n" + _L("The filament has no hole corrections. Its pins now print larger, so they fit tighter in its holes until you do the hole test too.");
    change_text(m_review, text);
}

}} // namespace Slic3r::GUI
