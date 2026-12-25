#ifndef slic3r_Moonraker_hpp_
#define slic3r_Moonraker_hpp_

#include <string>
#include <wx/string.h>
#include <wx/arrstr.h>

#include "PrintHost.hpp"

class wxArrayString;


namespace Slic3r {

class DynamicPrintConfig;
class Http;
struct QidiBoxState;
struct SnapmakerHeadState;

// Moonraker is the JSON / WebSocket gateway that ships in front of Klipper
// (and on Klipper-API-compatible firmwares like the Prusa-Firmware-Buddy
// Buddy-Klipper fork). REST shape differs from OctoPrint: distinct paths,
// JSON body for print/start, {"result":...}/{"error":...} envelope (except the
// upload reply, which is a bare object).
//
// Endpoints used:
//   GET  /server/info                      -- connection test, reads klippy_state
//   POST /server/files/upload (multipart)  -- upload gcode (form fields: file, root, print,
//                                             plateindex)
//   GET  /server/files/config/officiall_filas_list.cfg, /printer/objects/query
//                                          -- read a QIDI Box (QidiBox.hpp)
//   POST /printer/gcode/script (json)      -- saves a QIDI job's Box slots before it starts
//   POST /printer/print/start (json)       -- filename and optional 1-based plateindex for 3MF
//
// Auth: Send X-Api-Key when `printhost_apikey` is non-empty. Without a key,
// requests rely on Moonraker's `[authorization] trusted_clients`; `force_logins`
// overrides trusted-client access when enabled and at least one user exists.
// HTTP Basic / Digest credentials are not sent.
class Moonraker : public PrintHost
{
public:
    Moonraker(DynamicPrintConfig *config);
    ~Moonraker() override = default;

    const char* get_name() const override;

    bool test(wxString &curl_msg) const override;
    wxString get_test_ok_msg() const override;
    wxString get_test_failed_msg(wxString &msg) const override;
    bool upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    bool has_auto_discovery() const override { return false; }
    bool can_test() const override { return true; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return PrintHostPostUploadAction::StartPrint; }
    std::string get_host() const override { return m_host; }
    bool get_storage(wxArrayString &storage_path, wxArrayString &storage_name) const override;
    const std::string& get_apikey() const { return m_apikey; }
    const std::string& get_cafile() const { return m_cafile; }
    // Reads a QIDI Box: the printer's filament list, then the Box's saved variables and slot sensors.
    bool read_qidi_box(QidiBoxState& box, std::string& error) const;
    // Reads a Snapmaker U1's print heads and its extruder map (print_task_config).
    bool read_snapmaker_heads(SnapmakerHeadState& state, std::string& error) const;

protected:
    std::string m_host;
    std::string m_apikey;
    std::string m_cafile;
    bool        m_ssl_revoke_best_effort;

    void set_auth(Http &http) const;
    std::string make_url(const std::string &path) const;
    // Runs Klipper commands, one per line, through /printer/gcode/script.
    bool run_gcode_script(wxString &error_msg, const std::string &script) const;
    // GETs `path` into `body`; false with `error` set when the printer doesn't answer 200.
    bool get_text(const std::string &path, std::string &body, std::string &error) const;
    bool start_print(wxString &error_msg, const std::string &filename, const std::string &plateindex) const;
};

}

#endif
