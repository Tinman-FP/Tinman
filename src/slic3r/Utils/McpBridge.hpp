#pragma once

#include <functional>
#include <istream>
#include <ostream>
#include <string>

#include <nlohmann/json.hpp>

namespace Slic3r {

// Assistant control over MCP (Model Context Protocol).
//
// A running Tinman with "Allow AI assistants to control Tinman" turned on serves tool calls on
// 127.0.0.1 (McpControlServer in slic3r/GUI). It writes the port and a per-launch key into
// mcp_control_file(data_dir), readable only by the user.
//
// `tinman --mcp [--datadir DIR]` runs run_mcp_bridge(): the MCP stdio server an assistant such as
// Claude starts. It lists the tools even while Tinman is closed, and forwards each call to the
// running Tinman that uses the same data directory.

// Request path and header the bridge and the server agree on.
inline constexpr const char* MCP_CONTROL_PATH = "/v1/call";

std::string mcp_control_file(const std::string& data_dir);

// The data directory Tinman uses when started without --datadir: a "data_dir" folder next to the
// application if there is one, otherwise the user's application data folder.
std::string mcp_default_data_dir(const std::string& argv0);

// The tools Tinman offers: [{name, description, inputSchema}], as MCP's tools/list returns them.
const nlohmann::json& mcp_tool_definitions();
bool                  mcp_is_tool(const std::string& name);

// Forwards one tool call to the running Tinman. Returns the server's reply
// ({"ok": true, "result": ...} or {"ok": false, "error": "..."}), or an ok=false reply explaining
// why Tinman could not be reached.
nlohmann::json mcp_call_tinman(const std::string& data_dir, const std::string& tool, const nlohmann::json& arguments);

using McpToolCaller = std::function<nlohmann::json(const std::string& tool, const nlohmann::json& arguments)>;

// Answers one JSON-RPC message from the MCP client. Returns null for notifications, which get no reply.
nlohmann::json mcp_handle_message(const nlohmann::json& message, const McpToolCaller& call_tool);

// Reads newline-delimited JSON-RPC messages from `in` until it closes, answering on `out`.
int run_mcp_bridge(const std::string& data_dir, std::istream& in, std::ostream& out);

} // namespace Slic3r
