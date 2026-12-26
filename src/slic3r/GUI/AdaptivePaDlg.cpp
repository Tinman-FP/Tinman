#include "AdaptivePaDlg.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <wx/defs.h>
#include <wx/dialog.h>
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
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/RadioGroup.hpp"
#include "Widgets/TextInput.hpp"
#include "format.hpp"
#include "libslic3r/AdaptivePaTest.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r { namespace GUI {

static const char* const adaptive_pa_section = "adaptive_pa_test";

// The calibration on the current plate, or one with the mode Calib_None.
static const Calib_Params& open_calibration(Plater& plater) { return plater.get_partplate_list().get_current_fff_print().calib_params(); }

// The tallest towers offered, in millimetres and so in steps.
static constexpr int max_tower_height = 60;

static wxString comma_separated(const std::vector<double>& values)
{
    wxString text;
    for (const double value : values)
        text += (text.empty() ? "" : ",") + number_text(value);
    return text;
}

// The positive whole numbers of a comma-separated list, each once, in ascending order.
static std::vector<double> parse_list(const wxString& text)
{
    std::vector<double> values;
    std::istringstream  list(text.ToStdString());
    for (std::string item; std::getline(list, item, ',');)
        if (long value = 0; wxString(item).ToLong(&value) && value > 0)
            values.push_back(double(value));
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());
    return values;
}

static wxString adaptive_pa_issue_text(AdaptivePaIssue issue)
{
    switch (issue) {
    case AdaptivePaIssue::NoReadings: return _L("Enter what you read from each part: the value with the sharpest corner, without a bulge or a gap.");
    case AdaptivePaIssue::OutOfRange: return _L("Pressure advance has to be 0 or more, and below 2.");
    case AdaptivePaIssue::SingleFlow: return _L("Each acceleration needs the readings of at least two flows.");
    case AdaptivePaIssue::MissingReadings: return _L("Some parts have no reading. They are left out.");
    case AdaptivePaIssue::AtRangeEdge: return _L("A value is the first or last one printed, so a better one may lie outside the range. Print the test again with a wider range.");
    case AdaptivePaIssue::RisesWithFlow: return _L("Pressure advance rises with flow. It normally falls or holds steady, so look at those parts again: one may be misread, or the filament slipped at the high flow.");
    case AdaptivePaIssue::FixedIsEnough: return _L("The values are all within one step, so a fixed pressure advance does the same job. Adaptive pressure advance gains nothing here.");
    }
    return {};
}

