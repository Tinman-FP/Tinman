#include <catch2/catch_all.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <ios>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/buffer.hpp>
#include <boost/asio/buffers_iterator.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/core.hpp>
#include <boost/log/sinks/sync_frontend.hpp>
#include <boost/log/sinks/text_ostream_backend.hpp>
#include <boost/smart_ptr/make_shared_object.hpp>
#include <boost/smart_ptr/shared_ptr.hpp>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/Config.hpp"
#include "libslic3r/LifecycleEvents.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/PrintHost.hpp"
#include "slic3r/Utils/Flashforge.hpp"
#include "slic3r/Utils/QidiBox.hpp"
#include "slic3r/Utils/SkipObjects.hpp"
#include "slic3r/Utils/SnapmakerHeads.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/Moonraker.hpp"
#include "test_utils.hpp"

#include <boost/filesystem/operations.hpp>

using namespace Slic3r;

namespace {

class TestPrintHost : public PrintHost
{
public:
    using PrintHost::format_error;

    const char* get_name() const override { return "Test"; }
    bool test(wxString&) const override { return true; }
    wxString get_test_ok_msg() const override { return {}; }
    wxString get_test_failed_msg(wxString&) const override { return {}; }
    bool upload(PrintHostUpload, ProgressFn, ErrorFn, InfoFn) const override { return true; }
    bool has_auto_discovery() const override { return false; }
    bool can_test() const override { return false; }
    PrintHostPostUploadActions get_post_upload_actions() const override { return {}; }
    std::string get_host() const override { return address; }

    std::string address;
};

class ThrowingPrintHost : public TestPrintHost
{
public:
    bool upload(PrintHostUpload, ProgressFn, ErrorFn, InfoFn) const override { throw std::runtime_error("reply could not be read"); }
};

// A small file for a job to upload. The queue deletes a job's source when it is done.
boost::filesystem::path upload_source()
{
    const auto path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("tinman-%%%%-%%%%.gcode");
    boost::filesystem::ofstream(path) << "G28\n";
    return path;
}

struct UploadEvents
{
    std::vector<LifecycleEvent>   events;
    std::vector<LifecycleEvtCode> codes;
    std::vector<std::string>      errors;
    bool                          uploaded{false};

    explicit UploadEvents(std::unique_ptr<PrintHost> host)
    {
        const auto       source = upload_source();
        const ScopeGuard remove_source([&source] { boost::filesystem::remove(source); });
        set_lifecycle_hook_fn([this](LifecycleEvent event, const LifecycleEventContext& ctx) {
            events.push_back(event);
            codes.push_back(ctx.code);
        });

        PrintHostJob job;
        job.printhost               = std::move(host);
        job.upload_data.source_path = source;
        try {
            uploaded = PrintHostJobQueue::upload_job(job, [](Http::Progress, bool&) {},
                                                     [this](wxString error) { errors.push_back(error.ToStdString()); },
                                                     [](wxString, wxString) {});
        } catch (...) {
            set_lifecycle_hook_fn(nullptr);
            throw;
        }
        set_lifecycle_hook_fn(nullptr);
    }
};

std::string format_error(const std::string& body, const std::string& error, unsigned status)
{
    return TestPrintHost().format_error(body, error, status).ToStdString();
}

std::string envelope(int code, const std::string& message, const std::string& traceback)
{
    return nlohmann::json{{"error", {{"code", code}, {"message", message}, {"traceback", traceback}}}}.dump();
}

std::string moonraker_error(int code, const std::string& message, const std::string& detail = {})
{
    std::string line = "tornado.web.HTTPError: HTTP " + std::to_string(code) + ": " + message;
    if (!detail.empty())
        line += " (" + detail + ")";
    return envelope(code, message, "Traceback (most recent call last):\n  ...\n" + line + "\n");
}

// A real Moonraker body for uploading a file that is being printed.
constexpr const char* k_busy_file_403 =
    R"JSON({"error": {"code": 403, "message": "Forbidden", "traceback": "Traceback (most recent call last):\n\n  File \"/home/lava/moonraker/moonraker/components/file_manager/file_manager.py\", line 1017, in _finish_gcode_upload\n    can_start = self._handle_operation_check(check_path)\n                ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^\n\nmoonraker.utils.exceptions.ServerError: File currently in use\n\nDuring handling of the above exception, another exception occurred:\n\nTraceback (most recent call last):\n\n  File \"/home/lava/moonraker/moonraker/components/application.py\", line 1069, in post\n    raise tornado.web.HTTPError(\ntornado.web.HTTPError: HTTP 403: Forbidden (File is loaded, upload not permitted)\n"}})JSON";

// Replies a print host can send instead of JSON: a proxy or login page, nothing, a cut-off body.
const std::vector<std::string> non_json_replies = {
    "<html><body>proxy login required</body></html>",
    "",
    "{\"err\":",
    "{\"detail\":{\"matlStationInfo\":{\"slotInfos\":[{\"slotId\":1,",
};

// What a PrintHostJobQueue without a dialog reports, in order, until the job ends.
struct QueueLog
{
    std::mutex               mutex;
    std::condition_variable  changed;
    std::vector<std::string> events;
    bool                     finished{false};

    void add(std::string event, bool final = false)
    {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(std::move(event));
        finished |= final;
        changed.notify_all();
    }
    std::vector<std::string> wait_finished()
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait_for(lock, std::chrono::seconds(10), [this] { return finished; });
        return events;
    }
    // Waits until `event` has been logged `times` times; returns everything logged so far.
    std::vector<std::string> wait_for(const std::string& event, int times = 1)
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait_for(lock, std::chrono::seconds(10), [&] { return std::count(events.begin(), events.end(), event) >= times; });
        return events;
    }
    std::vector<std::string> snapshot()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return events;
    }
};

// Held shut by the test: an upload behind it stalls with no progress report, like a printer whose link has slowed down.
struct Gate
{
    std::mutex              mutex;
    std::condition_variable changed;
    bool                    is_open{false};

    void open()
    {
        std::lock_guard<std::mutex> lock(mutex);
        is_open = true;
        changed.notify_all();
    }
    void wait()
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait_for(lock, std::chrono::seconds(10), [this] { return is_open; });
    }
};

// Logs "<name> started", waits for the gate (if any), then reports the file stored.
class GatedHost : public TestPrintHost
{
public:
    GatedHost(std::string name, std::shared_ptr<QueueLog> log, std::shared_ptr<Gate> gate = {})
        : m_name(std::move(name)), m_log(std::move(log)), m_gate(std::move(gate))
    {}

    bool upload(PrintHostUpload, ProgressFn, ErrorFn, InfoFn) const override
    {
        m_log->add(m_name + " started");
        if (m_gate)
            m_gate->wait();
        return true;
    }

private:
    std::string               m_name;
    std::shared_ptr<QueueLog> m_log;
    std::shared_ptr<Gate>     m_gate;
};

// Reports progress until the queue asks it to stop, then aborts as Http does: one more call with cancel set.
class ProgressUntilCanceledHost : public TestPrintHost
{
public:
    explicit ProgressUntilCanceledHost(std::shared_ptr<QueueLog> log) : m_log(std::move(log)) {}

