#ifndef slic3r_PrintHostSendDialog_hpp_
#define slic3r_PrintHostSendDialog_hpp_

#include <atomic>
#include <map>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <boost/filesystem/path.hpp>

#include <wx/colour.h>
#include <wx/string.h>
#include <wx/event.h>
#include <wx/dialog.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>

#include "GUI_Utils.hpp"
#include "MsgDialog.hpp"
#include "../Utils/PrintHost.hpp"
#include "../Utils/Flashforge.hpp"
#include "../Utils/QidiBox.hpp"
#include "../Utils/SnapmakerHeads.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectTask.hpp"
class wxButton;
class wxTextCtrl;
class wxComboBox;
class ComboBox;
class wxDataViewListCtrl;
class wxFlexGridSizer;
class wxStaticBox;
class wxStaticText;
class wxWrapSizer;
class CheckBox;

namespace Slic3r { namespace GUI { class BitmapComboBox; } }

namespace Slic3r {

struct CrealityPrinterInfo;

namespace GUI {

class PrintHostSendDialog : public GUI::MsgDialog
{
public:
    PrintHostSendDialog(const boost::filesystem::path &path, PrintHostPostUploadActions post_actions, const wxArrayString& groups, const wxArrayString& storage_paths, const wxArrayString& storage_names, bool switch_to_device_tab);
    virtual ~PrintHostSendDialog() {}
    boost::filesystem::path filename() const;
    PrintHostPostUploadAction post_action() const;
    std::string group() const;
    std::string storage() const;
    bool switch_to_device_tab() const {return m_switch_to_device_tab;}

    virtual void EndModal(int ret) override;
    virtual void init();
    virtual std::map<std::string, std::string> extendedInfo() const { return {}; }
    // A line shown above the file name, e.g. the materials a job needs. Call before init().
    void set_note(const wxString &note) { m_note = note; }

protected:
    wxTextCtrl *txt_filename;
    wxComboBox *combo_groups;
    wxComboBox* combo_storage;
    PrintHostPostUploadAction post_upload_action;
    wxString    m_valid_suffix;
    wxString    m_preselected_storage;
    wxArrayString m_paths;
    bool m_switch_to_device_tab;

    boost::filesystem::path m_path;
    PrintHostPostUploadActions m_post_actions;
    wxArrayString m_storage_names;
    wxString      m_note;
};


class PrintHostQueueDialog : public DPIDialog
{
public:
    class Event : public wxEvent
    {
    public:
        size_t job_id;
        int progress = 0;    // in percent
        wxString tag;
        wxString status;

        Event(wxEventType eventType, int winid, size_t job_id);
        Event(wxEventType eventType, int winid, size_t job_id, int progress);
        Event(wxEventType eventType, int winid, size_t job_id, wxString error);
        Event(wxEventType eventType, int winid, size_t job_id, wxString tag, wxString status);

        virtual wxEvent *Clone() const;
    };


    PrintHostQueueDialog(wxWindow *parent);

    void append_job(const PrintHostJob &job);
    // The host and file name of every job that is waiting or uploading. `skip_starting` leaves out the
    // jobs JobStatus::starting describes: the printer goes on with them if Tinman closes.
    void get_active_jobs(std::vector<std::pair<std::string, std::string>>& ret, bool skip_starting = false);
    bool has_active_job(const std::string &host);
    // Every job as the list shows it, oldest first, for the assistant tools. `state` is queued,
    // uploading, error, cancelling, cancelled or completed; `status` is the list's text for it, such as
    // a host's own status line. `starting` marks an uploading job whose file is stored and whose print
    // start was sent: the host is only watching the printer prepare it.
    struct JobStatus
    {
        std::string state, host, file, error, status;
        int         progress = 0;
        bool        starting = false;
    };
    std::vector<JobStatus> job_statuses();

    virtual bool Show(bool show = true) override
    {
        if(!show)
            save_user_data(UDT_SIZE | UDT_POSITION | UDT_COLS);
        const bool changed = DPIDialog::Show(show);
        // Tinman: opening the queue again brings it to the front instead of leaving it behind.
        if (show)
            Raise();
        return changed;
    }
protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;
    void on_sys_color_changed() override;

private:
    enum Column {
        COL_ID,
        COL_PROGRESS,
        COL_STATUS,
        COL_HOST,
        COL_SIZE,
        COL_FILENAME,
        COL_ERRORMSG
    };

