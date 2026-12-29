#include "Moonraker.hpp"

#include <algorithm>
#include <chrono>
#include <exception>
#include <sstream>
#include <string>
#include <thread>

#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <wx/string.h>
#include <utility>
#include <wx/arrstr.h>

#include "PrintHost.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"
#include "Http.hpp"
#include "MoonrakerStorage.hpp"
#include "QidiBox.hpp"
#include "SkipObjects.hpp"
#include "SnapmakerHeads.hpp"

namespace pt = boost::property_tree;

namespace Slic3r {

Moonraker::Moonraker(DynamicPrintConfig *config)
    : m_host(config->opt_string("print_host"))
    , m_apikey(config->opt_string("printhost_apikey"))
    , m_cafile(config->opt_string("printhost_cafile"))
    , m_ssl_revoke_best_effort(config->opt_bool("printhost_ssl_ignore_revoke"))
{}

const char* Moonraker::get_name() const { return "Moonraker"; }

wxString Moonraker::get_test_ok_msg() const
{
    return _(L("Connection to Moonraker is working correctly."));
}

wxString Moonraker::get_test_failed_msg(wxString &msg) const
{
    return GUI::format_wxstr("%s: %s", _L("Could not connect to Moonraker"), msg);
}

std::string Moonraker::make_url(const std::string &path) const
{
    if (m_host.find("http://") == 0 || m_host.find("https://") == 0) {
        if (m_host.back() == '/')
            return (boost::format("%1%%2%") % m_host % path).str();
        return (boost::format("%1%/%2%") % m_host % path).str();
    }
    return (boost::format("http://%1%/%2%") % m_host % path).str();
}

void Moonraker::set_auth(Http &http) const
{
    if (!m_apikey.empty())
        http.header("X-Api-Key", m_apikey);
    if (!m_cafile.empty())
        http.ca_file(m_cafile);
}

bool Moonraker::test(wxString &msg) const
{
    //ORCA: Moonraker's /server/info returns
    //          { "result": { "klippy_state": "ready|startup|shutdown|error|disconnected", ... } }
    //      We treat the connection as healthy as long as the envelope is valid and `klippy_state`
    //      is present — matching the OctoPrint/PrusaLink convention of "can I reach this host?".
    //      Klipper state (idle, error, etc.) is surfaced to the log but does not gate the test:
    //      buddy-fork firmwares legitimately report non-`ready` states at idle, and any real upload
    //      problem will surface a contextual error at upload() time anyway.
    const char *name = get_name();
    bool res = true;
    auto url = make_url("server/info");

    BOOST_LOG_TRIVIAL(info) << boost::format("%1%: Get server info at: %2%") % name % url;

    auto http = Http::get(std::move(url));
    set_auth(http);
    http.on_error([&](std::string body, std::string error, unsigned status) {
        BOOST_LOG_TRIVIAL(error) << boost::format("%1%: Error getting server info: %2%, HTTP %3%, body: `%4%`")
            % name % error % status % body;
        res = false;
        msg = format_error(body, error, status);
    })
    .on_complete([&](std::string body, unsigned) {
        BOOST_LOG_TRIVIAL(debug) << boost::format("%1%: /server/info body: %2%") % name % body;
        try {
            std::stringstream ss(body);
            pt::ptree ptree;
            pt::read_json(ss, ptree);

            const auto klippy_state = ptree.get_optional<std::string>("result.klippy_state");
            if (!klippy_state) {
                //ORCA: response wasn't shaped like a Moonraker /server/info reply — likely an OctoPrint
                //      or PrusaLink host the user mis-selected as Moonraker, or a totally different
                //      service. Treat as a connection failure with a clear hint.
                res = false;
                msg = _L("The host responded but it doesn't look like Moonraker (missing result.klippy_state).");
                return;
            }
            BOOST_LOG_TRIVIAL(info) << boost::format("%1%: klippy_state = %2%") % name % (*klippy_state);
        } catch (const std::exception &ex) {
            res = false;
            msg = GUI::format_wxstr(_L("Could not parse Moonraker server response: %s"), ex.what());
        }
    })
#ifdef WIN32
    .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
    .perform_sync();

    return res;
}

bool Moonraker::get_storage(wxArrayString &storage_path, wxArrayString &storage_name) const
{
    //ORCA: GET /server/files/roots enumerates Moonraker's storage roots (default "gcodes" plus any
    //      configured extras like "config", "logs", "timelapse"). Only roots with permissions
    //      including "rw" or "rwd" can receive uploads; we filter to those so the UI dropdown only
    //      offers usable destinations. The base class returns false (no per-host storage); returning
    //      true here populates the storage picker in PrintHostDialogs's send-to-print dialog.
    //      Failures (404 — older Moonraker, or a buddy-fork that doesn't implement the endpoint)
    //      gracefully degrade to false so upload() falls back to the hardcoded "gcodes" default.
    const char *name = get_name();
    bool got_any = false;
    auto url = make_url("server/files/roots");

    BOOST_LOG_TRIVIAL(info) << boost::format("%1%: Enumerating storage roots at: %2%") % name % url;

    auto http = Http::get(std::move(url));
    set_auth(http);
    http.on_error([&](std::string body, std::string error, unsigned status) {
        //ORCA: /server/files/roots is optional in the Moonraker spec and absent on older versions
        //      and slimmer shims (e.g. Prusa-Firmware-Buddy 0.8.x prusalink-shim returns 501). A
        //      missing endpoint here is benign — upload() silently falls back to the hardcoded
        //      "gcodes" root — so don't pollute the log at warning level for it. Other HTTP
        //      errors still warn.
        if (status == 404 || status == 501) {
            BOOST_LOG_TRIVIAL(debug) << boost::format("%1%: /server/files/roots not implemented (HTTP %2%); upload() will fall back to the \"gcodes\" root.")
                % name % status;
        } else {
            BOOST_LOG_TRIVIAL(warning) << boost::format("%1%: Could not enumerate roots: %2%, HTTP %3%, body: `%4%`")
                % name % error % status % body;
        }
    })
    .on_complete([&](std::string body, unsigned) {
        BOOST_LOG_TRIVIAL(debug) << boost::format("%1%: /server/files/roots body: %2%") % name % body;
        try {
            std::stringstream ss(body);
            pt::ptree ptree;
            pt::read_json(ss, ptree);
            const auto result_node = ptree.get_child_optional("result");
            if (!result_node)
                return;
            for (const auto &child : *result_node) {
                const std::string &root = child.second.get<std::string>("name", "");
                const std::string &perms = child.second.get<std::string>("permissions", "");
                // Only the virtual_sdcard's gcodes root is printable. Other writable
                // roots accept uploads, but Klippy cannot start files stored there.
                if (!MoonrakerStorage::is_printable_root(root, perms))
                    continue;
                storage_path.Add(wxString::FromUTF8(root));
                storage_name.Add(wxString::FromUTF8(root));
                got_any = true;
            }
        } catch (const std::exception &ex) {
            BOOST_LOG_TRIVIAL(warning) << boost::format("%1%: Could not parse roots: %2%") % name % ex.what();
        }
    })
#ifdef WIN32
    .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
    .perform_sync();

    return got_any;
}

bool Moonraker::start_print(wxString &error_msg, const std::string &filename, const std::string &plateindex) const
{
    //ORCA: A fallback start needs the same 1-based plateindex as the 3MF upload.
    //      `filename` is the item.path /server/files/upload returned (the storage-relative
    //      path inside `root`, no leading slash, with extension), or the original filename
    //      when the reply had none. Build the body via property_tree so that special characters
    //      in the filename (quotes, backslashes) are properly escaped.
    const char *name = get_name();
    bool res = true;
    auto url = make_url("printer/print/start");
    pt::ptree body_tree;
    body_tree.put("filename", filename);
    if (!plateindex.empty())
        body_tree.put("plateindex", plateindex);
    std::ostringstream body_ss;
    pt::write_json(body_ss, body_tree, /*pretty=*/false);
    std::string body = body_ss.str();

    BOOST_LOG_TRIVIAL(info) << boost::format("%1%: Starting print of %2% at %3%") % name % filename % url;

    auto http = Http::post(std::move(url));
    set_auth(http);
    http.header("Content-Type", "application/json")
        .set_post_body(body)
        .on_complete([&](std::string body, unsigned status) {
            BOOST_LOG_TRIVIAL(debug) << boost::format("%1%: print/start HTTP %2%: %3%") % name % status % body;
        })
        .on_error([&](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << boost::format("%1%: Error starting print at %2%: %3%, HTTP %4%, body: `%5%`")
                % name % url % error % status % body;
            res = false;
            error_msg = format_error(body, error, status);
        })
#ifdef WIN32
        .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
        .perform_sync();

    return res;
}

bool Moonraker::run_gcode_script(wxString &error_msg, const std::string &script, unsigned *http_status) const
{
    const char *name = get_name();
    bool res = true;
    auto url = make_url("printer/gcode/script");
    pt::ptree body_tree;
    body_tree.put("script", script);
    std::ostringstream body_ss;
    pt::write_json(body_ss, body_tree, /*pretty=*/false);

    BOOST_LOG_TRIVIAL(info) << boost::format("%1%: Running `%2%` at %3%") % name % script % url;

    auto http = Http::post(std::move(url));
    set_auth(http);
    http.header("Content-Type", "application/json")
        .set_post_body(body_ss.str())
        .timeout_connect(5)
        .timeout_max(30)
        .on_complete([&](std::string body, unsigned status) {
            BOOST_LOG_TRIVIAL(debug) << boost::format("%1%: gcode/script HTTP %2%: %3%") % name % status % body;
        })
        .on_error([&](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << boost::format("%1%: Error running G-code at %2%: %3%, HTTP %4%, body: `%5%`")
                % name % url % error % status % body;
            res = false;
            error_msg = format_error(body, error, status);
            if (http_status != nullptr)
                *http_status = status;
        })
#ifdef WIN32
        .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
        .perform_sync();

    return res;
}

bool Moonraker::get_text(const std::string &path, std::string &body, std::string &error) const
{
    bool ok   = false;
    auto http = Http::get(make_url(path));
    set_auth(http);
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string reply, unsigned status) {
            ok = status == 200;
            if (ok)
                body = std::move(reply);
            else
                error = "HTTP error: " + std::to_string(status);
        })
        .on_error([&](std::string, std::string err, unsigned status) {
            error = status > 0 ? err + " (HTTP " + std::to_string(status) + ")" : err;
        })
