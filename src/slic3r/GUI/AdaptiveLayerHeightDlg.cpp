#include "AdaptiveLayerHeightDlg.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include <wx/defs.h>
#include <wx/event.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/window.h>

#include "CalibStepsDlg.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "Widgets/TextInput.hpp"
#include "format.hpp"
#include "libslic3r/AdaptiveLayerHeightTest.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r { namespace GUI {

static const char* const layer_height_section = "adaptive_layer_height_test";

static const DynamicPrintConfig& printer_config() { return wxGetApp().preset_bundle->printers.get_edited_preset().config; }

static double nozzle_diameter() { return printer_config().opt_float("nozzle_diameter", 0); }

static wxString issue_text(LayerHeightIssue issue)
{
    switch (issue) {
    case LayerHeightIssue::None: break;
    case LayerHeightIssue::NotPositive: return _L("Enter layer heights of 0.01 mm or more.");
    case LayerHeightIssue::Reversed: return _L("The thickest layer has to be at least 0.02 mm thicker than the thinnest one.");
    case LayerHeightIssue::TooThick:
        return format_wxstr(_L("Layers over 80 %% of the nozzle's diameter, %1% mm here, don't bond well. Enter a thinner one."), number_text(0.8 * nozzle_diameter(), 2));
    case LayerHeightIssue::ProcessOutside:
        return _L("The process's own layer height has to lie between the two limits. Choose a process with another layer height, or other limits.");
    }
    return {};
}

AdaptiveLayerHeightDlg::AdaptiveLayerHeightDlg(wxWindow* parent, Plater* plater) : CalibStepsDlg(parent, plater, _L("Adaptive layer height"))
{
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    m_key                      = bundle->printers.get_selected_preset_name() + " | " + bundle->filaments.get_selected_preset_name();
    const LayerHeightLimits limits = printer_layer_height_limits(printer_config());
    LayerHeightLimits       ladder = suggest_layer_ladder(limits, nozzle_diameter());
    parse_layer_height_limits(wxGetApp().app_config->get(layer_height_section, m_key), ladder);

    add_text(GetSizer(), _L("Adaptive layer height prints shallow slopes with thin layers and steep walls with thick ones. This test finds the thinnest and thickest layers that print well, then shows what adaptive layer height gains."));

    auto*      print  = add_step(_L("1. Print the ladder"));
    const auto ends   = add_fields(print, {{_L("Thinnest layer (mm): "), _L("The layer height of the bottom band"), "0123456789."},
                                           {_L("Thickest layer (mm): "), _L("The layer height of the top band"), "0123456789."}});
    m_ladder_min      = ends[0];
    m_ladder_max      = ends[1];
    m_ladder_min->GetTextCtrl()->ChangeValue(number_text(ladder.min));
    m_ladder_max->GetTextCtrl()->ChangeValue(number_text(ladder.max));
    m_bands = add_text(print, wxEmptyString);
    add_text(print, _L("The ladder has no top layers, so its top stays open and shows the infill. It isn't an unfinished print."));
    add_button(print, _L("Print the ladder"), [this]() { on_print_ladder(); });
    for (TextInput* input : ends)
        input->GetTextCtrl()->Bind(wxEVT_TEXT, [this](wxCommandEvent& event) {
            show_bands();
            event.Skip();
        });

    auto* save = add_step(_L("2. Enter the thinnest and thickest good band"));
    add_text(save, _L("A good band has closed, even walls, a clean 45° side without drooping, and no gaps or splits between its layers. If all bands are good, the first and last one are the limits."));
    const auto saved_limits = add_fields(save, {{_L("Thinnest good (mm): "), _L("Becomes the printer's minimum layer height"), "0123456789."},
                                                {_L("Thickest good (mm): "), _L("Becomes the printer's maximum layer height"), "0123456789."}});
    m_min                   = saved_limits[0];
    m_max                   = saved_limits[1];
    m_min->GetTextCtrl()->ChangeValue(number_text(limits.min));
    m_max->GetTextCtrl()->ChangeValue(number_text(limits.max));
    m_saved = add_text(save, _L("These are the printer's present limits."));
    add_button(save, _L("Save to printer"), [this]() { on_save(); });

    auto* compare = add_step(_L("3. Print the comparison"));
    m_quality     = add_fields(compare, {{_L("Quality (0) to speed (1): "), _L("The slider of the Variable layer height tool"), "0123456789."}})[0];
    m_quality->GetTextCtrl()->ChangeValue(number_text(adaptive_layer_height_quality, 1));
    add_text(compare, _L("Prints one part with the process's layer height (F) and one with adaptive layer height (A). Use adaptive layer height if the dome of A is visibly smoother, its ledge is 12 mm high within 0.15 mm, and its walls show no line where the layer height changes."));
    add_button(compare, _L("Print the comparison"), [this]() { on_print_comparison(); });
    add_text(compare, _L("For your own parts, select them, choose Variable layer height in the toolbar, set the slider and press Adaptive. Then tick Keep min and press Smooth."));

    add_bottom_row("adaptive_layer_height_calib");
    show_bands();
    wxGetApp().UpdateDlgDarkUI(this);
    CenterOnParent();
}

