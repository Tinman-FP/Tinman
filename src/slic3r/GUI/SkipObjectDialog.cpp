#include "SkipObjectDialog.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <functional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <wx/app.h>
#include <wx/arrstr.h>
#include <wx/brush.h>
#include <wx/colour.h>
#include <wx/control.h>
#include <wx/dc.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/geometry.h>
#include <wx/math.h>
#include <wx/panel.h>
#include <wx/pen.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/types.h>
#include <wx/vlbox.h>
#include <wx/window.h>

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"
#include "format.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Point.hpp"
#include "slic3r/Utils/Moonraker.hpp"
#include "slic3r/Utils/SkipObjects.hpp"

namespace Slic3r { namespace GUI {

// The assistant's dialog tool refuses to press a button with this name (McpControlServer.cpp): what an assistant sees
// of a print doesn't tell it which part has failed.
static const char* const user_only = "user_only";

static wxColour themed(const char* light) { return StateColor::darkModeColorFor(wxColour(light)); }

// The objects' names, in the map's colours: a native list keeps black text in dark mode.
class SkipObjectList : public wxVListBox
{
public:
    SkipObjectList(wxWindow* parent, const wxSize& size) : wxVListBox(parent, wxID_ANY, wxDefaultPosition, size, wxBORDER_SIMPLE) {}

    void set(const wxArrayString& names, int selected)
    {
        if (m_names != names) {
            m_names = names;
            SetItemCount(names.size());
            Refresh();
        }
        if (GetSelection() != selected)
            SetSelection(selected);
    }

private:
    wxCoord OnMeasureItem(size_t) const override { return FromDIP(24); }
    void    OnDrawBackground(wxDC& dc, const wxRect& rect, size_t n) const override
    {
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(themed(IsSelected(n) ? "#009688" : "#FFFFFF")));
        dc.DrawRectangle(rect);
    }
    void OnDrawItem(wxDC& dc, const wxRect& rect, size_t n) const override
    {
        const int margin = FromDIP(8);
        dc.SetFont(::Label::Body_14);
        dc.SetTextForeground(IsSelected(n) ? *wxWHITE : themed("#262E30"));
        const wxString name = wxControl::Ellipsize(m_names[n], dc, wxELLIPSIZE_END, rect.width - 2 * margin);
        dc.DrawText(name, rect.x + margin, rect.y + (rect.height - dc.GetCharHeight()) / 2);
    }

    wxArrayString m_names;
};

// The bed from above, with each object's outline and its number in the list.
class SkipObjectMap : public wxPanel
{
public:
    SkipObjectMap(wxWindow* parent, const BoundingBoxf& bed, std::function<void(int)> picked)
        : wxPanel(parent, wxID_ANY), m_bed(bed), m_picked(std::move(picked))
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) { paint(); });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& evt) {
            Refresh();
            evt.Skip();
        });
        Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& evt) {
            if (const int index = printed_object_at(m_objects, on_bed(evt.GetPosition())); index >= 0)
                m_picked(index);
        });
        Bind(wxEVT_MOTION, [this](wxMouseEvent& evt) {
            SetCursor(printed_object_at(m_objects, on_bed(evt.GetPosition())) >= 0 ? wxCURSOR_HAND : wxCURSOR_ARROW);
        });
    }

    void set(const std::vector<PrintedObject>& objects, int selected)
    {
        m_objects  = objects;
        m_selected = selected;
        m_area     = m_bed;
        for (const PrintedObject& object : m_objects)
            for (const Vec2d& point : object.outline)
                m_area.merge(point);
        Refresh();
    }

