#include "McpBridge.hpp"

#include <array>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <istream>
#include <ostream>
#include <sstream>
#include <string>
#include <utility>

#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/field.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/parser.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/verb.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/system_error.hpp>

#include "libslic3r/Utils.hpp"
#include "libslic3r_version.h"

namespace Slic3r {

using json = nlohmann::json;
namespace http = boost::beast::http;

namespace {

const char* const NOT_RUNNING_HELP =
    "Start Tinman, then turn on Preferences > General > \"Allow AI assistants to control Tinman\". "
    "The setting stays on for that data directory.";

json failure(const std::string& error) { return json{{"ok", false}, {"error", error}}; }

// Protocol revisions this server has been checked against, newest first.
const std::array<const char*, 4> PROTOCOL_VERSIONS = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};

json rpc_result(const json& id, json result) { return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}; }

json rpc_error(const json& id, int code, const std::string& message)
{
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

const char* const INSTRUCTIONS =
    "These tools drive a running Tinman slicer in its own window, so the user can watch without giving up "
    "the mouse or keyboard. Call `status` first. Every tool waits until Tinman has finished; slicing returns "
    "print time, filament and warnings. If Tinman opens a dialog the reply says so: read it and answer it "
    "with the `dialog` tool. `screenshot` returns a picture of the 3D view in Prepare or Preview. Only `print` "
    "sends a job to a printer, and only if the user has allowed it in Tinman's Preferences.";

} // namespace

std::string mcp_control_file(const std::string& data_dir)
{
    return (boost::filesystem::path(data_dir) / "mcp_control.json").string();
}

// Mirrors GUI_App::init_app_config(), which needs a wxApp to ask for the folder.
std::string mcp_default_data_dir(const std::string& argv0)
{
#ifdef __linux__
    (void) argv0;
    return default_data_dir();
#else
    namespace fs = boost::filesystem;
    boost::system::error_code ec;
    fs::path                  app_folder = fs::absolute(fs::path(argv0), ec).parent_path();
#ifdef __APPLE__
    app_folder = app_folder.parent_path().parent_path().parent_path(); // Out of Tinman.app/Contents/MacOS
#endif
    if (fs::is_directory(app_folder / "data_dir", ec))
        return (app_folder / "data_dir").string();
#ifdef _WIN32
    const char* base = std::getenv("APPDATA");
    return (fs::path(base != nullptr ? base : "") / SLIC3R_APP_NAME).string();
#else
    const char* home = std::getenv("HOME");
    return (fs::path(home != nullptr ? home : "") / "Library" / "Application Support" / SLIC3R_APP_NAME).string();
#endif
#endif
}

json mcp_call_tinman(const std::string& data_dir, const std::string& tool, const json& arguments)
{
    const std::string path = mcp_control_file(data_dir);
    json              control;
    {
        std::ifstream file(path);
        if (!file)
            return failure("Tinman isn't running with assistant control on for the data directory " + data_dir + ". " +
                           NOT_RUNNING_HELP);
        control = json::parse(file, nullptr, false);
    }
    if (!control.is_object() || !control.contains("port") || !control.contains("token"))
        return failure("Tinman's control file " + path + " is unreadable. Restart Tinman.");

    const auto        port  = control["port"].get<unsigned short>();
    const std::string token = control["token"].get<std::string>();
    try {
        boost::asio::io_context      ioc;
        boost::asio::ip::tcp::socket socket(ioc);
        boost::system::error_code    ec;
        socket.connect({boost::asio::ip::address_v4::loopback(), port}, ec);
        if (ec)
            return failure("Tinman isn't running (nothing answers on port " + std::to_string(port) + "). " + NOT_RUNNING_HELP);

        http::request<http::string_body> request{http::verb::post, MCP_CONTROL_PATH, 11};
        request.set(http::field::host, "127.0.0.1:" + std::to_string(port));
        request.set(http::field::authorization, "Bearer " + token);
        request.set(http::field::content_type, "application/json");
        request.body() = json{{"tool", tool}, {"arguments", arguments}}.dump();
        request.prepare_payload();
        http::write(socket, request);

        boost::beast::flat_buffer                buffer;
        http::response_parser<http::string_body> parser;
        parser.body_limit(64 * 1024 * 1024);
        http::read(socket, buffer, parser);
        const auto& response = parser.get();
        json        reply    = json::parse(response.body(), nullptr, false);
        if (response.result() == http::status::unauthorized)
            return failure("Tinman refused the control key. Restart Tinman and try again.");
        if (!reply.is_object())
            return failure("Tinman sent an unreadable reply (HTTP " + std::to_string(response.result_int()) + ").");
        return reply;
    } catch (const boost::system::system_error& e) {
        // The code's message, since what() adds the source location.
        return failure("Lost the connection to Tinman (" + e.code().message() +
                       "). It may have quit, or assistant control was turned off; `status` tells which.");
    } catch (const std::exception& e) {
        return failure(std::string("Lost the connection to Tinman: ") + e.what());
    }
}

