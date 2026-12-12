#ifndef slic3r_GUI_DropDown_hpp_
#define slic3r_GUI_DropDown_hpp_

#include <boost/date_time/posix_time/posix_time.hpp>
#include <wx/event.h>
#include <vector>
#include <cstddef>
#include <utility>
#include <wx/gdicmn.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <boost/date_time/posix_time/ptime.hpp>
#include <wx/dc.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include "../wxExtensions.hpp"
#include "StateHandler.hpp"
#include "PopupWindow.hpp"

class wxDC;
class wxWindow;

#define DD_NO_CHECK_ICON    0x0001
#define DD_NO_TEXT          0x0002
#define DD_STYLE_MASK       0x0003

#define DD_ITEM_STYLE_SPLIT_ITEM  0x0001 // ----text----, text with horizontal line arounds
#define DD_ITEM_STYLE_DISABLED    0x0002 // ----text----, text with horizontal line arounds
#define DD_ITEM_STYLE_DIMMED      0x0004 // gray text, but still selectable

wxDECLARE_EVENT(EVT_DISMISS, wxCommandEvent);
wxDECLARE_EVENT(EVT_DROPDOWN_ITEM_ACTION, wxCommandEvent);

// A row of a list filtered by a typed search (dropdown_filter_rows).
struct DropDownFilterRow
{
    enum Kind { Item, Heading, Group };
    Kind kind;
    int  item; // index of the item, of the heading, or for a group of its first match
};

class DropDown : public PopupWindow
{
public:
    struct Item
    {
        wxString text;
        wxString text_static_tips;// display static tips for TextInput.eg.PrinterInfoBox
        wxBitmap icon;
        wxBitmap icon_textctrl;// display icon for TextInput.eg.PrinterInfoBox
        wxBitmap action_icon;
        void *   data{nullptr};
        wxString group_key{};
        wxString group_label{};
        wxString alias{};
        wxString tip{};
        int      flag{0};
        int      style{ 0 };// the style of item
    };

private:
    std::vector<Item> &items;
    size_t             count = 0;
    wxString           group;
    bool               need_sync  = false;
    int                selection  = -1;
    int                hover_item = -1;

    DropDown * subDropDown { nullptr };
    DropDown * mainDropDown { nullptr };

    double radius = 0;
    bool   use_content_width = false;
    bool   limit_max_content_width = false;
    bool   align_icon        = false;
    bool   text_off          = false;

    wxSize textSize;
    wxSize iconSize;
    int    actionIconWidth = 0;
    wxSize rowSize;

    StateHandler state_handler;
    StateColor   text_color;
    StateColor   border_color;
    StateColor   selector_border_color;
    StateColor   selector_background_color;
    ScalableBitmap check_bitmap;
    ScalableBitmap arrow_bitmap;

    bool pressedDown = false;
    boost::posix_time::ptime dismissTime;
    wxPoint                  offset; // x not used
    wxPoint                  dragStart;

    // Type-to-filter. While `filter` holds text, row 0 shows it and the rows below are filterRows().
    bool                           searchable = false;
    wxString                       filter;
    std::vector<DropDownFilterRow> filter_rows;
    bool                           filter_stale = false;
    ScalableBitmap                 search_bitmap;

public:
    DropDown(std::vector<Item> &items);

    DropDown(wxWindow *parent, std::vector<Item> &items, long style = 0);

    void Create(wxWindow * parent, long style = 0);

public:
    void Invalidate(bool clear = false);

    int GetSelection() const { return selection; }

    void SetSelection(int n);

    wxString GetValue() const;
    void     SetValue(const wxString &value);

public:
    void SetCornerRadius(double radius);

    void SetBorderColor(StateColor const & color);

    void SetSelectorBorderColor(StateColor const & color);

    void SetTextColor(StateColor const &color);

    void SetSelectorBackgroundColor(StateColor const &color);

    void SetUseContentWidth(bool use, bool limit_max_content_width = false);

    void SetAlignIcon(bool align);

    // Typing into the open list filters it to the items that hold the typed words (the preset lists).
    void SetSearchable(bool searchable);
    // A key pressed while the list is open, from the list or its combo box, whichever has the keyboard.
    // True when the search used it. With nothing typed yet, only a character is used.
    bool HandleSearchKey(wxKeyEvent &event);  // wxEVT_KEY_DOWN
    bool HandleSearchChar(wxKeyEvent &event); // wxEVT_CHAR

public:
    void Rescale();

    bool HasDismissLongTime();

    void Popup(wxWindow *focus = nullptr) override;

protected:
    void Dismiss() override;

    void OnDismiss() override;

#ifdef __WXOSX__
    bool ProcessLeftDown(wxMouseEvent &event) override;
#endif

    bool ShouldDismissOnTopWindowDeactivate() override;

private:
    void paintEvent(wxPaintEvent& evt);
    void paintNow();

    void render(wxDC& dc);

    int hoverIndex();

    int selectedItem();
    std::pair<int, int> actionColumn() const;
    int rowAt(const wxPoint &pt) const;

    void setFilter(const wxString &text);
    void clearFilter();
    const std::vector<DropDownFilterRow> &filterRows();
    int  filterItem(int row);
    void moveFilterHover(int step);
    void choose();

    friend class ComboBox;
    void messureSize();
    void autoPosition();

    // some useful events
    void mouseDown(wxMouseEvent& event);
    void mouseReleased(wxMouseEvent &event);
    void mouseCaptureLost(wxMouseCaptureLostEvent &event);
    void mouseMove(wxMouseEvent &event);
    void mouseWheelMoved(wxMouseEvent &event);

    void sendDropDownEvent();
    void sendDropDownActionEvent(int index);


    DECLARE_EVENT_TABLE()
};

// The row under `pt`, a point in the client area (`client`) of a list of `rows` rows of `row_height`
// scrolled by `scroll_y` (0 or less), or -1 off the rows: past the list's sides, above or below it, or
// below its last row. On macOS the open list holds the mouse capture, so it sees the pointer outside
// itself too.
int dropdown_row_at(const wxPoint &pt, const wxSize &client, int scroll_y, int row_height, size_t rows);

// The rows of `items` that a typed `query` leaves: the items whose text holds every word of the query, in
// any order and case, in list order. A group's items (its side list when unfiltered) follow its label, where
// its first item is. A heading (DD_ITEM_STYLE_SPLIT_ITEM) or a group label is kept only above a match.
std::vector<DropDownFilterRow> dropdown_filter_rows(const std::vector<DropDown::Item> &items, const wxString &query);

#endif // !slic3r_GUI_DropDown_hpp_
