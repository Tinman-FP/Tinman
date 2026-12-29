#ifndef slic3r_HoleSizeDlg_hpp_
#define slic3r_HoleSizeDlg_hpp_

#include <string>

#include <wx/stattext.h>
#include <wx/window.h>

#include "CalibStepsDlg.hpp"
#include "Widgets/Button.hpp"
#include "libslic3r/HoleSizeTest.hpp"

namespace Slic3r { namespace GUI {

class Plater;

// Tinman: the hole size test: print a plate of holes, enter what they measure, save the corrections to the filament, and
// print it again to check them.
class HoleSizeDlg : public CalibStepsDlg
{
public:
    HoleSizeDlg(wxWindow* parent, Plater* plater);
    ~HoleSizeDlg() override;

private:
    void show_review();
    void on_print();
    void on_save();

    std::string   m_key; // the printer and filament of the test
    HoleSizeTest  m_test;
    bool          m_printed{false};
    wxStaticText* m_review{nullptr};
    wxStaticText* m_present{nullptr};
    Button*       m_save{nullptr};
};

}} // namespace Slic3r::GUI

#endif
