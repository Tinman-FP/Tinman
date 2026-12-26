#include "McpControlServer.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/core/tcp_stream.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>

#include <wx/app.h>
#include <wx/bmpcbox.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/ctrlsub.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/html/htmlwin.h>
#include <wx/modalhook.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/strconv.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/tglbtn.h>
#include <wx/types.h>
#include <wx/unichar.h>
#include <wx/weakref.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

#include "McpTools.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/RadioGroup.hpp"
#include "Widgets/SpinInput.hpp"
#include "Widgets/TextInput.hpp"
#include "slic3r/Utils/AsioUtils.hpp"
#include "slic3r/Utils/McpBridge.hpp"

namespace Slic3r::GUI {

using json      = nlohmann::json;
namespace asio  = boost::asio;
namespace beast = boost::beast;
namespace http  = beast::http;
using Clock     = std::chrono::steady_clock;

namespace {

json ok_reply(json result) { return json{{"ok", true}, {"result", std::move(result)}}; }
json error_reply(const std::string& error) { return json{{"ok", false}, {"error", error}}; }

std::string random_token()
{
    std::random_device              device;
    std::uniform_int_distribution<> nibble(0, 15);
    std::string                     token;
    for (int i = 0; i < 64; ++i)
        token += "0123456789abcdef"[nibble(device)];
    return token;
}

bool equal_in_constant_time(const std::string& a, const std::string& b)
{
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

std::string plain_label(wxString label)
{
    label.Replace("&", "");
    label.Trim(true).Trim(false);
    return label.ToStdString(wxConvUTF8);
}

// A text that only decorates, such as the arrow between a filament and its printer slot in the Creality
// send dialog: arrows, bullets, dashes and punctuation. It names nothing, so it is neither a control's
// label nor a text worth reading out.
bool is_decoration(const wxString& text)
{
    for (const wxUniChar c : text) {
        const wxUint32 code = c.GetValue();
        const bool decorative = (code < 0x80 && (std::isspace(static_cast<int>(code)) || std::ispunct(static_cast<int>(code)))) ||
                                (code >= 0x2000 && code <= 0x206F) || // General punctuation: dashes, bullets
                                (code >= 0x2190 && code <= 0x21FF) || // Arrows
                                (code >= 0x25A0 && code <= 0x25FF);   // Geometric shapes
        if (!decorative)
            return false;
    }
    return true;
}

std::string lowercase(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// A control the assistant can change, in the order the dialog lays them out.
struct DialogControl
{
    enum class Kind { Text, Choice, Check } kind;
    wxWindow* window;
};

// The visible texts, controls and buttons of a dialog.
struct DialogParts
{
    json                       texts = json::array();
    std::vector<DialogControl> controls;
    std::vector<wxWindow*>     buttons;
};

bool is_button(wxWindow* window) { return dynamic_cast<wxButton*>(window) != nullptr || dynamic_cast<::Button*>(window) != nullptr; }

bool is_control(wxWindow* window)
{
    return is_button(window) || dynamic_cast<::RadioGroup*>(window) != nullptr || dynamic_cast<::ComboBox*>(window) != nullptr ||
           dynamic_cast<wxChoice*>(window) != nullptr || dynamic_cast<wxBitmapComboBox*>(window) != nullptr ||
           dynamic_cast<::CheckBox*>(window) != nullptr ||
           dynamic_cast<wxCheckBox*>(window) != nullptr || dynamic_cast<wxTextCtrl*>(window) != nullptr ||
           dynamic_cast<::TextInput*>(window) != nullptr || dynamic_cast<::SpinInput*>(window) != nullptr;
}

// A window that only shows text: a static text, or a drawn label such as the rows of Preferences.
bool is_text(wxWindow* window)
{
    if (dynamic_cast<wxStaticText*>(window) != nullptr)
        return true;
    return !is_control(window) && dynamic_cast<wxStaticBox*>(window) == nullptr && window->GetChildren().empty() &&
           !plain_label(window->GetLabel()).empty();
}

void collect_parts(wxWindow* window, DialogParts& parts)
{
    for (wxWindow* child : window->GetChildren()) {
        if (!child->IsShown())
            continue;
        // wxBitmapComboBox: the Creality send dialog's printer slot for each filament.
        if (dynamic_cast<::RadioGroup*>(child) != nullptr || dynamic_cast<::ComboBox*>(child) != nullptr ||
            dynamic_cast<wxChoice*>(child) != nullptr || dynamic_cast<wxBitmapComboBox*>(child) != nullptr) {
            parts.controls.push_back({DialogControl::Kind::Choice, child});
        } else if (dynamic_cast<::CheckBox*>(child) != nullptr || dynamic_cast<wxCheckBox*>(child) != nullptr) {
            parts.controls.push_back({DialogControl::Kind::Check, child});
        } else if (is_button(child)) {
            if (child->IsEnabled() && !plain_label(child->GetLabel()).empty())
                parts.buttons.push_back(child);
        } else if (auto* field = dynamic_cast<wxTextCtrl*>(child)) {
            if (field->IsEditable())
                parts.controls.push_back({DialogControl::Kind::Text, field});
        } else if (auto* html = dynamic_cast<wxHtmlWindow*>(child)) {
            parts.texts.push_back(plain_label(html->ToText()));
        } else if (is_text(child)) {
            if (std::string label = plain_label(child->GetLabel()); !label.empty() && !is_decoration(child->GetLabel()))
                parts.texts.push_back(std::move(label));
        } else {
            collect_parts(child, parts);
        }
    }
}

// The text the user reads a control by: the text before it in its row, or after a checkbox, or the
// box around it; for a dialog laid out without sizers, the text before it among its siblings.
std::string control_label(const DialogControl& control)
{
    wxWindow* self = control.window;
    if (dynamic_cast<::TextInput*>(self->GetParent()) != nullptr || dynamic_cast<::SpinInput*>(self->GetParent()) != nullptr)
        self = self->GetParent(); // Tinman's inputs draw a frame around their wxTextCtrl
    if (auto* check = dynamic_cast<wxCheckBox*>(self); check != nullptr && !check->GetLabel().empty())
        return plain_label(check->GetLabel());
    const bool is_check = control.kind == DialogControl::Kind::Check;

    if (wxSizer* row = self->GetContainingSizer()) {
        std::string before, after;
        bool        passed = false;
        for (wxSizerItem* item : row->GetChildren()) {
            wxWindow* window = item->GetWindow();
            if (window == self) {
                passed = true;
            } else if (window != nullptr && window->IsShown() && is_text(window) && !is_decoration(window->GetLabel())) {
                if (!passed)
                    before = plain_label(window->GetLabel());
                else if (after.empty())
                    after = plain_label(window->GetLabel());
            }
        }
        if (!before.empty())
            return before;
        if (is_check && !after.empty())
            return after;
        if (auto* box = dynamic_cast<wxStaticBoxSizer*>(row))
            return plain_label(box->GetStaticBox()->GetLabel());
    }

    wxWindow* parent = self->GetParent();
    if (parent == nullptr)
        return {};
    std::string before, after;
    bool        passed = false;
    for (wxWindow* sibling : parent->GetChildren()) {
        if (sibling == self) {
            passed = true;
            continue;
        }
        const bool text = is_text(sibling) && !is_decoration(sibling->GetLabel());
        if (!sibling->IsShown() || (!text && dynamic_cast<wxStaticBox*>(sibling) == nullptr))
            continue;
        if (!passed)
            before = plain_label(sibling->GetLabel());
        else if (after.empty() && text)
            after = plain_label(sibling->GetLabel());
    }
    return is_check && !after.empty() ? after : before;
}

std::vector<std::string> choice_options(wxWindow* window)
{
    std::vector<std::string> options;
    if (auto* group = dynamic_cast<::RadioGroup*>(window)) {
        for (wxWindow* child : group->GetChildren())
            if (dynamic_cast<::Button*>(child) != nullptr)
                options.push_back(plain_label(child->GetLabel()));
    } else if (auto* items = dynamic_cast<wxItemContainerImmutable*>(window)) {
        for (unsigned int i = 0; i < items->GetCount(); ++i)
            options.push_back(plain_label(items->GetString(i)));
    }
    return options;
}

int choice_selection(wxWindow* window)
{
    if (auto* group = dynamic_cast<::RadioGroup*>(window))
        return group->GetSelection();
    if (auto* items = dynamic_cast<wxItemContainerImmutable*>(window))
        return items->GetSelection();
    return -1;
}

bool check_value(wxWindow* window)
{
    if (auto* check = dynamic_cast<wxCheckBox*>(window))
        return check->GetValue();
    if (auto* toggle = dynamic_cast<::CheckBox*>(window))
        return toggle->GetValue();
    return false;
}

// The controls only the user may change are given this name, such as the option that lets assistants
// send jobs to printers, and so are the buttons only the user may press (Skip, in the Skip Object window).
bool user_only(const wxWindow* window) { return window->GetName() == "user_only"; }

json describe_dialog(wxDialog* dialog)
{
    DialogParts parts;
    collect_parts(dialog, parts);
    json description = {{"title", plain_label(dialog->GetTitle())}};
    if (auto* message = dynamic_cast<wxMessageDialog*>(dialog)) {
        parts.texts.insert(parts.texts.begin(), plain_label(message->GetMessage()));
        if (!message->GetExtendedMessage().empty())
            parts.texts.push_back(plain_label(message->GetExtendedMessage()));
        description["system_dialog"] = true;
    }
    json controls = json::array();
    for (size_t i = 0; i < parts.controls.size(); ++i) {
        const DialogControl& control = parts.controls[i];
        json                 entry   = {{"index", i}, {"label", control_label(control)}};
        switch (control.kind) {
        case DialogControl::Kind::Text:
            entry["kind"]  = "text";
            entry["value"] = static_cast<wxTextCtrl*>(control.window)->GetValue().ToStdString(wxConvUTF8);
            break;
        case DialogControl::Kind::Choice: {
            const std::vector<std::string> options  = choice_options(control.window);
            const int                      selected = choice_selection(control.window);
            entry["kind"]                           = "choice";
            entry["options"]                        = options;
            entry["value"] = selected >= 0 && selected < static_cast<int>(options.size()) ? json(options[selected]) : json();
            break;
        }
        case DialogControl::Kind::Check:
            entry["kind"]  = "checkbox";
            entry["value"] = check_value(control.window);
            break;
        }
        if (!control.window->IsEnabled())
            entry["enabled"] = false;
        if (user_only(control.window))
            entry["user_only"] = true;
        controls.push_back(entry);
    }
    // Texts that only label a control are left to the control.
    json texts = json::array();
    for (const json& text : parts.texts)
        if (std::none_of(controls.begin(), controls.end(), [&text](const json& c) { return c["label"] == text; }))
            texts.push_back(text);
    description["text"] = texts;
    if (!controls.empty())
        description["controls"] = controls;
    json buttons = json::array(), user_only_buttons = json::array();
    for (wxWindow* button : parts.buttons)
        (user_only(button) ? user_only_buttons : buttons).push_back(plain_label(button->GetLabel()));
    description["buttons"] = buttons;
    if (!user_only_buttons.empty())
        description["user_only_buttons"] = user_only_buttons;
    return description;
}

// Sends the event the control sends when the user changes it, so the dialog reacts as it would.
void notify_changed(wxWindow* window, wxEventType type, int value)
{
    wxCommandEvent event(type, window->GetId());
    event.SetInt(value);
    event.SetEventObject(window);
    window->GetEventHandler()->ProcessEvent(event);
}

void set_control(const DialogControl& control, const json& value)
{
    wxWindow* window = control.window;
    if (user_only(window))
        throw McpError("Only the user can change \"" + control_label(control) + "\".");
    if (!window->IsEnabled())
        throw McpError("\"" + control_label(control) + "\" is disabled.");
    switch (control.kind) {
    case DialogControl::Kind::Text:
        static_cast<wxTextCtrl*>(window)->SetValue(wxString::FromUTF8(value.is_string() ? value.get<std::string>() : value.dump()));
        if (window->HasFlag(wxTE_PROCESS_ENTER)) // Fields that commit on Enter, as Preferences' number fields do
            notify_changed(window, wxEVT_TEXT_ENTER, 0);
        return;
    case DialogControl::Kind::Check: {
        if (!value.is_boolean())
            throw McpError("A checkbox takes true or false.");
        const bool on = value.get<bool>();
        if (auto* check = dynamic_cast<wxCheckBox*>(window)) {
            check->SetValue(on);
            notify_changed(window, wxEVT_CHECKBOX, on);
        } else {
            static_cast<::CheckBox*>(window)->SetValue(on);
            notify_changed(window, wxEVT_TOGGLEBUTTON, on);
        }
        return;
    }
    case DialogControl::Kind::Choice: {
        const std::vector<std::string> options = choice_options(window);
        const std::string              wanted  = lowercase(value.is_string() ? value.get<std::string>() : value.dump());
        const auto found = std::find_if(options.begin(), options.end(), [&](const std::string& o) { return lowercase(o) == wanted; });
        if (found == options.end())
            throw McpError("\"" + control_label(control) + "\" has no option " + value.dump() + ". Options: " + json(options).dump());
        const int index = static_cast<int>(found - options.begin());
        if (auto* group = dynamic_cast<::RadioGroup*>(window)) {
            group->SetSelection(index); // Sends its own event
        } else if (auto* combo = dynamic_cast<::ComboBox*>(window)) {
            combo->SetSelection(index);
            notify_changed(window, wxEVT_COMBOBOX, index);
        } else if (auto* bitmap_combo = dynamic_cast<wxBitmapComboBox*>(window)) {
            bitmap_combo->SetSelection(index);
            notify_changed(window, wxEVT_COMBOBOX, index);
        } else {
            static_cast<wxChoice*>(window)->SetSelection(index);
            notify_changed(window, wxEVT_CHOICE, index);
        }
        return;
    }
    }
}

} // namespace

// Follows every modal dialog Tinman shows, so a tool that opens one can hand it to the assistant
// instead of waiting behind it. `open` is used on the GUI thread only.
class McpModalTracker : public wxModalDialogHook
{
public:
    // GUI thread only.
    std::vector<wxDialog*>   open;
    std::map<wxDialog*, int> busy; // Dialogs running the handler of a button the assistant pressed

    // Read by the server thread.
    std::atomic<int>      depth{0};
    std::atomic<unsigned> shown{0};
    std::atomic<int>      handlers{0};    // Button handlers still running
    std::atomic<bool>     waiting{false}; // The top dialog waits for an answer, not for its own handler

    McpModalTracker() { Register(); }
    ~McpModalTracker() override { Unregister(); }

    void set_busy(wxDialog* dialog, bool is_busy)
    {
        if (is_busy) {
            ++busy[dialog];
            ++handlers;
        } else {
            if (auto it = busy.find(dialog); it != busy.end() && --it->second <= 0)
                busy.erase(it);
            --handlers;
        }
        update();
    }

protected:
    int Enter(wxDialog* dialog) override
    {
        open.push_back(dialog);
        ++depth;
        ++shown;
        update();
        return wxID_NONE; // Let it show
    }
    void Exit(wxDialog* dialog) override
    {
        // Dialogs shown before the tracker existed (Preferences, which turns it on) also end here.
        const auto found = std::find(open.begin(), open.end(), dialog);
        if (found == open.end())
            return;
        open.erase(found);
        --depth;
        update();
    }

private:
    void update() { waiting = !open.empty() && busy.count(open.back()) == 0; }
};

namespace {

// One piece of work queued on the GUI thread, and its result.
struct GuiCall
{
    std::mutex              mutex;
    std::condition_variable done_cv;
    bool                    done{false};
    json                    value;
};

std::shared_ptr<GuiCall> post_to_gui(std::function<json()> work)
{
    auto call = std::make_shared<GuiCall>();
    wxTheApp->CallAfter([call, work = std::move(work)]() {
        json result;
        try {
            result = work();
        } catch (const std::exception& e) {
            result = error_reply(e.what());
        }
        {
            std::lock_guard<std::mutex> lock(call->mutex);
            call->value = std::move(result);
            call->done  = true;
        }
        call->done_cv.notify_all();
    });
    return call;
}

enum class GuiWait { Done, Stopping, Dialog, Timeout };

// Waits for a GUI call in short slices, so a stop and a dialog the call opened are noticed.
GuiWait wait_for_gui(GuiCall& call, const std::atomic<bool>& stopping, const McpModalTracker& modals, unsigned shown_before,
                     std::chrono::seconds timeout)
{
    const auto                   until = Clock::now() + timeout;
    std::unique_lock<std::mutex> lock(call.mutex);
    while (!call.done) {
        if (stopping)
            return GuiWait::Stopping;
        if (modals.shown != shown_before)
            return GuiWait::Dialog;
        if (Clock::now() > until)
            return GuiWait::Timeout;
        call.done_cv.wait_for(lock, std::chrono::milliseconds(100));
    }
    return GuiWait::Done;
}

// The "dialog" of an ok reply, or null.
json reply_dialog(const json& reply)
{
    if (!reply.value("ok", false) || !reply.contains("result") || !reply["result"].is_object())
        return json();
    return reply["result"].value("dialog", json());
}

} // namespace

// A tool call in progress: its start on the GUI thread, then its polls. It pauses when a dialog
// appears and continues once the assistant has answered the dialog.
struct McpToolRun
{
    std::string                          tool;
    std::shared_ptr<GuiCall>             call;
    std::function<std::optional<json>()> poll;         // Written by the start on the GUI thread,
    std::chrono::seconds                 poll_timeout{}; // read after it is done
    Clock::time_point                    deadline;
    Clock::time_point                    paused_since{}; // Waiting for the assistant to answer a dialog
    bool                                 polling{false};
};

McpControlServer::McpControlServer(std::string data_dir) : m_data_dir(std::move(data_dir)) {}

McpControlServer::~McpControlServer() { stop(); }

bool McpControlServer::write_control_file() const
{
    const std::string path = mcp_control_file(m_data_dir);
    const std::string temp = path + ".tmp";
#ifdef _WIN32
    const long pid = static_cast<long>(::GetCurrentProcessId());
#else
    const long pid = static_cast<long>(::getpid());
#endif
    const std::string body = json{{"port", m_port}, {"token", m_token}, {"pid", pid}}.dump(2);
#ifdef _WIN32
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        file << body;
        if (!file)
            return false;
    }
#else
    // Readable by the user only: the key lets a program drive Tinman.
    const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return false;
    const bool written = ::write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
    ::close(fd);
    if (!written)
        return false;
#endif
    boost::system::error_code ec;
    boost::filesystem::rename(temp, path, ec);
    return !ec;
}

void McpControlServer::start()
{
    if (is_running())
        return;
    try {
        m_ioc      = std::make_unique<asio::io_context>();
        m_acceptor = std::make_unique<asio::ip::tcp::acceptor>(*m_ioc, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
        m_port     = m_acceptor->local_endpoint().port();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Assistant control: cannot listen on 127.0.0.1: " << e.what();
        m_acceptor.reset();
        m_ioc.reset();
        return;
    }
    m_token = random_token();
    if (!write_control_file()) {
        BOOST_LOG_TRIVIAL(error) << "Assistant control: cannot write " << mcp_control_file(m_data_dir);
        m_acceptor.reset();
        m_ioc.reset();
        return;
    }
    m_modals    = std::make_shared<McpModalTracker>();
    m_handlers  = mcp_tool_handlers();
    m_announced = false;
    m_stopping  = false;
    m_thread    = std::thread([this] { serve(); });
    BOOST_LOG_TRIVIAL(info) << "Assistant control: listening on 127.0.0.1:" << m_port;
}

void McpControlServer::stop()
{
    if (!is_running())
        return;
    m_stopping = true;
    asio::post(*m_ioc, [this] {
        boost::system::error_code ignored;
        m_acceptor->close(ignored);
        m_ioc->stop(); // Also ends a read from a client that sends nothing
    });
    m_thread.join();
    m_acceptor.reset();
    m_ioc.reset();
    m_modals.reset();
    m_interrupted.reset();
    boost::system::error_code ignored;
    boost::filesystem::remove(mcp_control_file(m_data_dir), ignored);
    BOOST_LOG_TRIVIAL(info) << "Assistant control: stopped";
}

void McpControlServer::serve()
{
    while (!m_stopping) {
        asio::ip::tcp::socket socket(*m_ioc);
        if (run_until_done(*m_ioc, m_stopping, [&](auto&& handler) { m_acceptor->async_accept(socket, handler); }))
            continue; // Stopping, or a client that gave up
        try {
            handle_connection(std::move(socket));
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "Assistant control: " << e.what();
        }
    }
}

void McpControlServer::handle_connection(asio::ip::tcp::socket socket)
{
    beast::tcp_stream                       stream(std::move(socket));
    beast::flat_buffer                      buffer;
    http::request_parser<http::string_body> parser;
    parser.body_limit(4 * 1024 * 1024);
    stream.expires_after(std::chrono::seconds(10));
    if (run_until_done(*m_ioc, m_stopping, [&](auto&& handler) { http::async_read(stream, buffer, parser, handler); }))
        return;
    const auto& request = parser.get();

    auto              status   = http::status::ok;
    json              reply;
    const std::string host     = std::string(request[http::field::host]);
    const std::string port     = std::to_string(m_port);
    const bool        own_host = host == "127.0.0.1:" + port || host == "localhost:" + port;
    if (request.method() != http::verb::post || request.target() != MCP_CONTROL_PATH) {
        status = http::status::not_found;
        reply  = error_reply("Unknown request");
    } else if (!own_host || request.find(http::field::origin) != request.end()) {
        // Browsers always send Origin, and a page using a rebound DNS name shows it in Host.
        status = http::status::forbidden;
        reply  = error_reply("Requests from web pages are refused");
    } else if (!equal_in_constant_time(std::string(request[http::field::authorization]), "Bearer " + m_token)) {
        status = http::status::unauthorized;
        reply  = error_reply("Wrong key");
    } else {
        const json body = json::parse(request.body(), nullptr, false);
        if (!body.is_object() || !body.contains("tool") || !body["tool"].is_string()) {
            status = http::status::bad_request;
            reply  = error_reply("Expected {\"tool\": name, \"arguments\": {...}}");
        } else {
            const json arguments = body.value("arguments", json::object());
            try {
                reply = run_tool(body["tool"].get<std::string>(), arguments.is_object() ? arguments : json::object());
            } catch (const std::exception& e) { // An argument of the wrong type, for example
                reply = error_reply(e.what());
            }
        }
    }

    http::response<http::string_body> response{status, request.version()};
    response.set(http::field::content_type, "application/json");
    response.keep_alive(false);
    response.body() = reply.dump(-1, ' ', false, json::error_handler_t::replace); // Names from files may not be UTF-8
    response.prepare_payload();
    stream.expires_after(std::chrono::seconds(30));
    run_until_done(*m_ioc, m_stopping, [&](auto&& handler) { http::async_write(stream, response, handler); });
    beast::error_code ignored;
    stream.socket().shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
}

json McpControlServer::run_tool(const std::string& tool, const json& arguments)
{
    if (tool == "dialog")
        return dialog_tool(arguments);
    const auto handler = m_handlers.find(tool);
    if (handler == m_handlers.end())
        return error_reply("Unknown tool: " + tool);
    if (m_interrupted)
        return error_reply("Tinman is still in `" + m_interrupted->tool +
                           "`, which is waiting on a dialog. Read and answer it with the `dialog` tool first.");
    if (m_modals->depth > 0)
        return error_reply("Tinman is showing a dialog. Read and answer it with the `dialog` tool first.");

    if (!m_announced) {
        m_announced = true;
        post_to_gui([] {
            mcp_announce_control();
            return json();
        });
    }

    auto run          = std::make_shared<McpToolRun>();
    run->tool         = tool;
    run->deadline     = Clock::now() + std::chrono::seconds(120);
    run->call         = post_to_gui([run, work = handler->second, arguments]() {
        McpToolOutcome outcome = work(arguments);
        run->poll              = std::move(outcome.poll);
        run->poll_timeout      = outcome.timeout;
        return ok_reply(std::move(outcome.result));
    });
    return continue_run(run);
}

// Waits for the run's current GUI call, then polls, until the tool finishes, a dialog appears,
// the time limit passes or Tinman closes.
json McpControlServer::continue_run(const std::shared_ptr<McpToolRun>& run)
{
    m_interrupted.reset();
    if (run->paused_since != Clock::time_point{}) {
        // The time the assistant took to answer is not the tool's: a send dialog read and answered over a
        // few minutes used up a `print` call's time to start.
        run->deadline += Clock::now() - run->paused_since;
        run->paused_since = {};
    }
    const auto dialog_reply = [&]() {
        m_interrupted     = run;
        run->paused_since = Clock::now();
        return ok_reply(json{{"status", "waiting_for_dialog"},
                             {"tool", run->tool},
                             {"dialog", read_dialog()},
                             {"next", "Answer it with the `dialog` tool; `" + run->tool + "` then finishes and returns its result."}});
    };
    Clock::time_point held_since{}; // Since when a dialog has held up the polls
    for (;;) {
        if (!run->call) {
            // Between polls; the start succeeded.
            if (Clock::now() > run->deadline)
                return error_reply("`" + run->tool + "` is still running after its time limit. Check with `status`.");
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            // A dialog the tool brought up, such as the slicing warnings an export shows, comes before its result:
            // the work may finish behind the dialog, and the result would then leave it in the next tool's way.
            if (m_modals->waiting) {
                if (held_since == Clock::time_point{})
                    held_since = Clock::now();
                else if (Clock::now() - held_since > std::chrono::milliseconds(500))
                    return dialog_reply();
                continue;
            }
            held_since = {};
            run->call  = post_to_gui([poll = run->poll, modals = m_modals]() {
                if (modals->waiting) // Opened since the check above; the next round reports it.
                    return json();
                std::optional<json> result = poll();
                return result ? ok_reply(std::move(*result)) : json();
            });
        }

        enum class Ended { Done, Dialog, Timeout, Stopped } ended = Ended::Timeout;
        {
            Clock::time_point            dialog_since{}; // Since when a dialog has been open
            std::unique_lock<std::mutex> lock(run->call->mutex);
            for (;;) {
                if (run->call->done) {
                    ended = Ended::Done;
                    break;
                }
                if (m_stopping) {
                    ended = Ended::Stopped;
                    break;
                }
                if (!m_modals->waiting) {
                    dialog_since = {};
                } else if (dialog_since == Clock::time_point{}) {
                    dialog_since = Clock::now();
                } else if (Clock::now() - dialog_since > std::chrono::milliseconds(500)) {
                    // Tools only start with no dialog open, so one that stays open is in the tool's way.
                    // `waiting` skips a dialog whose answer is still being handled; the short wait covers
                    // the moment between a dialog closing and the one below it continuing.
                    ended = Ended::Dialog;
                    break;
                }
                if (Clock::now() > run->deadline + std::chrono::seconds(30)) {
                    ended = Ended::Timeout;
                    break;
                }
                run->call->done_cv.wait_for(lock, std::chrono::milliseconds(100));
            }
        }

        if (ended == Ended::Stopped)
            return error_reply("Tinman is closing.");
        if (ended == Ended::Timeout)
            return error_reply("Tinman did not finish `" + run->tool + "` in time. It may be busy; check with `status`.");
        if (ended == Ended::Dialog)
            return dialog_reply();

        json value = std::move(run->call->value);
        run->call.reset();
        if (!run->polling) {
            if (!value.value("ok", false) || !run->poll)
                return value;
            run->polling  = true;
            run->deadline = Clock::now() + run->poll_timeout;
            continue;
        }
        if (!value.is_null())
            return value;
    }
}

// Reads the open dialog, or answers it: fills its fields, then presses a button. A tool that was
// waiting behind the dialog then carries on, and its result is returned.
json McpControlServer::dialog_tool(const json& arguments)
{
    const json        action_arg = arguments.value("action", json("read"));
    const std::string action     = action_arg.is_string() ? action_arg.get<std::string>() : "";
    if (action != "read" && action != "answer")
        return error_reply("`action` is \"read\" or \"answer\"");
    if (arguments.contains("button") && !arguments["button"].is_string())
        return error_reply("`button` is a button's name");
    if (m_modals->depth == 0) {
        if (m_interrupted) {
            const auto run    = m_interrupted; // continue_run() clears m_interrupted
            json       result = continue_run(run);
            if (result.value("ok", false) && result["result"].is_object())
                result["result"]["note"] = "The dialog had already closed; this is `" + run->tool + "`'s result.";
            return result;
        }
        return ok_reply(json{{"dialog", nullptr}, {"note", "No dialog is open."}});
    }
    if (action == "read")
        return ok_reply(json{{"dialog", read_dialog()}});

    const int      depth_before    = m_modals->depth;
    const unsigned shown_before    = m_modals->shown;
    const int      handlers_before = m_modals->handlers;
    auto           call         = post_to_gui([modals = m_modals, arguments]() -> json {
        if (modals->open.empty())
            return ok_reply(json{{"dialog", nullptr}});
        wxDialog* dialog = modals->open.back();

        DialogParts parts;
        collect_parts(dialog, parts);
        // The button is checked first, so a wrong name changes nothing.
        const std::string wanted = lowercase(arguments.value("button", ""));
        const auto        button = std::find_if(parts.buttons.begin(), parts.buttons.end(),
                                                [&](wxWindow* b) { return lowercase(plain_label(b->GetLabel())) == wanted; });
        const bool        close  = button == parts.buttons.end() && wanted == "close" && dynamic_cast<wxMessageDialog*>(dialog) == nullptr;
        if (!wanted.empty() && button == parts.buttons.end() && !close) {
            if (dynamic_cast<wxMessageDialog*>(dialog) != nullptr)
                throw McpError("This is a system dialog that only the user can answer.");
            throw McpError("No button \"" + arguments.value("button", "") + "\". Buttons: " + describe_dialog(dialog)["buttons"].dump());
        }
        if (button != parts.buttons.end() && user_only(*button))
            throw McpError("Only the user can press \"" + plain_label((*button)->GetLabel()) + "\".");
        const json set = arguments.value("set", json::object()); // Kept alive for the loop
        for (const auto& [key, value] : set.items()) {
            size_t index = parts.controls.size();
            try {
                index = std::stoul(key);
            } catch (const std::exception&) {}
            if (index >= parts.controls.size())
                throw McpError("The dialog has no control " + key + "; `read` lists them by index.");
            set_control(parts.controls[index], value);
        }
        if (wanted.empty()) // Only filled in: show how the dialog responded
            return ok_reply(json{{"dialog", describe_dialog(dialog)}});
        // Pressed after this call returns, because the button may open another dialog and wait in it.
        // Until its handler returns, the dialog is busy rather than waiting for an answer.
        modals->set_busy(dialog, true);
        wxWeakRef<wxWindow> target(close ? static_cast<wxWindow*>(dialog) : *button);
        wxTheApp->CallAfter([modals, dialog, target, close]() {
            if (target && close) {
                target->Close(); // The title bar's close button, for a dialog without Close or Cancel
            } else if (target) {
                wxCommandEvent event(wxEVT_BUTTON, target->GetId());
                event.SetEventObject(target.get());
                target->GetEventHandler()->ProcessEvent(event);
            }
            modals->set_busy(dialog, false);
        });
        return ok_reply(json{{"pressed", close ? std::string("Close") : plain_label((*button)->GetLabel())}});
    });

    switch (wait_for_gui(*call, m_stopping, *m_modals, shown_before, std::chrono::seconds(30))) {
    case GuiWait::Done: break;
    case GuiWait::Stopping: return error_reply("Tinman is closing.");
    case GuiWait::Timeout: return error_reply("Tinman did not respond.");
    case GuiWait::Dialog:
        // A control's own handler opened a dialog; the rest of the answer waits until it closes.
        return ok_reply(json{{"dialog_opened", read_dialog()},
                             {"note", "Changing a control opened this dialog. Answer it; the button you named is "
                                      "pressed after it closes."}});
    }
    json reply;
    {
        std::lock_guard<std::mutex> lock(call->mutex);
        reply = std::move(call->value);
    }
    if (!reply.value("ok", false) || !reply["result"].contains("pressed"))
        return reply;

    // Wait for the button's handler to return, or for it to open another dialog.
    const auto until = Clock::now() + std::chrono::seconds(3);
    while (m_modals->handlers > handlers_before && m_modals->shown == shown_before && Clock::now() < until && !m_stopping)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const std::string pressed = reply["result"]["pressed"];
    if (m_interrupted) {
        const auto run    = m_interrupted;
        json       result = continue_run(run);
        if (result.value("ok", false) && result["result"].is_object())
            result["result"]["answered_dialog_with"] = pressed;
        return result;
    }
    if (m_modals->shown != shown_before)
        reply["result"]["next_dialog"] = read_dialog();
    else if (m_modals->handlers > handlers_before)
        reply["result"]["note"] = "Tinman is still working on the answer; check with `status` or `dialog`.";
    else if (m_modals->depth >= depth_before)
        reply["result"]["dialog_still_open"] = read_dialog();
    return reply;
}

// The dialog on top, or null. Unlike `dialog` with "read", it never resumes a waiting tool.
json McpControlServer::read_dialog()
{
    auto call = post_to_gui([modals = m_modals]() -> json {
        return ok_reply(json{{"dialog", modals->open.empty() ? json() : describe_dialog(modals->open.back())}});
    });
    if (wait_for_gui(*call, m_stopping, *m_modals, m_modals->shown, std::chrono::seconds(30)) != GuiWait::Done)
        return json();
    std::lock_guard<std::mutex> lock(call->mutex);
    return reply_dialog(call->value);
}

} // namespace Slic3r::GUI