    enum JobState {
        ST_NEW,
        ST_PROGRESS,
        ST_ERROR,
        ST_CANCELLING,
        ST_CANCELLED,
        ST_COMPLETED,
    };

    enum { HEIGHT = 60, WIDTH = 30, SPACING = 5 };

    enum UserDataType{
        UDT_SIZE = 1,
        UDT_POSITION = 2,
        UDT_COLS = 4
    };

    wxButton *btn_cancel;
    wxButton *btn_error;
    wxDataViewListCtrl *job_list;
    // Note: EventGuard prevents delivery of progress evts to a freed PrintHostQueueDialog
    EventGuard on_progress_evt;
    EventGuard on_error_evt;
    EventGuard on_cancel_evt;
    EventGuard on_info_evt;

    JobState get_state(int idx);
    void set_state(int idx, JobState);
    bool is_starting(int idx);
    // Cancel was pressed on a job whose print start was already sent.
    void ask_stop_print(size_t job_id);
    void on_list_select();
    void on_progress(Event&);
    void on_error(Event&);
    void on_cancel(Event&);
    void on_info(Event&);
    // Shows each waiting job's place in its printer's queue, here and in its notification.
    void update_queue_positions();
    // This vector keep adress and filename of uploads. It is used when checking for running uploads during exit.
    std::vector<std::pair<std::string, std::string>> upload_names;
    // Tinman: jobs whose print start was sent, and whether the host has reported on the printer since.
    std::map<size_t, bool> m_starts;
    bool m_asking_stop = false;
    void save_user_data(int);
    bool load_user_data(int, std::vector<int>&);
};

class ElegooPrintHostSendDialog : public PrintHostSendDialog
{
public:
    ElegooPrintHostSendDialog(const boost::filesystem::path& path,
                              PrintHostPostUploadActions     post_actions,
                              const wxArrayString&           groups,
                              const wxArrayString&           storage_paths,
                              const wxArrayString&           storage_names,
                              bool                           switch_to_device_tab);

    virtual void EndModal(int ret) override;
    int          timeLapse() const { return m_timeLapse; }
    int          heatedBedLeveling() const { return m_heatedBedLeveling; }
    BedType      bedType() const { return m_BedType; }

    virtual void                               init() override;
    virtual std::map<std::string, std::string> extendedInfo() const override
    {
        return {{"bedType", std::to_string(static_cast<int>(m_BedType))},
                {"timeLapse", std::to_string(m_timeLapse)},
                {"heatedBedLeveling", std::to_string(m_heatedBedLeveling)}};
    }

private:
    BedType appBedType() const;
    void    refresh();

    const char* CONFIG_KEY_UPLOADANDPRINT    = "elegoolink_upload_and_print";
    const char* CONFIG_KEY_TIMELAPSE         = "elegoolink_timelapse";
    const char* CONFIG_KEY_HEATEDBEDLEVELING = "elegoolink_heated_bed_leveling";
    const char* CONFIG_KEY_BEDTYPE           = "elegoolink_bed_type";

private:
    wxStaticText* warning_text{nullptr};
    wxBoxSizer*   uploadandprint_sizer{nullptr};

    int     m_timeLapse;
    int     m_heatedBedLeveling;
    BedType m_BedType;
};

class CrealityPrintHostSendDialog : public PrintHostSendDialog
{
public:
    CrealityPrintHostSendDialog(const boost::filesystem::path& path,
                                PrintHostPostUploadActions     post_actions,
                                const wxArrayString&           groups,
                                const wxArrayString&           storage_paths,
                                const wxArrayString&           storage_names,
                                bool                           switch_to_device_tab,
                                PrintHost*                     printhost,
                                std::vector<int>               used_filaments,
                                std::string                    start_cfs_slot = {});
    ~CrealityPrintHostSendDialog() override;

    virtual void                               init() override;
    virtual std::map<std::string, std::string> extendedInfo() const override;

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    static constexpr const char* CONFIG_KEY_ENABLESELFTEST = "crealityprint_enable_self_test";

    void show_printer(const CrealityPrinterInfo& info);
    void show_read_failure(const wxString& message);
    void end_read();
    void fit_content();
    void add_printer_box(const CrealityPrinterInfo& info);
    // Turns Upload and Print off while a row has no slot, and says why.
    void update_state();
    void set_notice(const wxString& text);