private:
    double scale() const
    {
        const wxSize size   = GetClientSize();
        const Vec2d  area   = m_area.size();
        const double margin = 2. * FromDIP(8);
        return std::max(0.01, std::min((size.x - margin) / std::max(1., area.x()), (size.y - margin) / std::max(1., area.y())));
    }
    wxPoint2DDouble on_screen(const Vec2d& point) const
    {
        const wxSize size   = GetClientSize();
        const Vec2d  offset = (point - m_area.center()) * scale();
        return {0.5 * size.x + offset.x(), 0.5 * size.y - offset.y()};
    }
    Vec2d on_bed(const wxPoint& point) const
    {
        const wxSize size = GetClientSize();
        return m_area.center() + Vec2d(point.x - 0.5 * size.x, 0.5 * size.y - point.y) / scale();
    }

    void paint()
    {
        wxAutoBufferedPaintDC buffer(this);
        wxGCDC                dc(buffer);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(themed("#FFFFFF")));
        dc.DrawRectangle(GetClientRect());

        const wxPoint2DDouble top_left     = on_screen({m_bed.min.x(), m_bed.max.y()});
        const wxPoint2DDouble bottom_right = on_screen({m_bed.max.x(), m_bed.min.y()});
        dc.SetPen(wxPen(themed("#CECECE"), FromDIP(1)));
        dc.SetBrush(wxBrush(themed("#F8F8F8")));
        dc.DrawRectangle(wxRound(top_left.m_x), wxRound(top_left.m_y), wxRound(bottom_right.m_x - top_left.m_x),
                         wxRound(bottom_right.m_y - top_left.m_y));

        dc.SetFont(::Label::Head_13);
        for (size_t i = 0; i < m_objects.size(); ++i) {
            const PrintedObject& object = m_objects[i];
            if (object.outline.empty())
                continue;
            std::vector<wxPoint> outline;
            for (const Vec2d& point : object.outline) {
                const wxPoint2DDouble p = on_screen(point);
                outline.emplace_back(wxRound(p.m_x), wxRound(p.m_y));
            }
            const bool selected = int(i) == m_selected;
            const auto edge     = object.skipped ? themed("#CECECE") : themed("#009688");
            dc.SetPen(wxPen(edge, FromDIP(object.printing || selected ? 3 : 1)));
            dc.SetBrush(wxBrush(selected ? themed("#009688") : object.skipped ? themed("#F8F8F8") : themed("#BFE1DE")));
            dc.DrawPolygon(int(outline.size()), outline.data());

            const BoundingBoxf    box(object.outline);
            const wxPoint2DDouble center = on_screen(box.center());
            if (object.skipped) {
                // Crossed out, so that it doesn't depend on its colour
                const int arm = FromDIP(9);
                const int x = wxRound(center.m_x), y = wxRound(center.m_y);
                dc.SetPen(wxPen(themed("#6B6B6B"), FromDIP(2)));
                dc.DrawLine(x - arm, y - arm, x + arm, y + arm);
                dc.DrawLine(x - arm, y + arm, x + arm, y - arm);
                continue;
            }
            const wxString number = wxString::Format("%d", int(i) + 1);
            const wxSize   text   = dc.GetTextExtent(number);
            dc.SetTextForeground(selected ? *wxWHITE : themed("#262E30"));
            dc.DrawText(number, wxRound(center.m_x - 0.5 * text.x), wxRound(center.m_y - 0.5 * text.y));
        }
    }

    BoundingBoxf               m_bed;
    BoundingBoxf               m_area; // What the map shows: the bed, and any object that reaches past it
    std::vector<PrintedObject> m_objects;
    int                        m_selected = -1;
    std::function<void(int)>   m_picked;
};

SkipObjectDialog::SkipObjectDialog(wxWindow* parent, const Moonraker& host, const wxString& printer, const BoundingBoxf& bed)
    : DPIDialog(parent, wxID_ANY, _L("Skip Object") + " - " + printer, wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    , m_host(host)
    , m_timer(this)
{
    SetBackgroundColour(*wxWHITE);
    SetFont(wxGetApp().normal_font());

    // Three lines are kept for the message, so the window doesn't jump when it changes.
    m_message = new wxStaticText(this, wxID_ANY, wxEmptyString, wxDefaultPosition, FromDIP(wxSize(600, 54)), wxST_NO_AUTORESIZE);
    m_map     = new SkipObjectMap(this, bed, [this](int index) { select(m_print.objects[index].name); });
    m_map->SetMinSize(FromDIP(wxSize(360, 360)));
    m_list = new SkipObjectList(this, FromDIP(wxSize(230, 360)));
    m_list->Bind(wxEVT_LISTBOX, [this](wxCommandEvent& evt) {
        if (const int index = evt.GetSelection(); index >= 0 && index < int(m_print.objects.size()))
            select(m_print.objects[index].name);
    });

    m_skip = new ::Button(this, _L("Skip"));
    m_skip->SetName(user_only);
    m_skip->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    m_skip->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { skip_selected(); });
    auto* close = new ::Button(this, _L("Close"), "", 0, 0, wxID_CANCEL);
    close->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    close->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });

    auto* objects = new wxBoxSizer(wxHORIZONTAL);
    objects->Add(m_map, 1, wxEXPAND | wxRIGHT, FromDIP(10));
    objects->Add(m_list, 0, wxEXPAND);
    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    buttons->AddStretchSpacer();
    buttons->Add(m_skip, 0, wxRIGHT, FromDIP(10));
    buttons->Add(close);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_message, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(15));
    sizer->Add(objects, 1, wxEXPAND | wxALL, FromDIP(15));
    sizer->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(15));
    SetSizerAndFit(sizer);
    CentreOnParent();
    // The system's own colours aren't in the table UpdateDlgDarkUI() goes by.
    m_message->SetForegroundColour(wxColour("#262E30"));
    m_list->SetBackgroundColour(*wxWHITE);
    wxGetApp().UpdateDlgDarkUI(this);

    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { read(); }, m_timer.GetId());
    m_timer.Start(3000);
    read();
}

