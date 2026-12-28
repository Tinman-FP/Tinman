#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <boost/filesystem/fstream.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>

// McpTools.hpp brings in Boost.Asio: include it before the libslic3r headers, as McpTools.cpp does.
// In the other order clang-cl on Windows arm64 can't find CP_ACP in Asio's socket_ops.ipp.
#include "slic3r/GUI/McpControlServer.hpp"
#include "slic3r/GUI/McpTools.hpp"
#include "slic3r/Utils/McpBridge.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/ConfigResolutionTrace.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"

using json = nlohmann::json;
using namespace Slic3r;

namespace {

json request(int id, const std::string& method, json params = json::object())
{
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", std::move(params)}};
}

const McpToolCaller no_tinman = [](const std::string&, const json&) { return json{{"ok", false}, {"error", "not running"}}; };

} // namespace

TEST_CASE("MCP bridge: initialize answers with a version the client knows", "[mcp]")
{
    const json known = mcp_handle_message(request(1, "initialize", {{"protocolVersion", "2025-06-18"}}), no_tinman);
    CHECK(known["id"] == 1);
    CHECK(known["result"]["protocolVersion"] == "2025-06-18");
    CHECK(known["result"]["serverInfo"]["name"] == "tinman");
    CHECK(known["result"]["capabilities"].contains("tools"));

    const json unknown = mcp_handle_message(request(2, "initialize", {{"protocolVersion", "1999-01-01"}}), no_tinman);
    CHECK(unknown["result"]["protocolVersion"] == "2025-06-18");
}