json mcp_handle_message(const json& message, const McpToolCaller& call_tool)
{
    if (!message.is_object() || !message.contains("method"))
        return message.contains("id") ? rpc_error(message["id"], -32600, "Invalid request") : json();
    const std::string method = message["method"].get<std::string>();
    if (!message.contains("id"))
        return json(); // A notification, e.g. notifications/initialized
    const json& id     = message["id"];
    const json  params = message.value("params", json::object());

    if (method == "initialize") {
        const std::string requested = params.value("protocolVersion", "");
        std::string       version   = PROTOCOL_VERSIONS[1];
        for (const char* known : PROTOCOL_VERSIONS)
            if (requested == known)
                version = known;
        return rpc_result(id, {{"protocolVersion", version},
                               {"capabilities", {{"tools", {{"listChanged", false}}}}},
                               {"serverInfo", {{"name", "tinman"}, {"version", SoftFever_VERSION}}},
                               {"instructions", INSTRUCTIONS}});
    }
    if (method == "ping")
        return rpc_result(id, json::object());
    if (method == "tools/list")
        return rpc_result(id, {{"tools", mcp_tool_definitions()}});
    if (method == "tools/call") {
        const std::string name = params.value("name", "");
        if (!mcp_is_tool(name))
            return rpc_error(id, -32602, "Unknown tool: " + name);
        const json reply = call_tool(name, params.value("arguments", json::object()));
        const bool ok    = reply.value("ok", false);
        json       body  = ok ? reply.value("result", json::object()) : reply;
        body.erase("ok");
        // A picture in the result, such as `screenshot`'s, goes to the client as image content.
        const json image = body.is_object() ? body.value("image", json()) : json();
        const bool has_image = image.is_object() && image.value("data", json()).is_string() && image.value("mimeType", json()).is_string();
        if (has_image)
            body.erase("image");
        json content = json::array({{{"type", "text"}, {"text", body.dump(2)}}});
        if (has_image)
            content.push_back({{"type", "image"}, {"data", image["data"]}, {"mimeType", image["mimeType"]}});
        return rpc_result(id, {{"content", std::move(content)}, {"isError", !ok}});
    }
    return rpc_error(id, -32601, "Method not found: " + method);
}

int run_mcp_bridge(const std::string& data_dir, std::istream& in, std::ostream& out)
{
    const McpToolCaller call = [&data_dir](const std::string& tool, const json& arguments) {
        return mcp_call_tinman(data_dir, tool, arguments);
    };
    std::string line;
    while (std::getline(in, line)) {
        if (line.find_first_not_of(" \t\r") == std::string::npos)
            continue;
        const json message = json::parse(line, nullptr, false);
        json       reply;
        if (message.is_discarded()) {
            reply = rpc_error(nullptr, -32700, "Parse error");
        } else {
            try {
                reply = mcp_handle_message(message, call);
            } catch (const std::exception& e) {
                // A field of the wrong type, for example.
                reply = rpc_error(message.is_object() ? message.value("id", json()) : json(), -32602, std::string("Invalid params: ") + e.what());
            }
        }
        if (!reply.is_null())
            out << reply.dump() << '\n' << std::flush;
    }
    return 0;
}

} // namespace Slic3r