SkipObjectDialog::~SkipObjectDialog() { *m_alive = false; }

void SkipObjectDialog::on_dpi_changed(const wxRect&)
{
    m_skip->Rescale();
    Fit();
    Refresh();
}

template<class Work, class Done> void SkipObjectDialog::in_background(Work work, Done done)
{
    m_busy            = true;
    const int request = ++m_request;
    update();
    const auto finish = [this, done, request](const Reply& reply) {
        if (request != m_request)
            return;
        m_busy = false;
        done(reply);
        update();
    };
    try {
        std::thread([alive = m_alive, work, finish]() {
            Reply reply;
            try {
                reply = work();
            } catch (const std::exception& e) {
                reply.error = e.what();
            }
            if (wxTheApp == nullptr || wxGetApp().is_closing())
                return;
            wxGetApp().CallAfter([alive, finish, reply = std::move(reply)]() {
                if (!wxGetApp().is_closing() && *alive)
                    finish(reply);
            });
        }).detach();
    } catch (const std::system_error& e) {
        Reply reply;
        reply.error = e.what();
        finish(reply);
    }
}

void SkipObjectDialog::read()
{
    if (m_busy)
        return;
    in_background(
        [host = m_host]() {
            Reply reply;
            reply.ok = host.read_printed_objects(reply.print, reply.error);
            return reply;
        },
        [this](const Reply& reply) { show(reply); });
}

void SkipObjectDialog::show(const Reply& reply)
{
    m_read  = reply.ok;
    m_error = reply.error;
    if (!reply.ok)
        return; // The last map stays, with the reason above it.
    // A new job's object of the same name isn't the one that was chosen.
    if (reply.print.filename != m_print.filename || reply.print.duration < m_print.duration) {
        m_selected.clear();
        m_outcome.clear();
    }
    m_print = reply.print;
    if (std::none_of(m_print.objects.begin(), m_print.objects.end(),
                     [this](const PrintedObject& o) { return o.name == m_selected && !o.skipped; }))
        m_selected.clear();
}

void SkipObjectDialog::select(const std::string& name)
{
    const auto object = std::find_if(m_print.objects.begin(), m_print.objects.end(), [&name](const PrintedObject& o) { return o.name == name; });
    if (object == m_print.objects.end())
        return;
    m_selected = object->skipped ? std::string() : name;
    m_outcome.clear();
    update();
}