    bool upload(PrintHostUpload, ProgressFn progress_fn, ErrorFn, InfoFn) const override
    {
        const std::string none;
        bool              started = false;
        progress_fn(Http::Progress(0, 0, 1000, 0, none), started);
        m_log->add("uploading");
        for (int i = 0; i < 1000; ++i) {
            bool cancel = false;
            progress_fn(Http::Progress(0, 0, 1000, 0, none), cancel);
            if (cancel) {
                bool aborted = true;
                progress_fn(Http::Progress(0, 0, 0, 0, none), aborted);
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return true;
    }

private:
    std::shared_ptr<QueueLog> m_log;
};

// Reports progress until the queue asks it to stop, then takes a moment to close its connection.
class SlowToStopHost : public TestPrintHost
{
public:
    explicit SlowToStopHost(std::shared_ptr<QueueLog> log) : m_log(std::move(log)) {}

    bool upload(PrintHostUpload, ProgressFn progress_fn, ErrorFn, InfoFn) const override
    {
        const std::string none;
        bool              cancel = false;
        progress_fn(Http::Progress(0, 0, 1000, 0, none), cancel);
        m_log->add("uploading");
        for (int i = 0; i < 1000 && !cancel; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            progress_fn(Http::Progress(0, 0, 1000, 0, none), cancel);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        m_log->add("stopped");
        return false;
    }

private:
    std::shared_ptr<QueueLog> m_log;
};

// Logs every event of a queue without a dialog as "<event> <job id> [<value>]".
PrintHostJobQueue::Events logging_events(const std::shared_ptr<QueueLog>& log)
{
    PrintHostJobQueue::Events events;
    events.progress = [log](size_t job, int progress) { log->add("progress " + std::to_string(job) + " " + std::to_string(progress)); };
    events.error    = [log](size_t job, wxString error) { log->add("error " + std::to_string(job) + " " + error.ToStdString()); };
    events.cancel   = [log](size_t job) { log->add("cancel " + std::to_string(job)); };
    return events;
}

PrintHostJob job_for(std::unique_ptr<TestPrintHost> host, const std::string& address = {})
{
    host->address = address;
    PrintHostJob job;
    job.printhost               = std::move(host);
    job.upload_data.source_path = upload_source();
    return job;
}

// Sends every byte, then answers as a printer does once it has handled the file: stored, or refused.
class LastByteThenReplyHost : public TestPrintHost
{
public:
    LastByteThenReplyHost(bool accept, std::shared_ptr<QueueLog> log) : m_accept(accept), m_log(std::move(log)) {}

    bool upload(PrintHostUpload, ProgressFn progress_fn, ErrorFn error_fn, InfoFn) const override
    {
        const std::string none;
        bool              cancel = false;
        progress_fn(Http::Progress(0, 0, 1000, 500, none), cancel);
        progress_fn(Http::Progress(0, 0, 1000, 1000, none), cancel);
        m_log->add("all bytes sent");
        if (!m_accept)
            error_fn("File is loaded, upload not permitted");
        return m_accept;
    }

private:
    bool                      m_accept;
    std::shared_ptr<QueueLog> m_log;
};

std::vector<std::string> queue_events(bool accept)
{
    auto                      log = std::make_shared<QueueLog>();
    PrintHostJobQueue::Events events;
    events.progress = [log](size_t, int progress) { log->add("progress " + std::to_string(progress), progress >= 100); };
    events.error    = [log](size_t, wxString error) { log->add("error " + error.ToStdString(), true); };
    events.cancel   = [log](size_t) { log->add("cancel", true); };
    events.info     = [log](size_t, wxString tag, wxString status) { log->add(tag.ToStdString() + " " + status.ToStdString()); };
    PrintHostJobQueue queue(events);

    PrintHostJob job;
    job.printhost               = std::make_unique<LastByteThenReplyHost>(accept, log);
    job.upload_data.source_path = upload_source();
    queue.enqueue(std::move(job));
    return log->wait_finished();
}

namespace http = boost::beast::http;
using boost::asio::ip::tcp;

// Exercise the Print Host over loopback, including its preflight and both POSTs.
struct MoonrakerUpload
{
    http::status upload_status = http::status::created;
    http::status start_status  = http::status::ok;
    std::string  upload_reply  = "{}";
    std::string  multipart;
    std::vector<std::string> starts;
    std::vector<std::string> errors;

    bool send(const std::string& plate, PrintHostPostUploadAction action = PrintHostPostUploadAction::StartPrint)
    {
        boost::asio::io_context io;
        tcp::acceptor acceptor(io, {boost::asio::ip::make_address("127.0.0.1"), 0});
        DynamicPrintConfig config;
        config.set_key_value("print_host", new ConfigOptionString("http://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port())));
        config.set_key_value("printhost_apikey", new ConfigOptionString(""));
        config.set_key_value("printhost_cafile", new ConfigOptionString(""));
        config.set_key_value("printhost_ssl_ignore_revoke", new ConfigOptionBool(false));

        PrintHostUpload data;
        data.use_3mf = !plate.empty();
        if (data.use_3mf)
            data.extended_info["plateindex"] = plate;
        data.upload_path = data.use_3mf ? "job.gcode.3mf" : "job.gcode";
        data.post_action = action;
        const ScopedTemporaryFile file;
        boost::filesystem::ofstream(file.path()) << "; test upload\n";
        data.source_path = file.path();

        accept_next(acceptor);
        std::thread server([&] { io.run(); });
        const ScopeGuard stop([&] {
            io.stop();
            server.join();
        });
        return Moonraker(&config).upload(std::move(data), [](Http::Progress, bool&) {},
                                        [&](wxString error) { errors.push_back(error.ToStdString()); }, [](wxString, wxString) {});
    }

private:
    void accept_next(tcp::acceptor& acceptor)
    {
        acceptor.async_accept([this, &acceptor](boost::beast::error_code ec, tcp::socket socket) {
            if (ec)
                return;
            accept_next(acceptor);
            boost::beast::flat_buffer buffer;
            http::request<http::string_body> request;
            http::read(socket, buffer, request, ec);
            if (ec)
                return;
            http::response<http::string_body> reply{http::status::not_found, request.version()};
            if (request.target() == "/server/info") {
                reply.result(http::status::ok);
                reply.body() = R"({"result":{"klippy_state":"ready"}})";
            } else if (request.method() == http::verb::post && request.target() == "/server/files/upload") {
                multipart = request.body();
                reply.result(upload_status);
                reply.body() = upload_reply;
            } else if (request.method() == http::verb::post && request.target() == "/printer/print/start") {
                starts.push_back(request.body());
                reply.result(start_status);
                reply.body() = start_status == http::status::ok ? R"({"result":"ok"})" : "start rejected";
            }
            reply.keep_alive(false);
            reply.prepare_payload();
            http::write(socket, reply, ec);
        });
    }
};

} // namespace

TEST_CASE("The Moonraker print host starts the selected 3MF plate at the stored path", "[PrintHost][Moonraker][Regression]")
{
    const std::string plate = GENERATE("1", "7");
    CAPTURE(plate);
    MoonrakerUpload job;
    job.upload_reply = R"({"item":{"path":"folder/renamed job.gcode.3mf"},"print_started":false,"print_queued":false})";
    REQUIRE(job.send(plate));
    CHECK(job.errors.empty());
    CHECK_THAT(job.multipart, Catch::Matchers::ContainsSubstring("name=\"plateindex\"\r\n\r\n" + plate + "\r\n"));
    REQUIRE(job.starts.size() == 1);
    CHECK(nlohmann::json::parse(job.starts.front()) == nlohmann::json{{"filename", "folder/renamed job.gcode.3mf"}, {"plateindex", plate}});
}

TEST_CASE("The Moonraker print host starts plain G-code by filename alone", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    REQUIRE(job.send(""));
    CHECK_THAT(job.multipart, !Catch::Matchers::ContainsSubstring("plateindex"));
    REQUIRE(job.starts.size() == 1);
    CHECK(nlohmann::json::parse(job.starts.front()) == nlohmann::json{{"filename", "job.gcode"}});
}

TEST_CASE("The Moonraker print host only uploads when no print is requested", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    REQUIRE(job.send("7", PrintHostPostUploadAction::None));
    CHECK_THAT(job.multipart, Catch::Matchers::ContainsSubstring("name=\"print\"\r\n\r\nfalse\r\n"));
    CHECK(job.starts.empty());
}

TEST_CASE("The Moonraker print host skips a separate start for started or queued jobs", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    job.upload_reply = GENERATE(R"({"print_started":true})", R"({"print_queued":true})");
    REQUIRE(job.send("7"));
    CHECK_THAT(job.multipart, Catch::Matchers::ContainsSubstring("name=\"print\"\r\n\r\ntrue\r\n"));
    CHECK(job.starts.empty());
}

TEST_CASE("The Moonraker print host reports upload and fallback start failures", "[PrintHost][Moonraker]")
{
    MoonrakerUpload job;
    SECTION("upload rejected") {
        job.upload_status = http::status::forbidden;
        job.upload_reply  = "upload rejected";
        CHECK_FALSE(job.send("7"));
        CHECK(job.starts.empty());
        CHECK(job.errors == std::vector<std::string>{"HTTP 403: upload rejected"});
    }
    SECTION("start rejected") {
        job.start_status = http::status::bad_request;
        CHECK_FALSE(job.send("7"));
        CHECK(job.starts.size() == 1);
        CHECK(job.errors == std::vector<std::string>{"HTTP 400: start rejected"});
    }
}

TEST_CASE("A Klipper upload error shows its reason instead of a Python traceback", "[PrintHost][Regression]")
{
    const std::string msg = format_error(k_busy_file_403, "", 403);
    INFO("actual: " << msg);

    CHECK(msg == "HTTP 403: Forbidden (File is loaded, upload not permitted)");
    CHECK_THAT(msg, !Catch::Matchers::ContainsSubstring("Traceback"));
    CHECK_THAT(msg, !Catch::Matchers::ContainsSubstring("file_manager.py"));
}

TEST_CASE("The specific cause is recovered from a file endpoint's traceback", "[PrintHost]")
{
    SECTION("a plain detail")
    {
        const std::string body = moonraker_error(403, "Forbidden", "File is loaded, upload not permitted");
        CHECK(format_error(body, "", 403) == "HTTP 403: Forbidden (File is loaded, upload not permitted)");
    }

    SECTION("a detail whose own parentheses nest (a filename)")
    {
        const std::string detail = "Directory does not exist (/home/pi/gcodes/plate (1).gcode)";
        const std::string body   = moonraker_error(400, "Bad Request", detail);
        CHECK(format_error(body, "", 400) == "HTTP 400: Bad Request (" + detail + ")");
    }

    SECTION("a detail that contains the reason phrase")
    {
        const std::string body = moonraker_error(403, "Forbidden", "Forbidden zone: access denied");
        CHECK(format_error(body, "", 403) == "HTTP 403: Forbidden (Forbidden zone: access denied)");
    }

    SECTION("a detail that spans lines")
    {
        const std::string detail = "Move out of range\nX=250.000 Y=10.000";
        const std::string body   = moonraker_error(400, "Bad Request", detail);
        CHECK(format_error(body, "", 400) == "HTTP 400: Bad Request (" + detail + ")");
    }

    SECTION("a detail that only repeats the reason phrase is dropped")
    {
        const std::string body = moonraker_error(401, "Unauthorized", "Unauthorized");
        CHECK(format_error(body, "", 401) == "HTTP 401: Unauthorized");
    }
}

TEST_CASE("An unhandled exception shows its type and message", "[PrintHost]")
{
    const std::string frame = "Traceback (most recent call last):\n"
                              "  File \"/home/pi/moonraker/moonraker/components/file_manager/file_manager.py\", line 1, in write\n"
                              "    self._write(data)\n";

    SECTION("a one-line message")
    {
        const std::string body = envelope(500, "Internal Server Error", frame + "OSError: [Errno 28] No space left on device\n");
        CHECK(format_error(body, "", 500) == "HTTP 500: Internal Server Error (OSError: [Errno 28] No space left on device)");
    }

    SECTION("a message that spans lines")
    {
        const std::string body = envelope(500, "Internal Server Error", frame + "ServerError: Klippy request failed\n  see klippy.log\n");
        CHECK(format_error(body, "", 500) == "HTTP 500: Internal Server Error (ServerError: Klippy request failed\n  see klippy.log)");
    }

    SECTION("raised while handling an HTTPError with the same code")
    {
        const std::string traceback = frame + "tornado.web.HTTPError: HTTP 500: Internal Server Error (Database locked)\n\n"
                                              "During handling of the above exception, another exception occurred:\n\n" +
                                      frame + "OSError: [Errno 5] Input/output error\n";
        const std::string body      = envelope(500, "Internal Server Error", traceback);
        CHECK(format_error(body, "", 500) == "HTTP 500: Internal Server Error (OSError: [Errno 5] Input/output error)");
    }

    SECTION("a traceback with no header")
    {
        const std::string body = envelope(500, "Internal Server Error", "OSError: [Errno 5] Input/output error");
        CHECK(format_error(body, "", 500) == "HTTP 500: Internal Server Error (OSError: [Errno 5] Input/output error)");
    }
}

TEST_CASE("A reason already complete in message is shown unchanged", "[PrintHost]")
{
    SECTION("message is the whole reason, no trailing detail")
    {
        const std::string body = moonraker_error(503, "Klippy is not ready");
        CHECK(format_error(body, "", 503) == "HTTP 503: Klippy is not ready");
    }

    SECTION("a message that itself contains parentheses is not duplicated")
    {
        const std::string reason = "Requested blocks (0-5) are unavailable";
        const std::string body   = moonraker_error(400, reason);
        CHECK(format_error(body, "", 400) == "HTTP 400: " + reason);
    }
}

TEST_CASE("A Moonraker error with no usable detail shows just the reason phrase", "[PrintHost]")
{
    struct Case
    {
        const char* name;
        const char* body;
        unsigned status;
        const char* expected;
    };

    const auto c = GENERATE(
        Case{"an empty traceback", R"JSON({"error": {"code": 500, "message": "Internal Server Error", "traceback": ""}})JSON", 500,
             "HTTP 500: Internal Server Error"},
        Case{"a traceback of only whitespace", R"JSON({"error": {"code": 500, "message": "Internal Server Error", "traceback": "\n \n"}})JSON",
             500, "HTTP 500: Internal Server Error"});

    DYNAMIC_SECTION(c.name) { CHECK(format_error(c.body, "", c.status) == c.expected); }
}

TEST_CASE("A percent sign in the reason is not a format specifier", "[PrintHost]")
{
    const std::string body = moonraker_error(507, "Insufficient Storage", "disk 100% full");
    CHECK(format_error(body, "", 507) == "HTTP 507: Insufficient Storage (disk 100% full)");
}

TEST_CASE("Error bodies that are not a Moonraker envelope are left unchanged", "[PrintHost]")
{
    SECTION("OctoPrint's string-valued error member")
    {
        const std::string body = R"JSON({"error": "File not found"})JSON";
        CHECK(format_error(body, "", 404) == "HTTP 404: " + body);
    }

    SECTION("PrusaLink's top-level message, not under error")
    {
        const std::string body = R"JSON({"title": "Conflict", "message": "Printer is printing"})JSON";
        CHECK(format_error(body, "", 409) == "HTTP 409: " + body);
    }

    SECTION("a body that is not JSON")
    {
        const std::string html = "<html><head><title>502 Bad Gateway</title></head></html>";
        CHECK(format_error(html, "", 502) == "HTTP 502: " + html);
    }

    SECTION("an error object with no traceback")
    {
        const std::string body = R"JSON({"error": {"code": 500, "message": "Internal Server Error"}})JSON";
        CHECK(format_error(body, "", 500) == "HTTP 500: " + body);
    }

    SECTION("an error object whose traceback is null")
    {
        const std::string body = R"JSON({"error": {"code": 500, "message": "Internal Server Error", "traceback": null}})JSON";
        CHECK(format_error(body, "", 500) == "HTTP 500: " + body);
    }

    SECTION("an envelope whose reason phrase is empty")
    {
        const std::string body = envelope(403, "", "Traceback (most recent call last):\nOSError: denied\n");
        CHECK(format_error(body, "", 403) == "HTTP 403: " + body);
    }

    SECTION("a transport error with no HTTP status")
    {
        CHECK(format_error("", "curl:Could not connect", 0) == "curl:Could not connect");
    }
}

TEST_CASE("Print host error code is read from a JSON reply", "[PrintHost]")
{
    CHECK(PrintHost::get_err_code_from_body(R"({"err":0})") == 0);
    CHECK(PrintHost::get_err_code_from_body(R"({"err":2})") == 2);
    CHECK(PrintHost::get_err_code_from_body(R"({"status":"ok"})") == 0);
}

TEST_CASE("Print host error code reports a reply that is not JSON as an error", "[PrintHost]")
{
    const std::string body = GENERATE(from_range(non_json_replies));
    int err = 0;
    REQUIRE_NOTHROW(err = PrintHost::get_err_code_from_body(body));
    CHECK(err != 0);
}

TEST_CASE("Print host error code tolerates a wrongly typed err field", "[PrintHost]")
{
    const std::string body = GENERATE(as<std::string>{}, R"({"err":"busy"})", R"({"err":{"code":1}})", R"([1,2])");
    CHECK_NOTHROW(PrintHost::get_err_code_from_body(body));
}

TEST_CASE("Flashforge material slots are read from a well-formed reply", "[PrintHost][Flashforge]")
{
    const std::string body = R"({"code":0,"detail":{"hasMatlStation":true,"matlStationInfo":{"slotCnt":2,"slotInfos":[
        {"slotId":1,"hasFilament":true,"materialName":"PLA","materialColor":"#FFFFFF"},
        {"slotId":2,"hasFilament":false,"materialName":"","materialColor":""}]}}})";

    std::vector<FlashforgeMaterialSlot> slots;
    bool supports_station = false;
    REQUIRE(Flashforge::parse_material_slots(body, slots, &supports_station));
    CHECK(supports_station);
    REQUIRE(slots.size() == 2);
    CHECK(slots[0].slot_id == 1);
    CHECK(slots[0].has_filament);
    CHECK(slots[0].material_name == "PLA");
    CHECK(slots[0].material_color == "#FFFFFF");
    CHECK(slots[1].slot_id == 2);
    CHECK_FALSE(slots[1].has_filament);
}