TEST_CASE("MCP bridge: notifications get no reply, unknown methods an error", "[mcp]")
{
    CHECK(mcp_handle_message(json{{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, no_tinman).is_null());
    const json reply = mcp_handle_message(request(3, "resources/list"), no_tinman);
    CHECK(reply["error"]["code"] == -32601);
    CHECK(mcp_handle_message(request(4, "ping"), no_tinman)["result"] == json::object());
}

TEST_CASE("MCP bridge: tools are listed with object schemas and unique names", "[mcp]")
{
    const json tools = mcp_handle_message(request(5, "tools/list"), no_tinman)["result"]["tools"];
    REQUIRE(tools.is_array());
    std::set<std::string> names;
    for (const json& tool : tools) {
        CHECK(tool["inputSchema"]["type"] == "object");
        CHECK_FALSE(tool["description"].get<std::string>().empty());
        CHECK(names.insert(tool["name"].get<std::string>()).second);
    }
    CHECK(names.count("status") == 1);
    CHECK(names.count("slice") == 1);
    CHECK(names.count("dialog") == 1);
    // `print` is the one tool that sends to a printer, and it names the switch only the user can turn on.
    for (const std::string& name : names)
        CHECK((name == "print" || name.find("print") == std::string::npos));
    CHECK(names.count("print") == 1);
    for (const json& tool : mcp_tool_definitions())
        if (tool["name"] == "print")
            CHECK(tool["description"].get<std::string>().find("Allow AI assistants to send jobs to printers") != std::string::npos);
}

TEST_CASE("MCP bridge: screenshot and the sources of get_settings are offered", "[mcp]")
{
    const auto definition = [](const std::string& name) {
        for (const json& tool : mcp_tool_definitions())
            if (tool["name"] == name)
                return tool;
        return json();
    };
    const json screenshot = definition("screenshot");
    REQUIRE(screenshot.is_object());
    const json& options = screenshot["inputSchema"]["properties"];
    CHECK(options["view"]["enum"] == json{"prepare", "preview"});
    CHECK(options["camera"]["enum"].size() == 8);
    CHECK(options["width"]["maximum"] == 2048);
    CHECK(options["height"]["maximum"] == 2048);
    CHECK(options["all_layers"]["type"] == "boolean");
    CHECK_FALSE(screenshot["inputSchema"].contains("required")); // Every option has a default

    // Opt-in, so a call without it is answered as before.
    const json settings = definition("get_settings");
    CHECK(settings["inputSchema"]["properties"]["sources"]["type"] == "boolean");
    CHECK(settings["inputSchema"]["required"] == json{"type"});
}

TEST_CASE("MCP bridge: calibrate offers the filament slot to test", "[mcp]")
{
    const json tools = mcp_tool_definitions();
    const auto calibrate = std::find_if(tools.begin(), tools.end(), [](const json& tool) { return tool["name"] == "calibrate"; });
    REQUIRE(calibrate != tools.end());
    const json& schema = (*calibrate)["inputSchema"];
    CHECK(schema["properties"]["slot"]["type"] == "integer");
    CHECK(schema["properties"]["slot"]["minimum"] == 1);
    CHECK(schema["required"] == json{"test"}); // Without a slot it tests the filament open for editing, as before
}

TEST_CASE("MCP bridge: every tool has an implementation in Tinman", "[mcp]")
{
    const auto handlers = GUI::mcp_tool_handlers();
    for (const json& tool : mcp_tool_definitions()) {
        const std::string name = tool["name"];
        INFO(name);
        // The server answers `dialog` itself.
        CHECK((name == "dialog" || handlers.count(name) == 1));
    }
    for (const auto& [name, handler] : handlers) {
        INFO(name);
        CHECK(mcp_is_tool(name));
    }
}

TEST_CASE("MCP bridge: tool calls become MCP results", "[mcp]")
{
    const json unknown = mcp_handle_message(request(6, "tools/call", {{"name", "no_such_tool"}}), no_tinman);
    CHECK(unknown["error"]["code"] == -32602);

    const McpToolCaller tinman = [](const std::string& tool, const json& arguments) {
        return json{{"ok", true}, {"result", {{"tool", tool}, {"slot", arguments["slot"]}}}};
    };
    const json ok = mcp_handle_message(request(7, "tools/call", {{"name", "list_presets"}, {"arguments", {{"slot", 2}}}}), tinman);
    CHECK(ok["result"]["isError"] == false);
    const json body = json::parse(ok["result"]["content"][0]["text"].get<std::string>());
    CHECK(body["tool"] == "list_presets");
    CHECK(body["slot"] == 2);

    const json failed = mcp_handle_message(request(8, "tools/call", {{"name", "status"}}), no_tinman);
    CHECK(failed["result"]["isError"] == true);
    CHECK(failed["result"]["content"][0]["text"].get<std::string>().find("not running") != std::string::npos);
}

TEST_CASE("MCP bridge: a picture in a result becomes image content", "[mcp]")
{
    const McpToolCaller tinman = [](const std::string&, const json&) {
        return json{{"ok", true}, {"result", {{"view", "preview"}, {"image", {{"data", "iVBORw0KGgo="}, {"mimeType", "image/png"}}}}}};
    };
    const json reply = mcp_handle_message(request(9, "tools/call", {{"name", "screenshot"}}), tinman);
    CHECK(reply["result"]["isError"] == false);
    const json& content = reply["result"]["content"];
    REQUIRE(content.size() == 2);
    CHECK(content[0]["type"] == "text");
    const json text = json::parse(content[0]["text"].get<std::string>());
    CHECK(text["view"] == "preview");
    CHECK_FALSE(text.contains("image")); // Not sent twice
    CHECK(content[1] == json{{"type", "image"}, {"data", "iVBORw0KGgo="}, {"mimeType", "image/png"}});

    // A field named image that is not a picture stays in the text.
    const McpToolCaller other = [](const std::string&, const json&) {
        return json{{"ok", true}, {"result", {{"image", "plate_1.png"}}}};
    };
    const json plain = mcp_handle_message(request(10, "tools/call", {{"name", "status"}}), other);
    REQUIRE(plain["result"]["content"].size() == 1);
    CHECK(json::parse(plain["result"]["content"][0]["text"].get<std::string>())["image"] == "plate_1.png");
}

TEST_CASE("MCP tools: a setting's source names its preset, its slot and the objects that override it", "[mcp]")
{
    ConfigResolutionTrace trace;
    trace.record("layer_height", ConfigOptionFloat(0.2), {{ConfigOriginKind::SystemPreset, "0.20mm Standard"}});
    ConfigValueOrigin edit;
    edit.kind        = ConfigOriginKind::UnsavedEdit;
    edit.preset      = "My process";
    edit.parent      = "0.20mm Standard";
    edit.saved_value = "0.2";
    trace.record("layer_height", ConfigOptionFloat(0.16), {edit});
    ConfigValueOrigin pla{ConfigOriginKind::UserPreset, "My PLA", "Generic PLA", 1};
    ConfigValueOrigin petg{ConfigOriginKind::SystemPreset, "Generic PETG", "", 2};
    trace.record("nozzle_temperature", ConfigOptionInts({220, 250}), {pla, petg});

    Model        model;
    ModelObject* cube = model.add_object();
    cube->name        = "Cube";
    cube->config.set("layer_height", 0.12);
    ModelVolume* part = cube->add_volume(TriangleMesh(its_make_cube(10., 10., 10.)));
    part->name        = "Part";
    part->config.set("layer_height", 0.08);
    cube->layer_config_ranges[{2., 4.}].set("layer_height", 0.1);
    model.add_object()->name = "Plain";

    const json process = GUI::mcp_setting_source("layer_height", trace, 0, model);
    CHECK(process["effective_value"] == "0.16");
    REQUIRE(process["from"].size() == 1);
    CHECK(process["from"][0]["kind"] == "unsaved_edit");
    CHECK(process["from"][0]["preset"] == "My process");
    CHECK(process["from"][0]["parent"] == "0.20mm Standard");
    CHECK(process["from"][0]["saved_value"] == "0.2");
    CHECK(process["overrides"] == json::parse(R"([{"object": 1, "name": "Cube", "value": "0.12"},
                                                  {"object": 1, "part": "Part", "value": "0.08"},
                                                  {"object": 1, "height_range_mm": [2.0, 4.0], "value": "0.1"}])"));

    // A filament setting: only the slot asked about.
    const json second = GUI::mcp_setting_source("nozzle_temperature", trace, 2, model);
    CHECK(second["effective_value"] == "220,250");
    REQUIRE(second["from"].size() == 1);
    CHECK(second["from"][0] == json{{"kind", "system_preset"}, {"preset", "Generic PETG"}, {"slot", 2}});
    CHECK_FALSE(second.contains("overrides"));
    CHECK(GUI::mcp_setting_source("nozzle_temperature", trace, 1, model)["from"][0]["parent"] == "Generic PLA");

    // Keys the trace leaves out, such as printer connection secrets, have no source.
    trace.record("printhost_apikey", ConfigOptionString("secret"), {{ConfigOriginKind::UserPreset, "Printer"}});
    CHECK(GUI::mcp_setting_source("printhost_apikey", trace, 0, model) == json::object());
}

// The window shows a G-code path conflict only as a notification, so slice used to report none: a U1
// sign sliced with its prime tower printing through it (2026-12-18).
TEST_CASE("MCP slice: a G-code path conflict is a critical warning", "[mcp]")
{
    int        instance = 0; // Any object; the conflict check gives the prime tower none.
    const json tower    = GUI::mcp_conflict_warning(ConflictResult("WipeTower", "Sign", 0.3199, nullptr, &instance));
    CHECK(tower["level"] == "critical");
    CHECK(tower["message"] == "G-code paths conflict at Z = 0.32 mm: the prime tower and Sign print into each other. "
                              "Move them apart before printing.");
    CHECK(tower["conflict"] == json{{"objects", json::array({"the prime tower", "Sign"})}, {"z_mm", 0.32}});

    const json objects = GUI::mcp_conflict_warning(ConflictResult("Left", "Right", 1.2, &instance, &instance));
    CHECK(objects["conflict"]["objects"] == json::array({"Left", "Right"}));
}

TEST_CASE("MCP get_settings: printer connection secrets read as hidden", "[mcp]")
{
    DynamicPrintConfig config;
    config.set_key_value("printhost_apikey", new ConfigOptionString("abc123"));
    config.set_key_value("printhost_password", new ConfigOptionString(""));
    config.set_key_value("print_host", new ConfigOptionString("192.0.2.10"));
    config.set_key_value("layer_height", new ConfigOptionFloat(0.2));
    CHECK(GUI::mcp_setting_value(config, "printhost_apikey") == "(hidden)");
    CHECK(GUI::mcp_setting_value(config, "printhost_password").empty()); // Unset stays empty
    CHECK(GUI::mcp_setting_value(config, "print_host") == "(hidden)");
    CHECK(GUI::mcp_setting_value(config, "layer_height") == "0.2");
}

// The FibreSeek report of 2026-12-26: `print` waited 15 minutes for the printer to finish preparing, then
// answered with an error although the job had started.
TEST_CASE("MCP print: a printer that is preparing the job ends the wait", "[mcp]")
{
    const auto upload = [](const char* state) { return json{{"host", "printer.test"}, {"file", "a.gcode"}, {"state", state}}; };
    for (const char* state : {"queued", "uploading", "cancelling"})
        CHECK_FALSE(GUI::mcp_print_reply(upload(state)));

    const auto starting = GUI::mcp_print_reply(upload("starting"));
    REQUIRE(starting);
    CHECK((*starting)["sent"] == true);
    CHECK((*starting)["note"].get<std::string>().find("don't send it again") != std::string::npos);

    const auto completed = GUI::mcp_print_reply(upload("completed"));
    REQUIRE(completed);
    CHECK((*completed)["sent"] == true);
    CHECK_FALSE(completed->contains("note"));
    CHECK((*GUI::mcp_print_reply(upload("cancelled")))["sent"] == false);

    json failed     = upload("error");
    failed["error"] = "No space left.";
    CHECK_THROWS_WITH(GUI::mcp_print_reply(failed), Catch::Matchers::ContainsSubstring("printer.test failed: No space left."));
}

// The K2 Plus report of 2026-12-23: changing support_type and support_style in one call left the style at "default".
TEST_CASE("MCP change_settings: a setting goes in before the ones it resets", "[mcp]")
{
    const json                                             values  = {{"support_style", "snug"}, {"support_type", "normal(auto)"}, {"enable_support", 1}};
    const std::vector<std::pair<std::string, std::string>> ordered = GUI::mcp_ordered_settings(values, Preset::print_options());
    CHECK(ordered == std::vector<std::pair<std::string, std::string>>{
                         {"enable_support", "1"}, {"support_type", "normal(auto)"}, {"support_style", "snug"}});

    // A name the preset type doesn't have goes last, where the tab refuses it.
    CHECK(GUI::mcp_ordered_settings({{"a_typo", "1"}, {"layer_height", "0.2"}}, Preset::print_options()).back().first == "a_typo");
    CHECK(GUI::mcp_ordered_settings(json::object(), Preset::print_options()).empty());
}

TEST_CASE("MCP change_settings: a value the tab changed is reported", "[mcp]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict("support_type", "normal(auto)");
    config.set_deserialize_strict("support_style", "default");
    config.set_deserialize_strict("layer_height", "0.2");
    CHECK(GUI::mcp_adjusted_settings(config, {{"support_type", "normal(auto)"}, {"support_style", "tree_slim"}, {"layer_height", "0.20"}}) ==
          json{{"support_style", "default"}});
    CHECK(GUI::mcp_adjusted_settings(config, {{"layer_height", "0.2"}}).empty());
}

TEST_CASE("MCP add_part: a shape and size become an add menu's primitive and its size dialog's values", "[mcp]")
{
    using Primitive = std::pair<std::string, std::vector<double>>;
    CHECK(GUI::mcp_primitive("box", Vec3d(10., 20., 30.)) == Primitive{"Cube", {10., 20., 30.}});
    CHECK(GUI::mcp_primitive("cylinder", Vec3d(8., 8., 20.)) == Primitive{"Cylinder", {8., 20.}});
    CHECK(GUI::mcp_primitive("sphere", Vec3d(6., 6., 6.)) == Primitive{"Sphere", {6.}});
    CHECK_THROWS_AS(GUI::mcp_primitive("cylinder", Vec3d(8., 9., 20.)), GUI::McpError); // Upright and round only
    CHECK_THROWS_AS(GUI::mcp_primitive("sphere", Vec3d(6., 6., 7.)), GUI::McpError);
    CHECK_THROWS_AS(GUI::mcp_primitive("box", Vec3d(10., 0., 10.)), GUI::McpError);
    CHECK_THROWS_AS(GUI::mcp_primitive("cone", Vec3d(10., 10., 10.)), GUI::McpError);

    for (const json& tool : mcp_tool_definitions())
        if (tool["name"] == "add_part") {
            const json& schema = tool["inputSchema"];
            CHECK(schema["required"] == json{"object", "type", "size", "position"});
            CHECK(schema["properties"]["type"]["enum"] ==
                  json{"support_blocker", "support_enforcer", "modifier", "negative_volume", "part"});
            CHECK(schema["properties"]["shape"]["enum"] == json{"box", "cylinder", "sphere"});
        }
}

TEST_CASE("MCP list_objects: each part's type and its bounds on the object's plate", "[mcp]")
{
    Model        model;
    ModelObject* object = model.add_object();
    CHECK(GUI::mcp_object_parts(*object, Vec3d::Zero()).empty()); // No instance yet
    object->add_instance()->set_offset(Vec3d(320., 50., 0.));      // On a plate whose corner is at x 300
    object->add_volume(TriangleMesh(its_make_cube(20., 10., 10.)))->name = "Body"; // Centred: its offset is (10, 5, 5)
    ModelVolume* blocker = object->add_volume(TriangleMesh(its_make_cube(4., 4., 6.)), ModelVolumeType::SUPPORT_BLOCKER);
    blocker->name        = "Generic-Cube";
    blocker->set_offset(Vec3d(-5., 0., 3.));
    object->add_volume(TriangleMesh(its_make_cube(1., 1., 1.)), ModelVolumeType::PRECISE_SEAM_CENTER)->name = "Seam";

    const json parts = GUI::mcp_object_parts(*object, Vec3d(300., 0., 0.));
    REQUIRE(parts.size() == 3);
    CHECK(parts[0] == json::parse(R"({"part": 1, "name": "Body", "type": "part",
                                      "bounds_mm": {"min": [20, 50, 0], "max": [40, 60, 10]}})"));
    CHECK(parts[1] == json::parse(R"({"part": 2, "name": "Generic-Cube", "type": "support_blocker",
                                      "bounds_mm": {"min": [13, 48, 0], "max": [17, 52, 6]}})"));
    CHECK(parts[2]["type"] == "precise_seam_center"); // Types add_part doesn't make keep the project file's name
}

// The Snapmaker U1 report of 2026-12-26: export made a missing folder, save_project failed on one.
TEST_CASE("MCP save_project and export: a missing folder is made", "[mcp]")
{
    namespace fs       = boost::filesystem;
    const fs::path dir = fs::temp_directory_path() / fs::unique_path("tinman-mcp-%%%%-%%%%");
    const fs::path job = dir / "prints" / "2026-12-26 bracket" / "job.3mf";

    GUI::mcp_make_parent_folder(job.string());
    CHECK(fs::is_directory(job.parent_path()));
    CHECK_FALSE(fs::exists(job));
    CHECK_NOTHROW(GUI::mcp_make_parent_folder(job.string())); // Already there
    CHECK_NOTHROW(GUI::mcp_make_parent_folder("job.3mf"));    // Names no folder

    // A file where the folder should go is reported, not replaced.
    fs::ofstream(dir / "taken") << "keep";
    CHECK_THROWS_WITH(GUI::mcp_make_parent_folder((dir / "taken" / "job.3mf").string()),
                      Catch::Matchers::ContainsSubstring("could not create the folder"));
    CHECK(fs::file_size(dir / "taken") == 4);
    fs::remove_all(dir);
}

TEST_CASE("MCP bridge: stdio loop answers line by line and survives bad input", "[mcp]")
{
    const auto data_dir = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("tinman-mcp-%%%%-%%%%");
    boost::filesystem::create_directories(data_dir);

    std::istringstream in("not json\n\n" + request(1, "ping").dump() + "\n" +
                          request(2, "tools/call", {{"name", "status"}}).dump() + "\n" +
                          json{{"jsonrpc", "2.0"}, {"id", 3}, {"method", "initialize"}, {"params", {{"protocolVersion", 7}}}}.dump() + "\n");
    std::ostringstream out;
    CHECK(run_mcp_bridge(data_dir.string(), in, out) == 0);

    std::istringstream lines(out.str());
    std::string        line;
    std::vector<json>  replies;
    while (std::getline(lines, line))
        replies.push_back(json::parse(line));
    REQUIRE(replies.size() == 4);
    CHECK(replies[0]["error"]["code"] == -32700);
    CHECK(replies[1]["id"] == 1);
    // No Tinman runs on this data directory, so the call explains how to start it.
    CHECK(replies[2]["result"]["isError"] == true);
    CHECK(replies[2]["result"]["content"][0]["text"].get<std::string>().find("Preferences") != std::string::npos);
    // A protocolVersion of the wrong type is an error reply, not a crash.
    CHECK(replies[3]["error"]["code"] == -32602);

    boost::filesystem::remove_all(data_dir);
}