Adaptive_PA_Dlg::Adaptive_PA_Dlg(wxWindow* parent, Plater* plater)
    : CalibStepsDlg(parent, plater, _L("Adaptive pressure advance"))
{
    PresetBundle* bundle = wxGetApp().preset_bundle;
    m_key     = bundle->printers.get_selected_preset_name() + " | " + bundle->filaments.get_selected_preset_name();
    if (const auto* tab = dynamic_cast<const TabFilament*>(wxGetApp().get_tab(Preset::TYPE_FILAMENT)))
        m_variant = tab->selected_variant_index();
    // An open calibration has changed the process for itself, so then the saved one tells what parts print at.
    const bool calibrating = open_calibration(*m_plater).mode != CalibMode::Calib_None;
    m_config               = bundle->full_config();
    m_config.apply(calibrating ? bundle->prints.get_selected_preset().config : bundle->prints.get_edited_preset().config);
    m_config.apply(bundle->filaments.get_edited_preset().config);

    if (std::optional<AdaptivePaPlan> stored = adaptive_pa_points_from_json(wxGetApp().app_config->get(adaptive_pa_section, m_key))) {
        m_plan    = std::move(*stored);
        m_printed = true;
    } else
        m_plan = plan_adaptive_pa_test(m_config, AdaptivePaShape::Towers, int(m_variant));

    add_text(GetSizer(), _L("The best pressure advance usually falls as flow and acceleration rise. Adaptive pressure advance measures it at several flows and lets Tinman set the right value for each feature."));
    if (m_config.opt_string("printer_model").find("Prusa") != std::string::npos)
        add_text(GetSizer(), _L("Prusa printers finish their moves before each pressure advance change, which can leave a blob. A fixed value usually prints better on them."));

    auto* test = add_step(_L("1. Print the test"));
    add_text(test, _L("Each speed and acceleration gets a part of its own, all on the same print. A tower's pressure advance rises by one step with each millimeter of height. A pattern has a line for each step."));
    auto* shape = new wxBoxSizer(wxHORIZONTAL);
    shape->Add(new wxStaticText(this, wxID_ANY, _L("Parts: ")), 0, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(2));
    m_shape = new RadioGroup(this, {_L("Towers"), _L("Patterns")});
    shape->Add(m_shape, 0, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(2));
    test->Add(shape, 0, wxLEFT, FromDIP(3));
    const auto inputs = add_fields(test, {{_L("Speeds (mm/s): "), _L("Comma-separated list of printing speeds"), "0123456789,"},
                                          {_L("Accelerations (mm/s²): "), _L("Comma-separated list of printing accelerations"), "0123456789,"},
                                          {_L("Start PA: "), _L("The first pressure advance of each part"), "0123456789."},
                                          {_L("End PA: "), _L("The last pressure advance of each part"), "0123456789."},
                                          {_L("PA step: "), _L("The difference between neighbouring lines, or between one millimeter of a tower and the next"), "0123456789."}});
    m_speeds        = inputs[0];
    m_accelerations = inputs[1];
    m_start         = inputs[2];
    m_end           = inputs[3];
    m_step          = inputs[4];
    auto* test_buttons = new wxBoxSizer(wxHORIZONTAL);
    add_button(test_buttons, _L("Print the test"), [this]() { on_print_test(); });
    add_button(test_buttons, _L("Suggest values"), [this]() { on_suggest(); })->SetToolTip(_L("Work the speeds and accelerations out again from the process and the filament's flow limit"));
    test->Add(test_buttons);

    auto* readings   = add_step(_L("2. Enter what you read"));
    if (m_printed && m_plan.shape == AdaptivePaShape::Towers)
        add_text(readings, _L("Enter the height in mm, measured from the bed, where the front corner of each tower is sharpest, without a bulge or a gap. The ticks on the sides are 5 mm apart. Each tower has its speed and its acceleration on the back."));
    m_readings_sizer = new wxFlexGridSizer(2, FromDIP(2), FromDIP(16));
    readings->Add(m_readings_sizer, 0, wxALL, FromDIP(4));
    m_review = add_text(readings, wxEmptyString);
    m_save   = add_button(readings, _L("Save to filament"), [this]() { on_save(); });

    auto* check = add_step(_L("3. Print the check tower"));
    add_text(check, _L("Its bands print with the fixed value (F) and the adaptive one (A) in turn, the upper four at half speed. Keep adaptive pressure advance if the corners of the A bands are at least as sharp as those of the F bands next to them, fast and slow, without new blobs."));
    add_text(check, _L("If Tinman asks about unsaved settings after the test, choose Discard: the test changed them only for itself."));
    add_button(check, _L("Print the check tower"), [this]() { on_print_check(); });

    add_bottom_row("pressure_advance_calib#adaptive");
    show_plan();
    show_readings();
    CenterOnParent();
}

Adaptive_PA_Dlg::~Adaptive_PA_Dlg() { store_plan(); }

void Adaptive_PA_Dlg::store_plan() const
{
    if (m_printed)
        wxGetApp().app_config->set(adaptive_pa_section, m_key, adaptive_pa_points_to_json(m_plan));
}

void Adaptive_PA_Dlg::show_plan()
{
    m_speeds->GetTextCtrl()->ChangeValue(comma_separated(m_plan.speeds));
    m_accelerations->GetTextCtrl()->ChangeValue(comma_separated(m_plan.accelerations));
    m_start->GetTextCtrl()->ChangeValue(number_text(m_plan.start));
    m_end->GetTextCtrl()->ChangeValue(number_text(m_plan.end));
    m_step->GetTextCtrl()->ChangeValue(number_text(m_plan.step));
}

