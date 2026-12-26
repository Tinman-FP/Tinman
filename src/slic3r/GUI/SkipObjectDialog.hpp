#pragma once

#include <memory>
#include <string>

#include <wx/string.h>
#include <wx/timer.h>

#include "GUI_Utils.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "slic3r/Utils/Moonraker.hpp"
#include "slic3r/Utils/SkipObjects.hpp"

class Button;
class wxStaticText;
class wxWindow;

namespace Slic3r { namespace GUI {

class SkipObjectList;
class SkipObjectMap;

// The Device tab's Skip Object window for a Klipper printer: a map and a list of the running job's objects. The user picks
// one that failed and confirms, and the printer goes on with the rest. (Bambu printers have PartSkipDialog.)
class SkipObjectDialog : public DPIDialog
{
public:
    // `bed` is the printer's bed, in mm.
    SkipObjectDialog(wxWindow* parent, const Moonraker& host, const wxString& printer, const BoundingBoxf& bed);
    ~SkipObjectDialog() override;

private:
    struct Reply
    {
        bool                  ok = false; // Whether the job was read
        ObjectsPrint          print;
        std::string           error;
        Moonraker::SkipResult result = Moonraker::SkipResult::Refused;
        SkipObjectCheck       check{};
    };

    void on_dpi_changed(const wxRect& suggested_rect) override;

    // Runs `work` off the UI thread, since a printer that is off never answers, and then `done` on it unless the window
    // has closed.
    template<class Work, class Done> void in_background(Work work, Done done);
    void read();
    void show(const Reply& reply);
    void select(const std::string& name);
    void skip_selected();
    void update();
    // The chosen object's place in the list, -1 if none, and an object as the list and the messages name it: two copies of
    // a part differ only in the number, which the map shows too.
    int      selected_index() const;
    wxString label(int index, const wxString& state = {}) const;

    Moonraker             m_host;
    ObjectsPrint          m_print;
    bool                  m_read     = false; // Whether m_print is what the printer last answered
    bool                  m_busy     = false; // Reading or skipping
    bool                  m_skipping = false;
    int                   m_request  = 0; // The last one started; the answer to an earlier one is dropped
    std::string           m_selected;     // The chosen object's name
    std::string           m_error;
    wxString              m_outcome; // What came of the last skip; shown until the next choice
    wxString              m_shown;   // The message on screen, before it was wrapped
    wxTimer               m_timer;
    wxStaticText*         m_message{nullptr};
    SkipObjectMap*        m_map{nullptr};
    SkipObjectList*       m_list{nullptr};
    ::Button*             m_skip{nullptr};
    std::shared_ptr<bool> m_alive{std::make_shared<bool>(true)}; // UI thread only
};

}} // namespace Slic3r::GUI