TEST_CASE("Flashforge material slots accept numbers as strings and flags as numbers", "[PrintHost][Flashforge]")
{
    const std::string body = R"({"detail":{"matlStationInfo":{"slotInfos":[
        {"slotId":"3","hasFilament":1,"materialName":null,"materialColor":7}]}}})";

    std::vector<FlashforgeMaterialSlot> slots;
    REQUIRE_NOTHROW(Flashforge::parse_material_slots(body, slots, nullptr));
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].slot_id == 3);
    CHECK(slots[0].has_filament);
    CHECK(slots[0].material_name.empty());
    CHECK(slots[0].material_color.empty());
}

TEST_CASE("Flashforge material slots skip entries that are not objects", "[PrintHost][Flashforge]")
{
    const std::string body = R"({"detail":{"matlStationInfo":{"slotInfos":[5,"slot",null,[],
        {"slotId":4,"hasFilament":true,"materialName":"PETG"}]}}})";

    std::vector<FlashforgeMaterialSlot> slots;
    REQUIRE_NOTHROW(Flashforge::parse_material_slots(body, slots, nullptr));
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].slot_id == 4);
    CHECK(slots[0].material_name == "PETG");
}

TEST_CASE("Flashforge material slots tolerate slot info that is not a list", "[PrintHost][Flashforge]")
{
    const std::string body = GENERATE(as<std::string>{},
                                      R"({"detail":{"matlStationInfo":{"slotInfos":5}}})",
                                      R"({"detail":{"matlStationInfo":{"slotInfos":"none"}}})",
                                      R"({"detail":{"matlStationInfo":7}})",
                                      R"({"detail":"offline"})");

    std::vector<FlashforgeMaterialSlot> slots;
    bool ok = false;
    REQUIRE_NOTHROW(ok = Flashforge::parse_material_slots(body, slots, nullptr));
    CHECK(ok);
    CHECK(slots.empty());
}

TEST_CASE("Flashforge material slots reject a reply that is not JSON", "[PrintHost][Flashforge]")
{
    const std::string body = GENERATE(from_range(non_json_replies));
    std::vector<FlashforgeMaterialSlot> slots;
    bool ok = true;
    REQUIRE_NOTHROW(ok = Flashforge::parse_material_slots(body, slots, nullptr));
    CHECK_FALSE(ok);
    CHECK(slots.empty());
}

