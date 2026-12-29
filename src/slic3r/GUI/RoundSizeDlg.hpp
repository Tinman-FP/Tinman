#ifndef slic3r_RoundSizeDlg_hpp_
#define slic3r_RoundSizeDlg_hpp_

#include <string>
#include <vector>

#include <wx/stattext.h>
#include <wx/window.h>

#include "CalibStepsDlg.hpp"
#include "Widgets/Button.hpp"
#include "libslic3r/RoundCompensation.hpp"
#include "libslic3r/RoundSizeTest.hpp"

namespace Slic3r { namespace GUI {

class Plater;

// Tinman: the hole and boss size tests: print a plate of holes or bosses, enter what they measure, save the corrections to the
// filament, and print it again to check them. Both plates can print together; each keeps its own window.
class RoundSizeDlg : public CalibStepsDlg
{
public:
    RoundSizeDlg(wxWindow* parent, Plater* plater, RoundShape shape);
    ~RoundSizeDlg() override;

private:
    void show_review();
    void on_print(const std::vector<RoundShape>& shapes);
    void on_save();

    std::string   m_key; // the printer and filament of the test
    RoundSizeTest m_test;
    bool          m_printed{false};
    wxStaticText* m_review{nullptr};
    wxStaticText* m_present{nullptr};
    Button*       m_save{nullptr};
};

}} // namespace Slic3r::GUI

#endif
