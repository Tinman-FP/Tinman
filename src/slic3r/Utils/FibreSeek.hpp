#ifndef slic3r_FibreSeek_hpp_
#define slic3r_FibreSeek_hpp_

#include <functional>
#include <string>

#include <wx/string.h>

#include "Moonraker.hpp"
#include "PrintHost.hpp"

namespace Slic3r {

// Print host for the FibreSeek Seeker 3 continuous-fibre printer.
//
// The Seeker 3 runs Klipper behind Moonraker, so this reuses the Moonraker
// host's address and API-key handling and adds the checks a continuous-fibre
// job needs before it reaches the printer (see FibreSeekSendChecks.hpp):
//
//   1. the G-code is plain text sliced with a Seeker 3 profile;
//   2. the printer answers (GET /server/info) and reports its host name
//      (GET /printer/info); without one the send stops;
//   3. Klipper is ready and idle by the admission rules in
//      FibreSeekSendChecks.hpp (GET /printer/objects/query?webhooks&
//      print_stats&virtual_sdcard&pause_resume, GET /server/files/roots);
//   4. T0 and T1 carry the nozzles the job was sliced for
//      (GET /printer/objects/query?configfile=config);
//   5. the job goes up under a name unique to this send
//      (POST /server/files/upload with print=false and Moonraker's SHA-256
//      checksum), and the printer must report exactly that name, unstarted;
//   6. the stored copy is downloaded and compared byte for byte
//      (GET /server/files/gcodes/<name>);
//   7. for "Upload and print": idle and the host name are checked again, one
//      start request is sent (POST /printer/print/start, never retried) and
//      print_stats is watched until it reports "printing" for that file.
//      Only Moonraker's own 400/401/403/404 counts as "not started". A 5xx, a
//      proxy error or no reply may come after the printer took the start (the
//      Seeker 3 holds the request open while it prepares the job), so
//      print_stats is watched then too; only no confirmation is "outcome
//      unknown, check the printer". While print_stats reports "preprinting",
//      the watch runs longer;
//   8. if the user asks to stop that print while it is watched: one cancel
//      request (POST /printer/print/cancel, never retried), only to the same
//      printer and only while it is busy with this job. The print counts as
//      stopped once the printer reports itself idle by the rules in 3.
//
// Every request has a bounded timeout, follows no redirects (an API key or a
// start must not move to another host) and verifies TLS for https addresses.
// The upload queue's Cancel is honoured between all phases until the start
// request is dispatched; after that, the queue asks the user whether to stop
// the print (8.). Closing Tinman only stops the watching. Progress stays below
// 100% until the outcome is known. Only standard Moonraker endpoints are used.
class FibreSeek : public Moonraker
{
public:
    // Request timeouts in seconds, and how long to watch for the start.
    struct Timeouts
    {
        long connect     = 10;
        long query       = 30;
        long upload      = 30 * 60;
        long download    = 10 * 60;
        long start          = 30;
        int  start_watch    = 10 * 60; // preparing a fibre job (heating, levelling) takes minutes
        int  preprint_watch = 30 * 60; // while print_stats is "preprinting": the Seeker 3's takes 10-15 minutes
        int  poll_ms        = 2000;
        int  status_minute  = 60; // seconds per minute of the preparing time the queue shows
        int  take_watch     = 60; // stopping a print the printer has not shown any sign of yet
        int  stop_watch     = 3 * 60; // after the cancel request; a cancel while heating took about 20 s
    };

    explicit FibreSeek(DynamicPrintConfig *config) : Moonraker(config) {}
    ~FibreSeek() override = default;

    const char *get_name() const override;
    bool        test(wxString &msg) const override;
    wxString    get_test_ok_msg() const override;
    wxString    get_test_failed_msg(wxString &msg) const override;
    bool upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const override;
    // The Seeker 3 only prints from its G-code root.
    bool get_storage(wxArrayString &, wxArrayString &) const override { return false; }

    // Tests shorten these; the printer itself is not affected.
    void set_timeouts(const Timeouts &timeouts) { m_timeouts = timeouts; }

private:
    Timeouts m_timeouts;

    // Auth, CA file, TLS verification for https, no redirects, and timeouts.
    void prepare(Http &http, long timeout) const;
    // GET a Moonraker path. True only for HTTP 200; http_status is 0 when the
    // request got no HTTP answer. stop() is polled to cancel the request.
    bool get(const std::string &path, std::string &body, unsigned &http_status, wxString &error,
             const std::function<bool()> &stop) const;
    // GET /server/info answers like Moonraker. test() is this without a cancel.
    bool probe(wxString &msg, const std::function<bool()> &stop) const;
    // A job whose start request was sent.
    struct StartedJob
    {
        std::string remote_name;
        std::string identity; // the printer's host name
        std::string gcode_root;
        bool        taken = false; // the printer has reported preparing it
    };
    // Stops the print and waits until the printer is idle. Otherwise false, with the reason in `error`.
    // closing() is polled to give up.
    bool stop_started(const StartedJob &job, wxString &error, const std::function<bool()> &closing) const;
};

} // namespace Slic3r

#endif