#ifdef WIN32
        .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
        .perform_sync();
    return ok;
}

bool Moonraker::read_snapmaker_heads(SnapmakerHeadState &state, std::string &error) const
{
    std::string body;
    return get_text(snapmaker_heads_query_path(), body, error) && parse_snapmaker_heads(body, state, error);
}

bool Moonraker::read_printed_objects(ObjectsPrint &print, std::string &error) const
{
    std::string body;
    return get_text(printed_objects_query_path(), body, error) && parse_printed_objects(body, print, error);
}

bool Moonraker::can_set_slots(wxString &reason) const
{
    ObjectsPrint print;
    std::string  error;
    if (!read_printed_objects(print, error)) {
        reason = GUI::format_wxstr(_L("Tinman couldn't read whether the printer is printing: %s."), GUI::from_u8(error));
        return false;
    }
    if (print.running)
        // TRN %s is the file name of the job the printer is running.
        reason = GUI::format_wxstr(_L("The printer is still busy with another job (%s), so this job's filament slots can't be set."),
                                   GUI::from_u8(print.filename));
    return !print.running;
}

Moonraker::SkipResult Moonraker::skip_object(
    const ObjectsPrint &seen, const std::string &name, ObjectsPrint &now, SkipObjectCheck &check, std::string &error) const
{
    if (!read_printed_objects(now, error))
        return SkipResult::Refused;
    check = check_skip_object(seen, now, name);
    if (check != SkipObjectCheck::Ok)
        return SkipResult::NotSent;

    wxString   script_msg;
    unsigned   status = 0;
    const bool sent   = run_gcode_script(script_msg, skip_object_script(name), &status);
    // A gateway's timeout, or no reply at all, doesn't say whether Klipper has the command.
    if (!sent && status != 0 && status != 502 && status != 504) {
        error = GUI::into_u8(script_msg);
        return SkipResult::Refused;
    }
    // Klipper renews its status a few times a second.
    for (int attempt = 0; attempt < 5; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        ObjectsPrint latest;
        std::string  read_error;
        if (!read_printed_objects(latest, read_error))
            continue;
        now = std::move(latest);
        if (std::any_of(now.objects.begin(), now.objects.end(), [&name](const PrintedObject &o) { return o.name == name && o.skipped; }))
            return SkipResult::Skipped;
    }
    return SkipResult::Unconfirmed;
}