TEST_CASE("An upload that throws still finishes with an error", "[PrintHost][LifecycleEvents]")
{
    UploadEvents run(std::make_unique<ThrowingPrintHost>());

    CHECK_FALSE(run.uploaded);
    CHECK(run.errors == std::vector<std::string>{"reply could not be read"});
    CHECK(run.events == std::vector<LifecycleEvent>{LifecycleEvent::UploadStarted, LifecycleEvent::UploadFinished});
    CHECK(run.codes == std::vector<LifecycleEvtCode>{LifecycleEvtCode::Ok, LifecycleEvtCode::Error});
}

TEST_CASE("A successful upload finishes without an error", "[PrintHost][LifecycleEvents]")
{
    UploadEvents run(std::make_unique<TestPrintHost>());

    CHECK(run.uploaded);
    CHECK(run.errors.empty());
    CHECK(run.events == std::vector<LifecycleEvent>{LifecycleEvent::UploadStarted, LifecycleEvent::UploadFinished});
    CHECK(run.codes == std::vector<LifecycleEvtCode>{LifecycleEvtCode::Ok, LifecycleEvtCode::Ok});
}

// A Snapmaker U1 took ~90 s after the last byte to store and start the file, and Tinman showed
// COMPLETED for all of it: 100 is the finished state in the queue dialog and the notification.
TEST_CASE("An upload reaches 100% only once the printer has accepted it", "[PrintHost][Queue][Regression]")
{
    SECTION("the printer stores the file")
    {
        CHECK(queue_events(true) == std::vector<std::string>{"progress 0", "progress 50", "progress 99",
                                                             "status Waiting for the printer to confirm", "all bytes sent",
                                                             "progress 100"});
    }
    SECTION("the printer refuses the file after every byte arrived")
    {
        CHECK(queue_events(false) == std::vector<std::string>{"progress 0", "progress 50", "progress 99",
                                                              "status Waiting for the printer to confirm", "all bytes sent",
                                                              "error File is loaded, upload not permitted"});
    }
}

// A Snapmaker U1 upload crawled for 7 minutes while two more sends waited behind it, unseen. One of them
// started a print as soon as the first finished; only quitting the app stopped it.
TEST_CASE("A queued upload can be canceled before it starts", "[PrintHost][Queue][Regression]")
{
    auto              log  = std::make_shared<QueueLog>();
    auto              gate = std::make_shared<Gate>();
    PrintHostJobQueue queue(logging_events(log));

    queue.enqueue(job_for(std::make_unique<GatedHost>("first", log, gate)));
    queue.enqueue(job_for(std::make_unique<GatedHost>("second", log)));
    queue.enqueue(job_for(std::make_unique<GatedHost>("third", log)));
    log->wait_for("first started");

    // The first upload is stalled and reports no progress, yet the cancel takes effect at once.
    queue.cancel(1);
    CHECK(log->snapshot() == std::vector<std::string>{"progress 0 0", "first started", "cancel 1"});

    gate->open();
    // The canceled job never starts, and the one after it keeps its own id.
    CHECK(log->wait_for("progress 2 100") ==
          std::vector<std::string>{"progress 0 0", "first started", "cancel 1", "progress 0 100", "progress 2 0", "third started", "progress 2 100"});
}

TEST_CASE("Canceling a queued upload twice reports it once", "[PrintHost][Queue]")
{
    auto              log  = std::make_shared<QueueLog>();
    auto              gate = std::make_shared<Gate>();
    PrintHostJobQueue queue(logging_events(log));

    queue.enqueue(job_for(std::make_unique<GatedHost>("first", log, gate)));
    queue.enqueue(job_for(std::make_unique<GatedHost>("second", log)));
    log->wait_for("first started");
    queue.cancel(1);
    queue.cancel(1);
    gate->open();
    queue.enqueue(job_for(std::make_unique<GatedHost>("third", log)));

    CHECK(log->wait_for("progress 2 100") ==
          std::vector<std::string>{"progress 0 0", "first started", "cancel 1", "progress 0 100", "progress 2 0", "third started", "progress 2 100"});
}

TEST_CASE("The running upload stops when it is canceled", "[PrintHost][Queue]")
{
    auto              log = std::make_shared<QueueLog>();
    PrintHostJobQueue queue(logging_events(log));

    queue.enqueue(job_for(std::make_unique<ProgressUntilCanceledHost>(log)));
    queue.enqueue(job_for(std::make_unique<GatedHost>("next", log)));
    log->wait_for("uploading");
    queue.cancel(0);

    CHECK(log->wait_for("progress 1 100") ==
          std::vector<std::string>{"progress 0 0", "progress 0 0", "uploading", "cancel 0", "progress 1 0", "next started", "progress 1 100"});
}

// 2026-12-27: a Seeker 3 took 24 minutes to heat and level before it reported printing. A job sent to a
// second printer meanwhile waited behind it, unseen, and started minutes after the click.
TEST_CASE("A slow printer holds up only its own uploads", "[PrintHost][Queue][Regression]")
{
    auto              log  = std::make_shared<QueueLog>();
    auto              gate = std::make_shared<Gate>();
    PrintHostJobQueue queue(logging_events(log));

    queue.enqueue(job_for(std::make_unique<GatedHost>("first", log, gate), "printer-a"));
    log->wait_for("first started");
    queue.enqueue(job_for(std::make_unique<GatedHost>("next on a", log), "printer-a"));
    queue.enqueue(job_for(std::make_unique<GatedHost>("on b", log), "printer-b"));

    // The other printer's job runs at once; this printer's next one still waits its turn.
    CHECK(log->wait_for("progress 2 100") ==
          std::vector<std::string>{"progress 0 0", "first started", "progress 2 0", "on b started", "progress 2 100"});

    gate->open();
    CHECK(log->wait_for("progress 1 100") ==
          std::vector<std::string>{"progress 0 0", "first started", "progress 2 0", "on b started", "progress 2 100",
                                   "progress 0 100", "progress 1 0", "next on a started", "progress 1 100"});
}

// 2026-12-27: closing a project deleted a waiting .gcode.3mf. An empty file went out in its place, and the
// printer took it.
TEST_CASE("An upload whose file is gone fails instead of sending an empty file", "[PrintHost][Queue][Regression]")
{
    auto              log = std::make_shared<QueueLog>();
    auto              gate = std::make_shared<Gate>();
    PrintHostJobQueue queue(logging_events(log));

    queue.enqueue(job_for(std::make_unique<GatedHost>("first", log, gate)));
    log->wait_for("first started");
    PrintHostJob waiting = job_for(std::make_unique<GatedHost>("waiting", log));
    const auto   source  = waiting.upload_data.source_path;
    queue.enqueue(std::move(waiting));
    boost::filesystem::remove(source);
    queue.enqueue(job_for(std::make_unique<GatedHost>("last", log)));
    gate->open();

    const auto events = log->wait_for("progress 2 100");
    CHECK(std::count(events.begin(), events.end(), "waiting started") == 0);
    CHECK(std::count(events.begin(), events.end(),
                     "error 1 The file to upload is missing, so nothing was sent. Slice the plate and send it again.") == 1);
    CHECK(std::count(events.begin(), events.end(), "last started") == 1);
}

namespace {

// Reports its print start as sent, as a host that then watches the printer does, and runs until the gate opens.
class StartedHost : public TestPrintHost
{
public:
    StartedHost(std::shared_ptr<Gate> before_start, std::shared_ptr<Gate> gate) : m_before_start(std::move(before_start)), m_gate(std::move(gate)) {}

    bool upload(PrintHostUpload, ProgressFn progress_fn, ErrorFn, InfoFn info_fn) const override
    {
        const std::string none;
        m_before_start->wait();
        info_fn(PrintHostJobQueue::DispatchedInfoTag, {});
        m_gate->wait();
        bool cancel = false;
        progress_fn(Http::Progress(0, 0, 1000, 990, none), cancel);
        return !cancel;
    }

private:
    std::shared_ptr<Gate> m_before_start, m_gate;
};

} // namespace

TEST_CASE("A cancel asks about the print once its start was sent", "[PrintHost][Queue]")
{
    auto log          = std::make_shared<QueueLog>();
    auto before_start = std::make_shared<Gate>();
    auto gate         = std::make_shared<Gate>();
    auto events       = logging_events(log);
    events.info       = [log](size_t job, wxString tag, wxString) { log->add(tag.ToStdString() + " " + std::to_string(job)); };
    PrintHostJobQueue queue(std::move(events));
    queue.enqueue(job_for(std::make_unique<StartedHost>(before_start, gate)));
    log->wait_for("progress 0 0");

    SECTION("a cancel that crosses with the start is not lost")
    {
        CHECK_FALSE(queue.stop_print(0)); // no start was sent yet
        queue.cancel(0);
        before_start->open();
        log->wait_for("ask_stop 0");
        gate->open();
        CHECK(log->wait_for("progress 0 100") ==
              std::vector<std::string>{"progress 0 0", "dispatched 0", "ask_stop 0", "progress 0 99", "progress 0 100"});
    }
    SECTION("a stop the host never saw is not taken for one that worked")
    {
        before_start->open();
        log->wait_for("dispatched 0");
        CHECK(queue.stop_print(0));
        gate->open();
        const std::string missed = "error 0 The print had already begun when you asked to stop it, so Tinman did not stop it. Stop it at the printer.";
        CHECK(log->wait_for(missed) == std::vector<std::string>{"progress 0 0", "dispatched 0", "progress 0 99", missed});

        // The next job on the same line starts clean.
        queue.enqueue(job_for(std::make_unique<StartedHost>(before_start, gate)));
        const auto after = log->wait_for("progress 1 100");
        CHECK(std::count(after.begin(), after.end(), "progress 1 100") == 1);
        CHECK(std::count(after.begin(), after.end(), "ask_stop 1") == 0);
    }
}