void AdaptiveLayerHeightDlg::show_bands()
{
    LayerHeightLimits ladder;
    wxString          text;
    if (read_number(*m_ladder_min, ladder.min) && read_number(*m_ladder_max, ladder.max) &&
        check_layer_height_limits(ladder, nozzle_diameter()) == LayerHeightIssue::None) {
        const std::vector<double> heights = layer_ladder_heights(ladder);
        for (size_t band = 0; band < heights.size(); ++band)
            text += (band == 0 ? "" : ",  ") + format_wxstr("%1%: %2%", band + 1, number_text(heights[band], 2));
        // TRN %1% is a list such as "1: 0.08, 2: 0.12".
        text = format_wxstr(_L("Bands from the bottom:  %1% mm"), text);
    }
    change_text(m_bands, text);
}

void AdaptiveLayerHeightDlg::on_print_ladder()
{
    LayerHeightLimits ladder;
    if (!read_number(*m_ladder_min, ladder.min) || !read_number(*m_ladder_max, ladder.max))
        return warn(issue_text(LayerHeightIssue::NotPositive));
    if (const LayerHeightIssue issue = check_layer_height_limits(ladder, nozzle_diameter()); issue != LayerHeightIssue::None)
        return warn(issue_text(issue));
    if (!m_plater->calib_layer_ladder(ladder))
        return;
    wxGetApp().app_config->set(layer_height_section, m_key, layer_height_limits_to_string(ladder));
    EndModal(wxID_OK);
}

void AdaptiveLayerHeightDlg::on_save()
{
    LayerHeightLimits limits;
    if (!read_number(*m_min, limits.min) || !read_number(*m_max, limits.max))
        return warn(issue_text(LayerHeightIssue::NotPositive));
    PresetBundle*  bundle         = wxGetApp().preset_bundle;
    const double   process_height = bundle->prints.get_edited_preset().config.opt_float("layer_height");
    if (const LayerHeightIssue issue = check_layer_height_limits(limits, nozzle_diameter(), process_height); issue != LayerHeightIssue::None)
        return warn(issue_text(issue));

    set_printer_layer_height_limits(bundle->printers.get_edited_preset().config, limits);
    Tab* tab = wxGetApp().get_tab(Preset::TYPE_PRINTER);
    tab->update_dirty();
    tab->reload_config();
    if (tab->save_preset())
        change_text(m_saved, format_wxstr(_L("Saved to %1%. Now print the comparison."), from_u8(bundle->printers.get_selected_preset_name())));
}

void AdaptiveLayerHeightDlg::on_print_comparison()
{
    double quality = 0.;
    if (!read_number(*m_quality, quality) || quality < 0. || quality > 1.)
        return warn(_L("Enter a number from 0, for the finest detail, to 1, for the fastest print."));
    const double process_height = wxGetApp().preset_bundle->prints.get_edited_preset().config.opt_float("layer_height");
    if (const LayerHeightIssue issue = check_layer_height_limits(printer_layer_height_limits(printer_config()), nozzle_diameter(), process_height); issue == LayerHeightIssue::ProcessOutside)
        return warn(issue_text(issue));
    if (m_plater->calib_layer_height_comparison(float(quality)))
        EndModal(wxID_OK);
}

}} // namespace Slic3r::GUI
