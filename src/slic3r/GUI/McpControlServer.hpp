#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <nlohmann/json.hpp>

namespace Slic3r::GUI {

// Thrown by a tool on the GUI thread; the assistant receives the message as the tool's error.
class McpError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

// What a tool returns from the GUI thread. A tool that starts background work (slicing, arranging)
// sets `poll`: the server calls it on the GUI thread every quarter second until it returns a result
// or `timeout` passes.
struct McpToolOutcome
{
    nlohmann::json                                 result = nlohmann::json::object();
    std::function<std::optional<nlohmann::json>()> poll;
    std::chrono::seconds                           timeout{600};
};

using McpToolHandler = std::function<McpToolOutcome(const nlohmann::json& arguments)>;

class McpModalTracker;
struct McpToolRun;

// Serves assistant tool calls on 127.0.0.1 while "Allow AI assistants to control Tinman" is on.
// One request at a time: its tool runs on the GUI thread, so the window shows every step. Each
// launch picks a free port and a random key and writes both to mcp_control_file(data_dir), which
// only the user can read; requests without that key, or from a web page, are refused.
//
// The existing HttpServer only answers the OAuth redirect (GET on a fixed port, body ignored),
// so this is a separate, smaller server.
class McpControlServer
{
public:
    explicit McpControlServer(std::string data_dir);
    ~McpControlServer();

    McpControlServer(const McpControlServer&)            = delete;
    McpControlServer& operator=(const McpControlServer&) = delete;

    // Both are called on the GUI thread.
    void start();
    void stop();
    bool is_running() const { return m_thread.joinable(); }

private:
    void           serve();
    void           handle_connection(boost::asio::ip::tcp::socket socket);
    nlohmann::json run_tool(const std::string& tool, const nlohmann::json& arguments);
    nlohmann::json dialog_tool(const nlohmann::json& arguments);
    nlohmann::json read_dialog();
    nlohmann::json continue_run(const std::shared_ptr<McpToolRun>& run);
    bool           write_control_file() const;

    std::string                                     m_data_dir;
    std::string                                     m_token;
    unsigned short                                  m_port{0};
    std::atomic<bool>                               m_stopping{false};
    std::unique_ptr<boost::asio::io_context>        m_ioc;
    std::unique_ptr<boost::asio::ip::tcp::acceptor> m_acceptor;
    std::thread                                     m_thread;
    std::shared_ptr<McpModalTracker>                m_modals;
    std::map<std::string, McpToolHandler>           m_handlers;
    std::shared_ptr<McpToolRun>                     m_interrupted; // A tool waiting behind a dialog
    bool                                            m_announced{false};
};

} // namespace Slic3r::GUI