TEST_CASE("Canceling an upload leaves the other printers' uploads alone", "[PrintHost][Queue]")
{
    auto              log = std::make_shared<QueueLog>();
    PrintHostJobQueue queue(logging_events(log));

    queue.enqueue(job_for(std::make_unique<ProgressUntilCanceledHost>(log), "printer-a"));
    queue.enqueue(job_for(std::make_unique<ProgressUntilCanceledHost>(log), "printer-b"));
    queue.enqueue(job_for(std::make_unique<GatedHost>("next on b", log), "printer-b"));
    log->wait_for("uploading", 2);
    queue.cancel(1);

    const auto events = log->wait_for("progress 2 100");
    CHECK(std::count(events.begin(), events.end(), "cancel 1") == 1);
    CHECK(std::count(events.begin(), events.end(), "next on b started") == 1);
    CHECK(std::count(events.begin(), events.end(), "cancel 0") == 0);

    queue.cancel(0);
    const auto after = log->wait_for("cancel 0");
    CHECK(std::count(after.begin(), after.end(), "cancel 0") == 1);
    queue.cancel(99); // no such job
}

// CI, 2026-12-22: the queue let its thread go, and a test program that had passed crashed as it exited.
TEST_CASE("Closing the upload queue waits for the running upload to stop", "[PrintHost][Queue][Regression]")
{
    auto log = std::make_shared<QueueLog>();
    {
        PrintHostJobQueue queue(logging_events(log));
        queue.enqueue(job_for(std::make_unique<SlowToStopHost>(log)));
        queue.enqueue(job_for(std::make_unique<GatedHost>("waiting", log)));
        log->wait_for("uploading");
    }
    // The upload has ended, the waiting job never started, and neither was reported.
    CHECK(log->snapshot() == std::vector<std::string>{"progress 0 0", "progress 0 0", "uploading", "stopped"});
    // The queue's thread, which held the log, is gone too.
    CHECK(log.use_count() == 1);
}

TEST_CASE("Closing the upload queue waits for every printer's upload", "[PrintHost][Queue]")
{
    auto log = std::make_shared<QueueLog>();
    {
        PrintHostJobQueue queue(logging_events(log));
        queue.enqueue(job_for(std::make_unique<SlowToStopHost>(log), "printer-a"));
        queue.enqueue(job_for(std::make_unique<SlowToStopHost>(log), "printer-b"));
        log->wait_for("uploading", 2);
    }
    const auto events = log->snapshot();
    CHECK(std::count(events.begin(), events.end(), "stopped") == 2);
    CHECK(log.use_count() == 1);
}

// Each stuck printer must not add a wait of its own.
TEST_CASE("Stuck uploads to several printers share one wait when the queue closes", "[PrintHost][Queue]")
{
    const int count = 10;
    auto      log   = std::make_shared<QueueLog>();
    auto      gate  = std::make_shared<Gate>();
    {
        PrintHostJobQueue queue(logging_events(log));
        for (int i = 0; i < count; ++i)
            queue.enqueue(job_for(std::make_unique<GatedHost>("stuck", log, gate), "printer-" + std::to_string(i)));
        log->wait_for("stuck started", count);
        const auto begin = std::chrono::steady_clock::now();
        queue.stop(std::chrono::seconds(1));
        CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5));
    }
    gate->open();
    for (int i = 0; i < 1000 && log.use_count() > 1; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(log.use_count() == 1);
}

TEST_CASE("An upload that does not stop holds up closing the queue only briefly", "[PrintHost][Queue]")
{
    auto log  = std::make_shared<QueueLog>();
    auto gate = std::make_shared<Gate>();
    {
        PrintHostJobQueue queue(logging_events(log));
        queue.enqueue(job_for(std::make_unique<GatedHost>("stuck", log, gate)));
        log->wait_for("stuck started");
        const auto begin = std::chrono::steady_clock::now();
        queue.stop(std::chrono::milliseconds(100));
        CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5));
        queue.enqueue(job_for(std::make_unique<GatedHost>("late", log)));
    }
    gate->open();
    for (int i = 0; i < 1000 && log.use_count() > 1; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(log.use_count() == 1);
    // The stuck upload finished after the queue had closed, so its outcome went nowhere.
    CHECK(log->snapshot() == std::vector<std::string>{"progress 0 0", "stuck started"});
}

// The 2026-11-17 Prusa CORE One L report: the first Upload and Print timed out (HTTP 408), and after
// the retry succeeded with "Switch to Device tab after upload" ticked, Tinman stayed on Preview.
TEST_CASE("A successful upload asks for the Device tab after a failed one", "[PrintHost][Queue]")
{
    auto log    = std::make_shared<QueueLog>();
    auto events = logging_events(log);
    events.device_tab = [log](size_t job) { log->add("device tab " + std::to_string(job)); };
    PrintHostJobQueue queue(events);

    PrintHostJob failed = job_for(std::make_unique<LastByteThenReplyHost>(false, log));
    failed.switch_to_device_tab = true;
    PrintHostJob retry = job_for(std::make_unique<LastByteThenReplyHost>(true, log));
    retry.switch_to_device_tab = true;
    PrintHostJob unticked = job_for(std::make_unique<LastByteThenReplyHost>(true, log));
    queue.enqueue(std::move(failed));
    queue.enqueue(std::move(retry));
    queue.enqueue(std::move(unticked));

    // Only the successful job with the box ticked asks, whatever failed before it.
    CHECK(log->wait_for("progress 2 100") ==
          std::vector<std::string>{"progress 0 0", "progress 0 50", "progress 0 99", "all bytes sent",
                                   "error 0 File is loaded, upload not permitted",
                                   "progress 1 0", "progress 1 50", "progress 1 99", "all bytes sent", "progress 1 100", "device tab 1",
                                   "progress 2 0", "progress 2 50", "progress 2 99", "all bytes sent", "progress 2 100"});
}

namespace {

namespace asio = boost::asio;
using tcp      = asio::ip::tcp;

// A print host on 127.0.0.1 for the upload tests. It reads each request's head and hands the
// connection to `serve`, which reads the body, or does not, and replies. No test contacts a printer.
class LocalHost
{
public:
    struct Request
    {
        std::string method;
        std::string path;
        size_t      body_size = 0; // Content-Length
        size_t      body_read = 0; // body bytes that came with the head
        std::string body_start;    // those bytes
    };
    using Serve = std::function<void(tcp::socket &, const Request &, const std::atomic_bool &stop)>;

    explicit LocalHost(Serve serve)
        : m_acceptor(m_io, tcp::endpoint(asio::ip::address_v4::loopback(), 0)), m_endpoint(m_acceptor.local_endpoint())
    {
        m_thread = std::thread([this, serve = std::move(serve)] {
            while (!m_stop) {
                tcp::socket               socket(m_io);
                boost::system::error_code ec;
                m_acceptor.accept(socket, ec);
                if (ec || m_stop)
                    return;
                asio::streambuf head;
                const size_t    head_size = asio::read_until(socket, head, "\r\n\r\n", ec);
                if (ec)
                    continue;
                std::string text(asio::buffers_begin(head.data()), asio::buffers_begin(head.data()) + head_size);
                Request     request;
                std::istringstream(text) >> request.method >> request.path;
                std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                if (const size_t at = text.find("\r\ncontent-length:"); at != std::string::npos)
                    request.body_size = std::stoul(text.substr(at + 17));
                request.body_read = head.size() - head_size;
                request.body_start.assign(asio::buffers_begin(head.data()) + head_size, asio::buffers_end(head.data()));
                serve(socket, request, m_stop);
            }
        });
    }
    ~LocalHost()
    {
        m_stop = true;
        boost::system::error_code ec;
        tcp::socket               wake(m_io);
        wake.connect(m_endpoint, ec); // ends a waiting accept()
        m_thread.join();
    }
    LocalHost(const LocalHost &)            = delete;
    LocalHost &operator=(const LocalHost &) = delete;