    bool        m_enableSelfTest;
    PrintHost*  m_printhost;
    wxStaticText* m_status_label{nullptr};
    wxStaticBox*  m_printer_box{nullptr};
    wxStaticBoxSizer* m_group_sizer{nullptr};
    wxStaticText* m_notice{nullptr};
    std::shared_ptr<std::atomic<bool>> m_alive{std::make_shared<std::atomic<bool>>(true)};

    struct SlotInfo {
        std::string tool_id;   // e.g. "T1A"
        std::string type;      // e.g. "PLA"
        std::string color;     // e.g. "#ffffff"
        int         box_id;
        int         material_id;
    };
    std::vector<SlotInfo>   m_printer_slots;           // The loaded CFS slots, and the spool holder
    std::vector<int>        m_row_filaments;           // One per row: the 0-based project filament it maps
    std::vector<std::string> m_gcode_filament_types;   // One per row: that filament's material
    std::vector<BitmapComboBox*> m_slot_combos;        // One per row
    std::vector<int>        m_used_filaments; // 0-based filaments the sliced plate prints with; empty if unknown
    std::string             m_start_cfs_slot; // The slot the job's start G-code loads itself, e.g. "T1A"; empty if none
};

// Upload and Print for a QIDI printer with a Box. A job names tools, and the printer loads the slot each tool's saved
// variable names, so the dialog shows a slot for each tool the job loads, and the upload saves those slots on the
// printer before it starts the print (QIDI_BOX_SCRIPT_KEY), as QIDI Studio does.
class QidiPrintHostSendDialog : public PrintHostSendDialog
{
public:
    QidiPrintHostSendDialog(const boost::filesystem::path& path,
                            PrintHostPostUploadActions     post_actions,
                            const wxArrayString&           groups,
                            const wxArrayString&           storage_paths,
                            const wxArrayString&           storage_names,
                            bool                           switch_to_device_tab,
                            PrintHost*                     printhost,
                            std::vector<int>               used_filaments,
                            std::string                    gcode_path);
    ~QidiPrintHostSendDialog() override;

    void                               init() override;
    std::map<std::string, std::string> extendedInfo() const override;

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    struct ReadResult
    {
        bool             ok = false;
        std::string      error;
        QidiBoxState     box;
        QidiGcodeStart   start; // What the sliced G-code asks of the Box
    };

    void show_box(const ReadResult& result);
    void add_box_rows(const std::vector<int>& tools, int first_tool);
    bool external_selected() const;
    void update_state();
    void set_notice(const wxString& text);
    void fit_content();

    PrintHost*                   m_printhost;
    std::vector<int>             m_used_filaments; // 0-based filaments the sliced plate prints with; empty if unknown
    std::string                  m_gcode_path;     // The sliced G-code, to read the tools it loads; empty if none
    QidiBoxState                 m_box;
    std::vector<int>             m_row_tools;      // The tool of each row
    std::vector<std::string>     m_row_types;      // The material of each row's filament; empty if not known
    std::vector<BitmapComboBox*> m_slot_combos;    // One per row: an item per Box slot, then the external spool
    std::vector<bool>            m_row_fixed;      // Rows shown only: the printer picks or keeps their slots
    std::string                  m_printer_material; // The job's MATERIAL= when the printer picks tool 0's slot from it
    bool                         m_mapping_shown{false};
    wxStaticText*                m_status_label{nullptr};
    wxStaticText*                m_notice{nullptr};
    wxStaticBox*                 m_box_frame{nullptr};
    std::shared_ptr<std::atomic<bool>> m_alive{std::make_shared<std::atomic<bool>>(true)};
};

// Tinman: Upload and Print for a Snapmaker U1. It reads what each print head holds, picks a head for each filament the
// plate prints with, and has the upload set the printer's extruder map to those heads before it starts the print.
class SnapmakerPrintHostSendDialog : public PrintHostSendDialog
{
public:
    SnapmakerPrintHostSendDialog(const boost::filesystem::path& path,
                                 PrintHostPostUploadActions     post_actions,
                                 const wxArrayString&           groups,
                                 const wxArrayString&           storage_paths,
                                 const wxArrayString&           storage_names,
                                 bool                           switch_to_device_tab,
                                 PrintHost*                     printhost,
                                 std::vector<int>               used_filaments);
    ~SnapmakerPrintHostSendDialog() override;