void Adaptive_PA_Dlg::show_readings()
{
    m_readings_sizer->Clear();
    for (wxWindow* window : m_reading_windows)
        window->Destroy();
    m_reading_windows.clear();

    // Each part carries these numbers: a tower its speed, a pattern its flow, and both their acceleration. A column for each
    // acceleration, the flows below each other.
    const bool   towers  = m_plan.shape == AdaptivePaShape::Towers;
    const size_t count   = m_printed ? m_plan.points.size() : 0;
    const size_t columns = std::max<size_t>(1, m_plan.accelerations.size()), rows = (count + columns - 1) / columns;
    m_readings_sizer->SetCols(int(columns));
    for (size_t cell = 0; cell < rows * columns; ++cell) {
        const size_t i = cell % columns * rows + cell / columns;
        if (i >= count)
            continue;
        const AdaptivePaPoint& point = m_plan.points[i];
        auto* row   = new wxBoxSizer(wxHORIZONTAL);
        auto* label = new wxStaticText(this, wxID_ANY,
                                       towers ? format_wxstr(_L("%1% mm/s, acceleration %2%:"), number_text(point.speed), number_text(point.acceleration)) :
                                                format_wxstr(_L("Flow %1%, acceleration %2%:"), number_text(point.flow, 2), number_text(point.acceleration)));
        row->Add(label, 0, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(2));
        auto* input = add_input(row, !point.pa ? wxString() : number_text(towers ? adaptive_pa_tower_height(m_plan, *point.pa) : *point.pa), 80, "0123456789.");
        // What the height on a tower stands for.
        wxStaticText* meaning = nullptr;
        const auto    explain = [this, i](wxStaticText* text) {
            const std::optional<double>& pa = m_plan.points[i].pa;
            text->SetLabel(pa ? format_wxstr(_L("mm: PA %1%"), number_text(*pa)) : _L("mm"));
        };
        if (towers) {
            meaning = new wxStaticText(this, wxID_ANY, wxEmptyString);
            meaning->SetMinSize(GetTextExtent(format_wxstr(_L("mm: PA %1%"), "0.00000")));
            explain(meaning);
            row->Add(meaning, 0, wxALL | wxALIGN_CENTER_VERTICAL, FromDIP(2));
            m_reading_windows.push_back(meaning);
        }
        input->GetTextCtrl()->Bind(wxEVT_TEXT, [this, i, input, meaning, explain](wxCommandEvent& event) {
            double value = 0.;
            if (read_number(*input, value))
                m_plan.points[i].pa = meaning != nullptr ? adaptive_pa_tower_value(m_plan, value) : value;
            else
                m_plan.points[i].pa.reset();
            if (meaning != nullptr)
                explain(meaning);
            show_review();
            event.Skip();
        });
        m_readings_sizer->Add(row, 0, wxALIGN_RIGHT);
        m_reading_windows.insert(m_reading_windows.end(), {label, input});
    }
    show_review();
    wxGetApp().UpdateDlgDarkUI(this);
}

void Adaptive_PA_Dlg::show_review()
{
    wxString text;
    if (!m_printed)
        text = _L("Print the test first, then open this window again and enter what you read from it.");
    else {
        const AdaptivePaReview review = review_adaptive_pa(m_plan.points, m_plan.start, m_plan.end, m_plan.step);
        for (const AdaptivePaIssue issue : review.issues)
            text += (text.empty() ? "" : "\n") + adaptive_pa_issue_text(issue);
        if (text.empty())
            text = _L("The readings look right. Save them to the filament.");
    }
    m_save->Enable(m_printed);
    change_text(m_review, text);
}

void Adaptive_PA_Dlg::on_suggest()
{
    // Only fills the fields in: the readings stay those of the test printed last.
    const AdaptivePaPlan printed = std::exchange(m_plan, plan_adaptive_pa_test(m_config, selected_shape(), int(m_variant)));
    show_plan();
    if (m_printed)
        m_plan = printed;
}

AdaptivePaShape Adaptive_PA_Dlg::selected_shape() const { return m_shape->GetSelection() == 0 ? AdaptivePaShape::Towers : AdaptivePaShape::Patterns; }

void Adaptive_PA_Dlg::on_print_test()
{
    const bool   towers = selected_shape() == AdaptivePaShape::Towers;
    Calib_Params params;
    params.mode          = towers ? CalibMode::Calib_PA_Tower : CalibMode::Calib_PA_Pattern;
    params.print_numbers = true;
    params.speeds        = parse_list(m_speeds->GetTextCtrl()->GetValue());
    params.accelerations = parse_list(m_accelerations->GetTextCtrl()->GetValue());
    const bool numbers = read_number(*m_start, params.start) && read_number(*m_end, params.end) && read_number(*m_step, params.step);
    if (!numbers || params.start < 0 || params.step < 10 * EPSILON || params.end < params.start + params.step)
        return warn(_L("Please input valid values:\nStart PA: >= 0.0\nEnd PA: > Start PA\nPA step: >= 0.001"));
    if (params.speeds.size() < 2 || params.accelerations.empty())
        return warn(_L("Enter at least two speeds and one acceleration."));
    if (params.accelerations.front() <= params.speeds.back())
        return warn(_L("Acceleration values must be greater than speed values.\nPlease verify the inputs."));
    if (const double limit = adaptive_pa_max_acceleration(m_config, int(m_variant)); limit > 0. && params.accelerations.back() > limit)
        return warn(format_wxstr(_L("This printer's motion limits lower walls to an acceleration of %1% mm/s². Enter lower accelerations."), number_text(limit)));

    if (const int height = calibration_step_count(params.start, params.end, params.step); towers && height > max_tower_height)
        return warn(format_wxstr(_L("The towers would be %1% mm high. Enter a larger PA step or a smaller range, for %2% steps at most."), height, max_tower_height));

    AdaptivePaPlan plan;
    plan.shape         = selected_shape();
    plan.start         = params.start;
    plan.end           = params.end;
    plan.step          = params.step;
    plan.speeds        = params.speeds;
    plan.accelerations = params.accelerations;
    plan.points        = adaptive_pa_points(m_config, plan.shape, plan.speeds, plan.accelerations, int(m_variant));
    // Speeds over the filament's flow limit all print at the limit.
    if (plan.points[plan.speeds.size() - 2].flow > plan.points[plan.speeds.size() - 1].flow - 0.05)
        return warn(_L("The highest speeds print at the same flow, the filament's maximum volumetric speed. Enter lower speeds."));

    // A tower carries the speed it prints at, which the flow limit may have lowered.
    if (towers) {
        for (size_t i = 0; i < plan.speeds.size(); ++i)
            plan.speeds[i] = plan.points[i].speed;
        params.speeds = plan.speeds;
    }

    m_plater->calib_pa(params);
    if (const Calib_Params& open = open_calibration(*m_plater); open.mode == params.mode && open.speeds == params.speeds) {
        m_plan    = std::move(plan);
        m_printed = true;
        EndModal(wxID_OK);
    }
}