    std::string address() const { return "127.0.0.1:" + std::to_string(m_endpoint.port()); }

private:
    asio::io_context m_io;
    tcp::acceptor    m_acceptor;
    tcp::endpoint    m_endpoint;
    std::atomic_bool m_stop{false};
    std::thread      m_thread;
};

// Reads the rest of the request body, `chunk` bytes at a time with `pause` after each.
void read_body(tcp::socket &socket, const LocalHost::Request &request, size_t chunk = 1 << 16,
               std::chrono::milliseconds pause = std::chrono::milliseconds(0))
{
    std::vector<char>         buffer(chunk);
    size_t                    left = request.body_size - std::min(request.body_size, request.body_read);
    boost::system::error_code ec;
    while (left > 0 && !ec) {
        left -= asio::read(socket, asio::buffer(buffer.data(), std::min(left, chunk)), ec);
        std::this_thread::sleep_for(pause);
    }
}

// The whole request body.
std::string read_body_text(tcp::socket &socket, const LocalHost::Request &request)
{
    std::string               body = request.body_start;
    boost::system::error_code ec;
    if (request.body_size > body.size()) {
        std::string rest(request.body_size - body.size(), '\0');
        asio::read(socket, asio::buffer(rest), ec);
        body += rest;
    }
    return body;
}

void reply(tcp::socket &socket, int status, const std::string &body)
{
    const std::string text = "HTTP/1.1 " + std::to_string(status) + " OK\r\nContent-Type: application/json\r\nContent-Length: " +
                             std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    boost::system::error_code ec;
    asio::write(socket, asio::buffer(text), ec);
}

// A G-code file of `size` bytes, removed when the test ends.
class GcodeFile : public ScopedTemporaryFile
{
public:
    explicit GcodeFile(size_t size) : ScopedTemporaryFile(".gcode")
    {
        boost::filesystem::ofstream out(path(), std::ios::binary);
        const std::string           block(1 << 20, ';');
        for (size_t left = size; left > 0; left -= std::min(left, block.size()))
            out.write(block.data(), std::streamsize(std::min(left, block.size())));
    }
};

struct UploadResult
{
    bool        completed = false;
    unsigned    status    = 0;
    std::string error;
    double      seconds = 0.;
};

// PUTs `file` to `host` as a monitored upload, aborted after `stall_timeout` seconds without progress
// or `reply_timeout` seconds without a reply after the last byte.
UploadResult monitored_put(const LocalHost &host, const GcodeFile &file, long stall_timeout, long reply_timeout = 30)
{
    UploadResult result;
    const auto   start = std::chrono::steady_clock::now();
    Http::put("http://" + host.address() + "/upload")
        .set_put_body(file.path())
        .timeout_max(60) // a stall that goes unnoticed fails the test instead of hanging it
        .monitor_upload("Test", stall_timeout, reply_timeout)
        .on_complete([&](std::string, unsigned status) {
            result.completed = true;
            result.status    = status;
        })
        .on_error([&](std::string, std::string error, unsigned status) {
            result.error  = std::move(error);
            result.status = status;
        })
        .perform_sync();
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return result;
}

// Collects the Boost.Log records written while it is in scope, at info level or above.
class InfoLog
{
public:
    InfoLog() : m_saved_level(get_logging_level())
    {
        set_logging_level(3);
        m_sink->locked_backend()->add_stream(m_stream);
        boost::log::core::get()->add_sink(m_sink);
    }
    ~InfoLog()
    {
        boost::log::core::get()->remove_sink(m_sink);
        set_logging_level(m_saved_level);
    }
    InfoLog(const InfoLog &)            = delete;
    InfoLog &operator=(const InfoLog &) = delete;

    // The first line that contains `needle`, or empty.
    std::string line(const std::string &needle) const
    {
        m_sink->flush();
        std::istringstream text(m_stream->str());
        for (std::string line; std::getline(text, line);)
            if (line.find(needle) != std::string::npos)
                return line;
        return {};
    }

private:
    using Sink = boost::log::sinks::synchronous_sink<boost::log::sinks::text_ostream_backend>;
    unsigned                              m_saved_level;
    boost::shared_ptr<std::ostringstream> m_stream = boost::make_shared<std::ostringstream>();
    boost::shared_ptr<Sink>               m_sink   = boost::make_shared<Sink>();
};

} // namespace