void SkipObjectDialog::skip_selected()
{
    // The window goes on reading the printer behind the question, so what was chosen is kept here.
    const int index = selected_index();
    if (index < 0)
        return;
    const std::string  name  = m_selected;
    const wxString     label = this->label(index);
    const ObjectsPrint seen  = m_print;
    MessageDialog ask(this, format_wxstr(_L("Skip \"%1%\"?\n\nThe printer stops printing it and goes on with the other objects. This can't be undone."), label),
                      _L("Skip Object"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING);
    ask.SetButtonLabel(wxID_YES, _L("Skip"));
    ask.SetButtonLabel(wxID_NO, _L("Cancel"), true);
    if (wxWindow* yes = ask.FindWindow(wxID_YES))
        yes->SetName(user_only);
    if (ask.ShowModal() != wxID_YES)
        return;

    m_skipping = true;
    in_background(
        [host = m_host, seen, name]() {
            Reply reply;
            reply.result = host.skip_object(seen, name, reply.print, reply.check, reply.error);
            reply.ok     = reply.result != Moonraker::SkipResult::Refused;
            return reply;
        },
        [this, label](const Reply& reply) {
            m_skipping = false;
            if (reply.ok)
                show(reply);
            switch (reply.result) {
            case Moonraker::SkipResult::Skipped:
                m_outcome = format_wxstr(_L("The printer is skipping \"%1%\"."), label);
                break;
            case Moonraker::SkipResult::Refused:
                m_outcome = format_wxstr(_L("\"%1%\" was not skipped: %2%"), label, from_u8(reply.error));
                break;
            case Moonraker::SkipResult::Unconfirmed:
                m_outcome = format_wxstr(_L("The printer hasn't confirmed it is skipping \"%1%\". It may do so once it has finished what it is "
                                            "doing. Check here before you try again."), label);
                break;
            case Moonraker::SkipResult::NotSent:
                switch (reply.check) {
                case SkipObjectCheck::NotRunning:
                case SkipObjectCheck::OtherJob: m_outcome = _L("Nothing was skipped: that print has ended."); break;
                case SkipObjectCheck::AlreadySkipped: m_outcome = format_wxstr(_L("\"%1%\" is already skipped."), label); break;
                case SkipObjectCheck::LastObject: m_outcome = _L("Nothing was skipped: it is the only object left. Cancel the print instead."); break;
                default: m_outcome = format_wxstr(_L("\"%1%\" can't be skipped from here. Use the printer's own page or screen."), label); break;
                }
                break;
            }
        });
}

int SkipObjectDialog::selected_index() const
{
    const auto& objects = m_print.objects;
    const auto  found   = std::find_if(objects.begin(), objects.end(), [this](const PrintedObject& o) { return o.name == m_selected; });
    return found == objects.end() ? -1 : int(found - objects.begin());
}

wxString SkipObjectDialog::label(int index, const wxString& state) const
{
    return wxString::Format("%d. ", index + 1) + (state.empty() ? state : state + " ") + from_u8(printed_object_label(m_print.objects[index].name));
}

void SkipObjectDialog::update()
{
    const auto& objects = m_print.objects;
    const auto  left    = std::count_if(objects.begin(), objects.end(), [](const PrintedObject& o) { return !o.skipped; });
    const int   index   = selected_index();

    // Why nothing can be chosen, if so
    wxString message;
    if (!m_read && !m_error.empty())
        message = format_wxstr(_L("Tinman can't read the printer: %1%"), from_u8(m_error).Trim(false));
    else if (!m_read)
        message = _L("Reading the print's objects...");
    else if (!m_print.running)
        message = _L("The printer isn't printing.");
    else if (!m_print.supported)
        message = _L("This printer can't skip objects: its Klipper configuration has no [exclude_object] section.");
    else if (objects.empty())
        // TRN "Exclude objects" is a process setting.
        message = _L("This job doesn't name its objects, so none can be skipped. Turn on Exclude objects in the process settings before you "
                     "slice the next one.");
    else if (left < 2)
        message = _L("Only one object is left. To stop it, cancel the print.");
    const bool can_choose = message.empty();
    if (m_skipping)
        message = _L("Asking the printer to skip it...");
    else if (!m_outcome.empty())
        message = can_choose ? m_outcome : m_outcome + "\n" + message;
    else if (can_choose)
        message = index < 0 ? _L("Choose the object that failed, on the map or in the list.") : format_wxstr(_L("Chosen: \"%1%\"."), label(index));
    if (m_shown != message) {
        m_shown = message;
        m_message->SetLabelText(message);
        m_message->Wrap(m_message->GetSize().x);
    }

    wxArrayString names;
    // The state comes before the name, which may be too long for the list.
    for (size_t i = 0; i < objects.size(); ++i)
        names.Add(label(int(i), objects[i].skipped ? _L("(skipped)") : objects[i].printing ? _L("(printing now)") : wxString()));
    m_list->set(names, index);
    m_map->set(objects, index);
    m_skip->Enable(can_choose && index >= 0 && !m_skipping);
}

}} // namespace Slic3r::GUI
