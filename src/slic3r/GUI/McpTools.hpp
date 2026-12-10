#pragma once

#include <map>
#include <string>

#include "McpControlServer.hpp"

namespace Slic3r::GUI {

// The assistant tools named in mcp_tool_definitions(), except `dialog`, which the server answers
// itself. Each runs on the GUI thread and does what the matching control in the window does.
std::map<std::string, McpToolHandler> mcp_tool_handlers();

// Tells the user, at the first tool call after a launch, that an assistant is driving Tinman.
void mcp_announce_control();

} // namespace Slic3r::GUI
