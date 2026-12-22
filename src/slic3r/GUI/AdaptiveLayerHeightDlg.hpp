#ifndef slic3r_AdaptiveLayerHeightDlg_hpp_
#define slic3r_AdaptiveLayerHeightDlg_hpp_

#include <string>

#include <wx/stattext.h>
#include <wx/window.h>

#include "CalibStepsDlg.hpp"
#include "Widgets/TextInput.hpp"

namespace Slic3r { namespace GUI {

class Plater;

// Tinman: the three steps of the adaptive layer height test: print a ladder of layer heights, save the thinnest and the
// thickest good one as the printer's limits, and print a part with fixed and with adaptive layer height.
class AdaptiveLayerHeightDlg : public CalibStepsDlg
{
public:
    AdaptiveLayerHeightDlg(wxWindow* parent, Plater* plater);

private:
    void show_bands();
    void on_print_ladder();
    void on_save();
    void on_print_comparison();

    std::string   m_key; // the printer and filament the ladder is printed with
    TextInput*    m_ladder_min{nullptr};
    TextInput*    m_ladder_max{nullptr};
    wxStaticText* m_bands{nullptr};
    TextInput*    m_min{nullptr};
    TextInput*    m_max{nullptr};
    wxStaticText* m_saved{nullptr};
    TextInput*    m_quality{nullptr};
};

}} // namespace Slic3r::GUI

#endif