// The 2026-12 Prusa CORE One L report: an upload over PrusaLink crawled at 2.6 KB/s, and nothing in
// Tinman recorded the speed or would have stopped the upload had it stalled altogether.
TEST_CASE("A print host upload that stops moving is aborted as stalled", "[PrintHost][Upload]")
{
    // Reads nothing of the body: once the sockets' buffers are full, no byte moves.
    LocalHost host([](tcp::socket &, const LocalHost::Request &, const std::atomic_bool &stop) {
        while (!stop)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
    // Larger than any socket buffering on 127.0.0.1, so the upload cannot end in the buffers.
    GcodeFile    file(32 << 20);
    InfoLog      log;
    UploadResult result = monitored_put(host, file, 1);
    INFO("error: " << result.error << ", after " << result.seconds << " s");

    CHECK_FALSE(result.completed);
    CHECK_THAT(result.error, Catch::Matchers::StartsWith(Http::UploadStalledError));
    CHECK(result.seconds >= 1.);
    CHECK(result.seconds < 30.);
    CHECK_THAT(log.line("Test upload: "), Catch::Matchers::ContainsSubstring("stalled after"));
    // What the user is shown.
    const std::string shown = format_error("", result.error, 0);
    CHECK_THAT(shown, Catch::Matchers::StartsWith("The upload stalled"));
    CHECK_THAT(shown, Catch::Matchers::ContainsSubstring(std::to_string(PrintHost::UploadStallTimeout) + " seconds"));
}

TEST_CASE("A slow print host upload that keeps moving is not aborted", "[PrintHost][Upload]")
{
    // 512 KiB every 0.1 s: the upload pauses again and again, never for as long as the stall timeout.
    LocalHost host([](tcp::socket &socket, const LocalHost::Request &request, const std::atomic_bool &) {
        read_body(socket, request, 512 << 10, std::chrono::milliseconds(100));
        reply(socket, 201, "{}");
    });
    GcodeFile    file(16 << 20);
    UploadResult result = monitored_put(host, file, 1);
    INFO("error: " << result.error << ", after " << result.seconds << " s");

    CHECK(result.completed);
    CHECK(result.status == 201);
    CHECK(result.error.empty());
}

// A Snapmaker U1 took ~90 s after the last byte to store and start the file.
TEST_CASE("The wait for a print host's reply after the last byte is not a stall", "[PrintHost][Upload]")
{
    LocalHost host([](tcp::socket &socket, const LocalHost::Request &request, const std::atomic_bool &) {
        read_body(socket, request);
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        reply(socket, 201, "{}");
    });
    GcodeFile    file(256 << 10);
    UploadResult result = monitored_put(host, file, 1);
    INFO("error: " << result.error << ", after " << result.seconds << " s");

    CHECK(result.completed);
    CHECK(result.status == 201);
    CHECK(result.seconds >= 2.5);
}

// The 2026-12-13 Prusa CORE One INDX report: PrusaLink took every byte in 29 s, then sent no reply for 26
// minutes, while Tinman showed "Uploading". The same file's next upload got its reply 3.7 s after the last byte.
TEST_CASE("A print host that sends no reply after the last byte is given up on", "[PrintHost][Upload]")
{
    LocalHost host([](tcp::socket &socket, const LocalHost::Request &request, const std::atomic_bool &stop) {
        read_body(socket, request);
        while (!stop)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
    GcodeFile    file(256 << 10);
    InfoLog      log;
    UploadResult result = monitored_put(host, file, 1, 2);
    INFO("error: " << result.error << ", after " << result.seconds << " s");

    CHECK_FALSE(result.completed);
    CHECK_THAT(result.error, Catch::Matchers::StartsWith(Http::UploadUnansweredError));
    CHECK(result.seconds >= 2.);
    CHECK(result.seconds < 30.);
    CHECK_THAT(log.line("Test upload: "), Catch::Matchers::ContainsSubstring("no reply after"));
    // What the user is shown.
    const std::string shown = format_error("", result.error, 0);
    CHECK_THAT(shown, Catch::Matchers::StartsWith("The printer received the whole file"));
    CHECK_THAT(shown, Catch::Matchers::ContainsSubstring(std::to_string(PrintHost::UploadReplyTimeout / 60) + " minutes"));
}

TEST_CASE("A print host upload logs its size, time and speed without the printer's address", "[PrintHost][Upload]")
{
    struct Case
    {
        const char *name;      // the host type, as logged
        const char *host_type; // host_type in the printer settings
        const char *version;   // the reply to GET /api/version
    };
    const auto c = GENERATE(Case{"PrusaLink", "prusalink", R"({"api":"2.0.0","text":"PrusaLink","capabilities":{"upload-by-put":true}})"},
                            Case{"PrusaLink", "prusalink", R"({"api":"0.1","text":"PrusaLink","capabilities":{"upload-by-put":false}})"},
                            Case{"OctoPrint", "octoprint", R"({"api":"0.1","text":"OctoPrint 1.10.0"})"},
                            Case{"Moonraker", "moonraker", ""});

    LocalHost host([&c](tcp::socket &socket, const LocalHost::Request &request, const std::atomic_bool &) {
        if (request.path == "/api/version")
            return reply(socket, 200, c.version);
        if (request.path == "/server/info")
            return reply(socket, 200, R"({"result":{"klippy_state":"ready"}})");
        read_body(socket, request);
        reply(socket, 201, R"({"item":{"path":"plate.gcode","root":"gcodes"},"print_started":false,"print_queued":false})");
    });
    DynamicPrintConfig config;
    config.set_deserialize_strict({{"host_type", c.host_type}, {"print_host", host.address()}, {"printhost_apikey", "test-key"},
                                   {"printhost_cafile", ""}, {"printhost_ssl_ignore_revoke", "0"}, {"printhost_authorization_type", "key"},
                                   {"printhost_user", ""}, {"printhost_password", ""}});
    std::unique_ptr<PrintHost> print_host(PrintHost::get_print_host(&config));
    REQUIRE(print_host);

    GcodeFile       file(256 << 10);
    PrintHostUpload upload;
    upload.source_path = file.path();
    upload.upload_path = "plate.gcode";
    std::vector<std::string> errors;
    InfoLog                  log;
    const bool               ok = print_host->upload(
        upload, [](Http::Progress, bool &) {}, [&](wxString error) { errors.push_back(error.ToStdString()); }, [](wxString, wxString) {});
    const std::string line = log.line(std::string(c.name) + " upload: ");
    INFO(c.version << "\n" << line);

    CHECK(ok);
    CHECK(errors.empty());
    CHECK_THAT(line, Catch::Matchers::ContainsSubstring(" bytes sent in "));
    CHECK_THAT(line, Catch::Matchers::ContainsSubstring(" KB/s), HTTP 201 after "));
    CHECK_THAT(line, !Catch::Matchers::ContainsSubstring("127.0.0.1"));
    CHECK_THAT(line, !Catch::Matchers::ContainsSubstring(host.address()));
}

namespace {

// A Moonraker on 127.0.0.1 that records each request's path and body, in order. gcode/script answers `script_status`.
struct RecordingMoonraker
{
    explicit RecordingMoonraker(int script_status = 200, bool print_started = false)
        : host([this, script_status, print_started](tcp::socket &socket, const LocalHost::Request &request, const std::atomic_bool &) {
            const std::string body = read_body_text(socket, request);
            {
                std::lock_guard<std::mutex> lock(mutex);
                requests.emplace_back(request.path, body);
            }
            if (request.path == "/server/info")
                return reply(socket, 200, R"({"result":{"klippy_state":"ready"}})");
            if (request.path == "/server/files/upload")
                return reply(socket, 201, std::string(R"({"item":{"path":"plate.gcode","root":"gcodes"},"print_started":)") +
                                              (print_started ? "true" : "false") + R"(,"print_queued":false})");
            if (request.path == "/" + printed_objects_query_path()) {
                std::lock_guard<std::mutex> lock(mutex);
                const std::string state = print_states.empty() ? "standby" : print_states.front();
                if (print_states.size() > 1)
                    print_states.erase(print_states.begin());
                if (state.empty())
                    return reply(socket, 500, "{}");
                return reply(socket, 200, R"({"result":{"status":{"print_stats":{"state":")" + state + R"(","filename":"other.gcode"}}}})");
            }
            if (request.path == "/printer/gcode/script")
                return script_status == 200 ? reply(socket, 200, R"({"result":"ok"})") :
                                              reply(socket, script_status, R"({"error":{"code":400,"message":"Unknown command"}})");
            if (request.path.rfind("/printer/objects/query", 0) == 0) {
                std::lock_guard<std::mutex> lock(mutex);
                return reply(socket, 200, objects_reply);
            }
            reply(socket, 200, R"({"result":"ok"})");
        })
    {}

    std::vector<std::string> paths()
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<std::string>    result;
        for (const auto &request : requests)
            if (request.first != "/server/info")
                result.push_back(request.first);
        return result;
    }
    std::string body(const std::string &path)
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto &request : requests)
            if (request.first == path)
                return request.second;
        return {};
    }

    std::mutex                                       mutex;
    std::vector<std::pair<std::string, std::string>> requests;
    std::string                                      objects_reply; // The answer to other /printer/objects/query
    std::vector<std::string>                         print_states;  // print_stats' state in turn, the last one repeating; "" fails
    LocalHost                                        host;
};

struct SentJob
{
    bool                     ok = false;
    std::vector<std::string> errors;
};

SentJob upload_to(RecordingMoonraker &moonraker, PrintHostPostUploadAction action, const std::string &box_script,
                          const std::string &map_script = {})
{
    DynamicPrintConfig config;
    config.set_deserialize_strict({{"host_type", "moonraker"}, {"print_host", moonraker.host.address()}, {"printhost_apikey", ""},
                                   {"printhost_cafile", ""}, {"printhost_ssl_ignore_revoke", "0"}, {"printhost_authorization_type", "key"},
                                   {"printhost_user", ""}, {"printhost_password", ""}});
    std::unique_ptr<PrintHost> print_host(PrintHost::get_print_host(&config));
    REQUIRE(print_host);

    GcodeFile       file(4 << 10);
    PrintHostUpload upload;
    upload.source_path = file.path();
    upload.upload_path = "plate.gcode";
    upload.post_action = action;
    if (!box_script.empty())
        upload.extended_info[QIDI_BOX_SCRIPT_KEY] = box_script;
    if (!map_script.empty())
        upload.extended_info[SNAPMAKER_EXTRUDER_MAP_KEY] = map_script;
    SentJob result;
    result.ok = print_host->upload(
        upload, [](Http::Progress, bool &) {}, [&](wxString error) { result.errors.push_back(error.ToStdString()); },
        [](wxString, wxString) {});
    return result;
}

const std::string box_script = "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\nSAVE_VARIABLE VARIABLE=value_t3 VALUE=\"'slot2'\"";

const std::string map_script = "SET_PRINT_EXTRUDER_MAP CONFIG_EXTRUDER=0 MAP_EXTRUDER=3\nSET_PRINT_USED_EXTRUDERS EXTRUDERS=3";

// A U1's print_task_config whose extruder map runs T0 on head `head0`.
std::string u1_heads(int head0)
{
    return std::string(R"({"result":{"status":{"print_task_config":{"filament_exist":[true,true,true,true],)"
                       R"("filament_type":["PLA","PLA","PLA","PLA"],"extruder_map_table":[)") +
           std::to_string(head0) + R"(,1,2,3]}}}})";
}

} // namespace

// The 2026-12-17 Qidi Plus 4 report: a job loads the slot its tool's saved variable names, so the slots are saved
// before the print starts, and Moonraker must not start it on upload.
TEST_CASE("A QIDI upload saves its Box slots before Moonraker starts the print", "[PrintHost][Upload][QidiBox]")
{
    RecordingMoonraker    moonraker;
    const SentJob upload = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, box_script);

    CHECK(upload.ok);
    CHECK(upload.errors.empty());
    CHECK(moonraker.paths() == std::vector<std::string>{"/" + printed_objects_query_path(), "/server/files/upload", "/" + printed_objects_query_path(),
                                                        "/printer/gcode/script", "/printer/print/start"});
    CHECK_THAT(moonraker.body("/server/files/upload"), Catch::Matchers::ContainsSubstring("name=\"print\"\r\n\r\nfalse"));
    CHECK(nlohmann::json::parse(moonraker.body("/printer/gcode/script")).value("script", "") == box_script);
    CHECK(nlohmann::json::parse(moonraker.body("/printer/print/start")).value("filename", "") == "plate.gcode");
}

TEST_CASE("A QIDI upload whose Box slots can't be saved is not started", "[PrintHost][Upload][QidiBox]")
{
    RecordingMoonraker    moonraker(400);
    const SentJob upload = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, box_script);

    CHECK_FALSE(upload.ok);
    REQUIRE(upload.errors.size() == 1);
    CHECK_THAT(upload.errors.front(), Catch::Matchers::ContainsSubstring("QIDI Box slots could not be set"));
    CHECK_THAT(upload.errors.front(), Catch::Matchers::ContainsSubstring("Unknown command"));
    CHECK(moonraker.paths() == std::vector<std::string>{"/" + printed_objects_query_path(), "/server/files/upload", "/" + printed_objects_query_path(),
                                                        "/printer/gcode/script"});
}

// The running job's filament changes read the same saved slots and head map.
TEST_CASE("A busy printer's slots and heads are left alone", "[PrintHost][Upload][QidiBox][Snapmaker]")
{
    const bool        qidi = GENERATE(true, false);
    const std::string box  = qidi ? box_script : std::string();
    const std::string map  = qidi ? std::string() : map_script;
    RecordingMoonraker moonraker;

    SECTION("Printing or paused: nothing is sent")
    {
        moonraker.print_states = {GENERATE("printing", "paused")};
        const SentJob upload   = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, box, map);
        CHECK_FALSE(upload.ok);
        REQUIRE(upload.errors.size() == 1);
        CHECK_THAT(upload.errors.front(), Catch::Matchers::ContainsSubstring("other.gcode"));
        CHECK_THAT(upload.errors.front(), Catch::Matchers::ContainsSubstring("Nothing was sent"));
        CHECK(moonraker.paths() == std::vector<std::string>{"/" + printed_objects_query_path()});
    }
    SECTION("A job that starts during the upload")
    {
        moonraker.print_states = {"complete", "printing"};
        const SentJob upload   = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, box, map);
        CHECK_FALSE(upload.ok);
        REQUIRE(upload.errors.size() == 1);
        CHECK_THAT(upload.errors.front(), Catch::Matchers::ContainsSubstring("the print was not started"));
        CHECK(moonraker.paths() == std::vector<std::string>{"/" + printed_objects_query_path(), "/server/files/upload",
                                                            "/" + printed_objects_query_path()});
    }
    SECTION("A state that can't be read")
    {
        moonraker.print_states = {""};
        const SentJob upload   = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, box, map);
        CHECK_FALSE(upload.ok);
        REQUIRE(upload.errors.size() == 1);
        CHECK_THAT(upload.errors.front(), Catch::Matchers::ContainsSubstring("couldn't read whether the printer is printing"));
        CHECK(moonraker.paths() == std::vector<std::string>{"/" + printed_objects_query_path()});
    }
    SECTION("Upload alone goes to a busy printer")
    {
        moonraker.print_states = {"printing"};
        CHECK(upload_to(moonraker, PrintHostPostUploadAction::None, box, map).ok);
        CHECK(moonraker.paths() == std::vector<std::string>{"/server/files/upload"});
    }
}

