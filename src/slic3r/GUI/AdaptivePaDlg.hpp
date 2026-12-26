#ifndef slic3r_AdaptivePaDlg_hpp_
#define slic3r_AdaptivePaDlg_hpp_

#include <cstddef>
#include <string>
#include <vector>

#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/window.h>

#include "CalibStepsDlg.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/RadioGroup.hpp"
#include "Widgets/TextInput.hpp"
#include "libslic3r/AdaptivePaTest.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r { namespace GUI {

class Plater;

// Tinman: the three steps of the adaptive pressure advance test: print a tower or a pattern for each speed and acceleration,
// all on one print, save the best value read from each to the filament, and print a tower that compares the result with the
// fixed value.
class Adaptive_PA_Dlg : public CalibStepsDlg
{
public:
    Adaptive_PA_Dlg(wxWindow* parent, Plater* plater);
    ~Adaptive_PA_Dlg() override;

private:
    void show_plan();
    void show_readings();
    void show_review();
    void on_suggest();
    void on_print_test();
    AdaptivePaShape selected_shape() const;
    void on_save();
    void on_print_check();
    void store_plan() const;

    std::string             m_key;        // the printer and filament the test is printed with
    size_t                  m_variant{0}; // the nozzle variant of the filament that is measured
    DynamicPrintConfig      m_config;     // the printer, process and filament without a calibration's own changes
    AdaptivePaPlan          m_plan;
    bool                    m_printed{false}; // whether m_plan was printed, now or before, so its readings can be entered
    RadioGroup*             m_shape{nullptr};
    TextInput*              m_speeds{nullptr};
    TextInput*              m_accelerations{nullptr};
    TextInput*              m_start{nullptr};
    TextInput*              m_end{nullptr};
    TextInput*              m_step{nullptr};
    wxFlexGridSizer*        m_readings_sizer{nullptr};
    std::vector<wxWindow*>  m_reading_windows;
    wxStaticText*           m_review{nullptr};
    Button*                 m_save{nullptr};
};

}} // namespace Slic3r::GUI

#endif