void Adaptive_PA_Dlg::on_save()
{
    const AdaptivePaReview review = review_adaptive_pa(m_plan.points, m_plan.start, m_plan.end, m_plan.step);
    wxString               text;
    for (const AdaptivePaIssue issue : review.issues)
        text += adaptive_pa_issue_text(issue) + "\n\n";
    if (review.has_error())
        return warn(text.Trim());
    if (!text.empty() && MessageDialog(this, text + _L("Save these readings anyway?"), GetTitle(), wxICON_QUESTION | wxYES_NO | wxNO_DEFAULT).ShowModal() != wxID_YES)
        return;

    PresetBundle*       bundle = wxGetApp().preset_bundle;
    DynamicPrintConfig& config = bundle->filaments.get_edited_preset().config;
    // The patterns print without wipe and layer-change retraction, and the towers without slowing down for cooling. That is
    // not part of the filament.
    if (open_calibration(*m_plater).mode != CalibMode::Calib_None)
        for (const char* key : {"filament_retract_when_changing_layer", "filament_wipe", "slow_down_layer_time"})
            if (const ConfigOption* saved = bundle->filaments.get_selected_preset().config.option(key))
                config.set_key_value(key, saved->clone());

    const size_t variants = std::max(m_variant + 1, config.option<ConfigOptionFloats>("pressure_advance", true)->size());
    const auto   set      = [this, variants](auto* option, const auto& value) {
        auto& values = option->values;
        if (values.size() < variants)
            values.resize(variants, values.empty() ? typename std::decay_t<decltype(values)>::value_type() : values.front());
        values[m_variant] = value;
    };
    auto*      enabled = config.option<ConfigOptionBools>("enable_pressure_advance", true);
    auto*      fixed   = config.option<ConfigOptionFloats>("pressure_advance", true);
    // The fixed value stays for the first layer and as the one to compare with. A filament without one gets the middle reading.
    if (enabled->empty() || !enabled->get_at(m_variant) || fixed->get_at(m_variant) <= EPSILON) {
        std::vector<double> values;
        for (const AdaptivePaPoint& point : m_plan.points)
            if (point.pa)
                values.push_back(*point.pa);
        std::sort(values.begin(), values.end());
        set(fixed, values[values.size() / 2]);
    }
    set(enabled, true);
    set(config.option<ConfigOptionBools>("adaptive_pressure_advance", true), true);
    set(config.option<ConfigOptionStrings>("adaptive_pressure_advance_model", true), review.model);

    Tab* tab = wxGetApp().get_tab(Preset::TYPE_FILAMENT);
    tab->update_dirty();
    tab->reload_config();
    if (!tab->save_preset())
        return;
    // Saving under another name selects it: its readings are these.
    m_key = bundle->printers.get_selected_preset_name() + " | " + bundle->filaments.get_selected_preset_name();
    change_text(m_review, format_wxstr(_L("Saved to %1%. Now print the check tower."), from_u8(bundle->filaments.get_selected_preset_name())));
}

void Adaptive_PA_Dlg::on_print_check()
{
    m_plater->calib_adaptive_pa_check();
    if (open_calibration(*m_plater).mode == CalibMode::Calib_Adaptive_PA_Check)
        EndModal(wxID_OK);
}

}} // namespace Slic3r::GUI