TEST_CASE("Box slots are only saved for a print that starts", "[PrintHost][Upload][QidiBox]")
{
    SECTION("Upload alone")
    {
        RecordingMoonraker    moonraker;
        const SentJob upload = upload_to(moonraker, PrintHostPostUploadAction::None, box_script);
        CHECK(upload.ok);
        CHECK(moonraker.paths() == std::vector<std::string>{"/server/files/upload"});
        CHECK_THAT(moonraker.body("/server/files/upload"), Catch::Matchers::ContainsSubstring("name=\"print\"\r\n\r\nfalse"));
    }
    SECTION("A print without Box slots is started by Moonraker, as before")
    {
        RecordingMoonraker    moonraker(200, true);
        const SentJob upload = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, "");
        CHECK(upload.ok);
        CHECK(moonraker.paths() == std::vector<std::string>{"/server/files/upload"});
        CHECK_THAT(moonraker.body("/server/files/upload"), Catch::Matchers::ContainsSubstring("name=\"print\"\r\n\r\ntrue"));
    }
}

// Filament sync plan (2026-12-17): a U1 job's tools run on the heads the extruder map gives, so Upload and Print sets the
// map, reads it back, and only then starts the print.
TEST_CASE("A U1 upload sets its extruder map and reads it back before starting the print", "[PrintHost][Upload][Snapmaker]")
{
    RecordingMoonraker moonraker;
    moonraker.objects_reply = u1_heads(3);
    const SentJob upload = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, {}, map_script);

    CHECK(upload.ok);
    CHECK(upload.errors.empty());
    CHECK(moonraker.paths() == std::vector<std::string>{"/" + printed_objects_query_path(), "/server/files/upload", "/" + printed_objects_query_path(),
                                                        "/printer/gcode/script", "/" + snapmaker_heads_query_path(), "/printer/print/start"});
    CHECK_THAT(moonraker.body("/server/files/upload"), Catch::Matchers::ContainsSubstring("name=\"print\"\r\n\r\nfalse"));
    CHECK(nlohmann::json::parse(moonraker.body("/printer/gcode/script")).value("script", "") == map_script);
}

TEST_CASE("A U1 upload whose extruder map doesn't read back is not started", "[PrintHost][Upload][Snapmaker]")
{
    RecordingMoonraker moonraker;
    moonraker.objects_reply = u1_heads(0);
    const SentJob upload = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, {}, map_script);

    CHECK_FALSE(upload.ok);
    REQUIRE(upload.errors.size() == 1);
    CHECK_THAT(upload.errors.front(), Catch::Matchers::ContainsSubstring("didn't report the extruder map"));
    CHECK(moonraker.paths() == std::vector<std::string>{"/" + printed_objects_query_path(), "/server/files/upload", "/" + printed_objects_query_path(),
                                                        "/printer/gcode/script", "/" + snapmaker_heads_query_path()});
}

TEST_CASE("A U1 upload whose extruder map is refused is not started", "[PrintHost][Upload][Snapmaker]")
{
    RecordingMoonraker    moonraker(400);
    const SentJob upload = upload_to(moonraker, PrintHostPostUploadAction::StartPrint, {}, map_script);

    CHECK_FALSE(upload.ok);
    REQUIRE(upload.errors.size() == 1);
    CHECK_THAT(upload.errors.front(), Catch::Matchers::ContainsSubstring("extruder map could not be set"));
    CHECK(moonraker.paths() == std::vector<std::string>{"/" + printed_objects_query_path(), "/server/files/upload", "/" + printed_objects_query_path(),
                                                        "/printer/gcode/script"});
}

TEST_CASE("A U1 extruder map is only set for a print that starts", "[PrintHost][Upload][Snapmaker]")
{
    RecordingMoonraker    moonraker;
    const SentJob upload = upload_to(moonraker, PrintHostPostUploadAction::None, {}, map_script);

    CHECK(upload.ok);
    CHECK(moonraker.paths() == std::vector<std::string>{"/server/files/upload"});
}

namespace {

// A Klipper printer on 127.0.0.1 with a running job of three objects, that skips what EXCLUDE_OBJECT names.
struct SkippingMoonraker
{
    enum class Answer { Ok, Refuse, GatewayTimeout, NeverSkip };

    explicit SkippingMoonraker(Answer answer = Answer::Ok)
        : host([this, answer](tcp::socket &socket, const LocalHost::Request &request, const std::atomic_bool &) {
            const std::string           body = read_body_text(socket, request);
            std::lock_guard<std::mutex> lock(mutex);
            if (request.path == "/" + printed_objects_query_path())
                return reply(socket, 200, status());
            if (request.path != "/printer/gcode/script")
                return reply(socket, 404, "{}");
            scripts.push_back(nlohmann::json::parse(body).value("script", ""));
            if (answer == Answer::Refuse)
                return reply(socket, 400, R"({"error":{"code":400,"message":"Unknown command:\"EXCLUDE_OBJECT\""}})");
            if (answer != Answer::NeverSkip)
                skipped.push_back(scripts.back().substr(std::string("EXCLUDE_OBJECT NAME=").size()));
            // Klipper may carry out a command whose reply a proxy gave up on.
            if (answer == Answer::GatewayTimeout)
                return reply(socket, 504, "<html>Gateway Time-out</html>");
            reply(socket, 200, R"({"result":"ok"})");
        })
    {}

    std::string status() const
    {
        const nlohmann::json objects = {{{"name", "A"}}, {{"name", "B"}}, {{"name", "C"}}};
        return nlohmann::json{{"result", {{"status", {{"print_stats", {{"state", "printing"}, {"filename", filename}, {"total_duration", 60}}},
                                                       {"exclude_object", {{"objects", objects}, {"excluded_objects", skipped}, {"current_object", "A"}}}}}}}}
            .dump();
    }
    Moonraker connect() const
    {
        DynamicPrintConfig config;
        config.set_deserialize_strict({{"print_host", host.address()}, {"printhost_apikey", ""}, {"printhost_cafile", ""},
                                       {"printhost_ssl_ignore_revoke", "0"}});
        return Moonraker(&config);
    }

    std::mutex               mutex;
    std::string              filename = "plate.gcode";
    std::vector<std::string> skipped, scripts;
    LocalHost                host;
};

struct Skip
{
    ObjectsPrint          seen, now;
    SkipObjectCheck       check = SkipObjectCheck::Ok;
    std::string           error;
    Moonraker::SkipResult result;

    Skip(SkippingMoonraker &printer, const std::string &name, const std::string &next_job = {})
    {
        const Moonraker moonraker = printer.connect();
        REQUIRE(moonraker.read_printed_objects(seen, error));
        if (!next_job.empty()) {
            std::lock_guard<std::mutex> lock(printer.mutex);
            printer.filename = next_job;
        }
        result = moonraker.skip_object(seen, name, now, check, error);
    }
};

} // namespace

TEST_CASE("Skipping an object sends its name and reads back that it is skipped", "[PrintHost][Moonraker][SkipObjects]")
{
    SkippingMoonraker printer;
    const Skip        skip(printer, "B");
    CHECK(skip.result == Moonraker::SkipResult::Skipped);
    CHECK(printer.scripts == std::vector<std::string>{"EXCLUDE_OBJECT NAME=B"});
    REQUIRE(skip.now.objects.size() == 3);
    CHECK_FALSE(skip.now.objects[0].skipped);
    CHECK(skip.now.objects[1].skipped);
    CHECK_FALSE(skip.now.objects[2].skipped);
}

TEST_CASE("Nothing is sent once another job is printing", "[PrintHost][Moonraker][SkipObjects]")
{
    SkippingMoonraker printer;
    const Skip        skip(printer, "B", "next.gcode");
    CHECK(skip.result == Moonraker::SkipResult::NotSent);
    CHECK(skip.check == SkipObjectCheck::OtherJob);
    CHECK(printer.scripts.empty());
}

TEST_CASE("A printer that refuses to skip gives its reason", "[PrintHost][Moonraker][SkipObjects]")
{
    SkippingMoonraker printer(SkippingMoonraker::Answer::Refuse);
    const Skip        skip(printer, "B");
    CHECK(skip.result == Moonraker::SkipResult::Refused);
    CHECK_THAT(skip.error, Catch::Matchers::ContainsSubstring("Unknown command"));
}

TEST_CASE("What the printer lists decides whether an object was skipped", "[PrintHost][Moonraker][SkipObjects]")
{
    SECTION("The reply was lost, but the object is listed")
    {
        SkippingMoonraker printer(SkippingMoonraker::Answer::GatewayTimeout);
        CHECK(Skip(printer, "B").result == Moonraker::SkipResult::Skipped);
    }
    SECTION("The command was accepted, but the object isn't listed")
    {
        SkippingMoonraker printer(SkippingMoonraker::Answer::NeverSkip);
        CHECK(Skip(printer, "B").result == Moonraker::SkipResult::Unconfirmed);
    }
}