bool Moonraker::read_qidi_box(QidiBoxState &box, std::string &error) const
{
    // Without the filament list, slots named by number show as PLA, as in the Device tab's sync.
    std::string list_body;
    QidiFilamentList list;
    if (get_text("server/files/config/officiall_filas_list.cfg", list_body, error))
        list = parse_qidi_filament_list(list_body);
    else {
        BOOST_LOG_TRIVIAL(warning) << boost::format("%1%: Could not read the QIDI filament list: %2%") % get_name() % error;
        error.clear();
    }

    std::string status_body;
    if (!get_text(qidi_box_query_path(), status_body, error))
        return false;
    return parse_qidi_box_status(status_body, list, box, error);
}

bool Moonraker::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn info_fn) const
{
    // POST /server/files/upload with `print=true` so Moonraker starts the print
    // itself (issue #14945). It reports back in two fields: print_started when it
    // began the print immediately, print_queued when it could not start it (Klippy
    // not ready, or another print running) but put the job in its queue
    // ([file_manager] queue_gcode_uploads). That covers the power-on case: a
    // [power <device>] section with on_when_job_queued switches the printer on, and
    // with [job_queue] load_on_startup the queue runs the job once Klippy is READY.
    // Either flag means Moonraker owns the print and we must NOT issue our own
    // /printer/print/start. When both are false (no job queue, a non-G-code upload,
    // or a server that ignores `print`) we fall back to the explicit start below.
    wxString test_msg;
    if (!test(test_msg)) {
        error_fn(std::move(test_msg));
        return false;
    }

    const char *name = get_name();
    const auto upload_filename = upload_data.upload_path.filename();
    const auto upload_parent_path = upload_data.upload_path.parent_path();
    // Moonraker may advertise several writable roots, but only the virtual_sdcard's
    // gcodes root can be started as a print. Ignore stale UI preferences that point
    // at config, timelapse, or another non-printable root.
    const std::string root = MoonrakerStorage::print_root(upload_data.storage);
    if (!upload_data.storage.empty() && upload_data.storage != root) {
        BOOST_LOG_TRIVIAL(warning) << boost::format(
            "%1%: Ignoring non-printable Moonraker storage root `%2%`; uploading to `%3%` instead")
            % get_name() % upload_data.storage % root;
    }

    const bool want_start = upload_data.post_action == PrintHostPostUploadAction::StartPrint;
    // Tinman: a QIDI job's Box slots are saved on the printer just before it starts (QidiPrintHostSendDialog), so the
    // upload must not start it: Moonraker would start it before the slots are saved.
    const std::string box_script = want_start ? upload_data.extended(QIDI_BOX_SCRIPT_KEY) : std::string();
    // Tinman: likewise a Snapmaker U1 job's extruder map (SnapmakerPrintHostSendDialog), which is read back before the
    // print starts.
    const std::string map_script = want_start ? upload_data.extended(SNAPMAKER_EXTRUDER_MAP_KEY) : std::string();
    const bool        sets_slots = !box_script.empty() || !map_script.empty();
    // Tinman: they are only sent to a printer that isn't printing. A QIDI saves slots during a print, and the running job's
    // next filament change would load them; a U1 refuses a new map.
    if (wxString busy_msg; sets_slots && !can_set_slots(busy_msg)) {
        error_fn(GUI::format_wxstr(_L("%s Nothing was sent."), busy_msg));
        return false;
    }

    std::string url = make_url("server/files/upload");
    bool result = true;
    std::string uploaded_path;
    bool moonraker_started_print = false;

    //ORCA: gcode inside a .gcode.3mf is index-coded (Metadata/plate_<N>.gcode), so the upload names the
    //      plate via a 1-based `plateindex` (set only in the .3mf path, see Plater::send_gcode_legacy);
    //      servers that don't use it ignore the unknown form field.
    const std::string plateindex = upload_data.extended("plateindex");

    BOOST_LOG_TRIVIAL(info) << boost::format("%1%: Uploading file %2% to %3% (root=%4%, filename=%5%, plateindex=%6%, start_print=%7%)")
        % name
        % upload_data.source_path
        % url
        % root
        % upload_filename.string()
        % (plateindex.empty() ? "-" : plateindex)
        % (want_start ? "true" : "false");

    auto http = Http::post(std::move(url));
    set_auth(http);
    http.form_add("root", root);
    if (!plateindex.empty())
        http.form_add("plateindex", plateindex);
    http.form_add("print", want_start && !sets_slots ? "true" : "false");
    http.form_add_file("file", upload_data.source_path.string(), upload_filename.string())
        .monitor_upload(name, UploadStallTimeout, UploadReplyTimeout)
        .on_complete([&](std::string body, unsigned status) {
            BOOST_LOG_TRIVIAL(debug) << boost::format("%1%: upload HTTP %2%: %3%") % name % status % body;
            try {
                std::stringstream ss(body);
                pt::ptree ptree;
                pt::read_json(ss, ptree);

                //ORCA: unlike the other endpoints (compare result.klippy_state in test()), the upload
                //      answers with a bare object, not a {"result": ...} envelope: Moonraker's
                //      FileUploadHandler writes finalize_upload()'s dict straight to the response, so
                //      item, print_started and print_queued are top-level. Reading them under result.
                //      silently took the fallbacks below on every upload.
                //ORCA: Moonraker confirms the storage-relative path in item.path. We pass exactly
                //      that string to /printer/print/start so any server-side renaming (.ufp stored as
                //      .gcode, surrounding whitespace and leading slashes stripped) is respected.
                // Tinman: MoonrakerStorage::uploaded_path also accepts a result-wrapped item (some
                //         Moonraker-compatible servers), so either server-provided path is respected.
                uploaded_path = MoonrakerStorage::uploaded_path(ptree, upload_filename.string());
                if (!ptree.get_optional<std::string>("result.item.path") &&
                    !ptree.get_optional<std::string>("item.path")) {
                    //ORCA: fallback if the server response omits item.path (older Moonraker, or
                    //      a buddy-fork that returns a slimmer envelope). Use the original filename.
                    BOOST_LOG_TRIVIAL(warning) << boost::format(
                        "%1%: upload response missing item.path, falling back to original filename `%2%`")
                        % name % uploaded_path;
                }
                moonraker_started_print = ptree.get<bool>("print_started", false) ||
                                          ptree.get<bool>("print_queued", false);
            } catch (const std::exception &ex) {
                BOOST_LOG_TRIVIAL(warning) << boost::format(
                    "%1%: could not parse upload response (%2%); falling back to original filename")
                    % name % ex.what();
                uploaded_path = upload_filename.string();
            }
        })
        .on_error([&](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << boost::format("%1%: Error uploading to %2%: %3%, HTTP %4%, body: `%5%`")
                % name % url % error % status % body;
            error_fn(format_error(body, error, status));
            result = false;
        })
        .on_progress([&](Http::Progress progress, bool &cancel) {
            progress_fn(std::move(progress), cancel);
            if (cancel) {
                BOOST_LOG_TRIVIAL(info) << name << ": Upload canceled";
                result = false;
            }
        })
#ifdef WIN32
        .ssl_revoke_best_effort(m_ssl_revoke_best_effort)
#endif
        .perform_sync();

    if (!result)
        return false;

    // A job can have started during the upload.
    if (wxString busy_msg; sets_slots && !can_set_slots(busy_msg)) {
        error_fn(GUI::format_wxstr(_L("%s The file was uploaded, but the print was not started."), busy_msg));
        return false;
    }

    if (!box_script.empty()) {
        wxString script_msg;
        if (!run_gcode_script(script_msg, box_script)) {
            error_fn(GUI::format_wxstr(_L("The file was uploaded, but the QIDI Box slots could not be set, so the print was "
                                          "not started: %s"), script_msg));
            return false;
        }
    }

    if (!map_script.empty()) {
        wxString script_msg;
        if (!run_gcode_script(script_msg, map_script)) {
            // TRN Snapmaker U1 upload. The extruder map says which print head prints each of the job's filaments.
            error_fn(GUI::format_wxstr(_L("The file was uploaded, but the U1's extruder map could not be set, so the print was "
                                          "not started: %s"), script_msg));
            return false;
        }
        SnapmakerHeadState heads;
        std::string        read_error;
        if (!read_snapmaker_heads(heads, read_error) ||
            !snapmaker_extruder_map_matches(heads.extruder_map, parse_snapmaker_extruder_map_script(map_script))) {
            BOOST_LOG_TRIVIAL(error) << boost::format("%1%: The U1's extruder map didn't read back as set: %2%") % name % read_error;
            // TRN Snapmaker U1 upload
            error_fn(_L("The file was uploaded, but the U1 didn't report the extruder map it was given, so the print was not "
                        "started."));
            return false;
        }
    }

    // Fallback only when Moonraker neither started nor queued the print. If the
    // printer cannot start it, the error from this request is what the user sees.
    if (want_start && !uploaded_path.empty() && !moonraker_started_print) {
        wxString start_msg;
        if (!start_print(start_msg, uploaded_path, plateindex)) {
            error_fn(std::move(start_msg));
            return false;
        }
    }
    return true;
}

}