    void                               init() override;
    std::map<std::string, std::string> extendedInfo() const override;

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    struct ReadResult
    {
        bool               ok = false;
        std::string        error;
        SnapmakerHeadState heads;
    };

    void                             show_heads(const ReadResult& result);
    void                             update_state();
    void                             set_notice(const wxString& text);
    void                             fit_content();
    std::vector<std::pair<int, int>> tool_heads() const; // Each row's tool and the head picked for it; -1 if none

    PrintHost*                   m_printhost;
    std::vector<int>             m_used_filaments; // 0-based filaments the sliced plate prints with; empty if unknown
    SnapmakerHeadState           m_heads;
    std::vector<int>             m_head_choices;   // The head of each list item: the loaded heads
    std::vector<int>             m_row_tools;      // The tool of each row: its filament, as the U1's G-code numbers them
    std::vector<std::string>     m_row_types;      // The material of each row's filament
    std::vector<BitmapComboBox*> m_head_combos;
    bool                         m_mapping_shown{false};
    wxStaticText*                m_status_label{nullptr};
    wxStaticText*                m_notice{nullptr};
    std::shared_ptr<std::atomic<bool>> m_alive{std::make_shared<std::atomic<bool>>(true)};
};

class FlashforgePrintHostSendDialog : public PrintHostSendDialog
{
public:
    FlashforgePrintHostSendDialog(const boost::filesystem::path&  path,
                                  PrintHostPostUploadActions      post_actions,
                                  const wxArrayString&            groups,
                                  const wxArrayString&            storage_paths,
                                  const wxArrayString&            storage_names,
                                  bool                            switch_to_device_tab,
                                  const Slic3r::Flashforge*       host,
                                  bool                            supports_material_station,
                                  std::vector<Slic3r::FlashforgeMaterialSlot> slots,
                                  const std::vector<FilamentInfo>& project_filaments,
                                  bool                            manual_filament_change);

    virtual void init() override;
    virtual void EndModal(int ret) override;
    virtual std::map<std::string, std::string> extendedInfo() const override;

private:
    struct MappingRow {
        int       tool_id {-1};
        wxWindow* card {nullptr};
    };

    void load_slots();
    bool ensure_slots_loaded(bool force_reload = false);
    void rebuild_mapping_rows();
    void auto_assign_mappings();
    void refresh_mapping_card(MappingRow& row);
    void sync_mapping_section_visibility();
    const Slic3r::FlashforgeMaterialSlot* find_slot_by_id(const std::string& slot_id_text) const;
    const FilamentInfo* find_filament_by_tool_id(int tool_id) const;
    bool slot_matches_filament(const Slic3r::FlashforgeMaterialSlot& slot, const FilamentInfo& filament) const;
    bool validate_before_close();
    std::string normalize_material(const std::string& material) const;
    wxColour to_wx_colour(const std::string& color) const;

private:
    const Slic3r::Flashforge*        m_host {nullptr};
    std::vector<FilamentInfo>        m_project_filaments;
    std::vector<Slic3r::FlashforgeMaterialSlot> m_slots;
    std::vector<MappingRow>          m_mapping_rows;
    wxBoxSizer*                      m_flashforge_options_sizer {nullptr};
    wxBoxSizer*                      m_mapping_section_sizer {nullptr};
    wxWrapSizer*                     m_mapping_wrap_sizer {nullptr};
    wxStaticText*                    m_status_text {nullptr};
    ::CheckBox*                      m_checkbox_leveling {nullptr};
    ::CheckBox*                      m_checkbox_timelapse {nullptr};
    ::CheckBox*                      m_checkbox_ifs {nullptr};
    bool                             m_flow_calibration {false};
    bool                             m_leveling_before_print {true};
    bool                             m_time_lapse_video {false};
    bool                             m_use_material_station {false};
    bool                             m_supports_material_station {false};
    bool                             m_slots_loaded {false};
    bool                             m_manual_filament_change {false};

    const char* CONFIG_KEY_LEVELING  = "flashforge_leveling_before_print";
    const char* CONFIG_KEY_TIMELAPSE = "flashforge_timelapse_video";
    const char* CONFIG_KEY_IFS       = "flashforge_use_material_station";
};

wxDECLARE_EVENT(EVT_PRINTHOST_PROGRESS, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_ERROR, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_CANCEL, PrintHostQueueDialog::Event);
wxDECLARE_EVENT(EVT_PRINTHOST_INFO, PrintHostQueueDialog::Event);
}}

#endif
