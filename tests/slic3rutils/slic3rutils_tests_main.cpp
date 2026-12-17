#include <catch2/catch_all.hpp>
#include <fstream>
#include <limits>

#include <catch2/catch_test_macros.hpp>
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <slic3r/plugin/PluginManager.hpp>
#include <slic3r/plugin/PythonInterpreter.hpp>

#include "catch2/interfaces/catch_interfaces_reporter.hpp"
#include "slic3r/GUI/TaskManager.hpp"
#include "slic3r/Utils/BBLNetworkPlugin.hpp"
#include "slic3r/Utils/CrealityPrint.hpp"
#include "libslic3r/MaterialType.hpp"
#include "slic3r/Utils/CrealityPrintAgent.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/OrcaCloudServiceAgent.hpp"
#include "slic3r/Utils/OrcaPrinterAgent.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "slic3r/Utils/SnapmakerPrinterAgent.hpp"
#include "slic3r/Utils/RecentProjectThumbnailCache.hpp"

namespace {

// Finalizes the embedded interpreter once, after the last test case, and never between cases.
// CPython cannot be reinitialized after Py_Finalize (a second init aborts inside _datetime), and
// the app likewise finalizes it only at exit, so the per-test fixtures tear down only the
// PluginManager. Running at the end of the run, rather than from a static destructor, also keeps
// shutdown()'s logging ahead of boost::log's teardown.
class PythonInterpreterRunEnd final : public Catch::EventListenerBase
{
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunEnded(const Catch::TestRunStats&) override
    {
        if (!Slic3r::PythonInterpreter::instance().is_initialized())
            return;
        Slic3r::PluginManager::instance().shutdown();
        Slic3r::PythonInterpreter::instance().shutdown();
    }
};

} // namespace

CATCH_REGISTER_LISTENER(PythonInterpreterRunEnd)

namespace {
class SelectionTestAgent : public Slic3r::OrcaPrinterAgent {
public:
    SelectionTestAgent() : OrcaPrinterAgent("") {}
    int disconnects = 0;
    int callback_writes = 0;
    int connect_result = 0;
    std::function<void()> on_disconnect;
    Slic3r::QueueOnMainFn queue;

    int connect_printer(const Slic3r::PrinterConnectionParams&) override { return connect_result; }
    int disconnect_printer() override
    {
        ++disconnects;
        if (on_disconnect) on_disconnect();
        return 0;
    }
    int set_queue_on_main_fn(Slic3r::QueueOnMainFn fn) override
    {
        ++callback_writes;
        queue = std::move(fn);
        return 0;
    }
};

Slic3r::PrinterConnectionParams lan(const std::string& dev_id)
{
    Slic3r::PrinterConnectionParams params;
    params.dev_id  = dev_id;
    params.host    = "fixture";
    params.use_ssl = true;
    return params;
}
}

TEST_CASE("Reselecting a cached printer agent leaves live callbacks untouched", "[PrinterHandoff][TinMan]")
{
    auto first = std::make_shared<SelectionTestAgent>();
    auto second = std::make_shared<SelectionTestAgent>();
    Slic3r::NetworkAgent network(nullptr, first);
    int dispatched = 0;
    network.set_queue_on_main_fn([&](std::function<void()> fn) { ++dispatched; fn(); });
    const auto writes = first->callback_writes;
    for (int repeat = 0; repeat < 20; ++repeat)
        network.set_printer_agent(first);
    CHECK(first->disconnects == 0);
    CHECK(first->callback_writes == writes);
    REQUIRE(first->queue);
    first->queue([] {});
    CHECK(dispatched == 1);

    network.set_printer_agent(second);
    CHECK(first->disconnects == 1);
    CHECK_FALSE(first->queue);
    REQUIRE(second->queue);
    CHECK(network.get_printer_agent() == second);
    second->queue([] {});
    CHECK(dispatched == 2);

    // 2.5.1 detaches the agent on nullptr, as GUI shutdown does.
    network.set_printer_agent(nullptr);
    CHECK(network.get_printer_agent() == nullptr);
    CHECK(second->disconnects == 1);
    CHECK_FALSE(second->queue);
    network.set_printer_agent(first);
    CHECK(second->disconnects == 1);
    REQUIRE(first->queue);
    CHECK(first->disconnects == 1);
}

TEST_CASE("Queued LAN success cannot survive a printer switch or same-device reconnect", "[PrinterHandoff][TinMan]")
{
    auto agent = std::make_shared<SelectionTestAgent>();
    Slic3r::NetworkAgent network(nullptr, agent);
    CHECK(network.lan_connection_generation("h2d") == 0);
    CHECK_FALSE(network.is_current_lan_connection("h2d", 0));
    REQUIRE(network.connect_printer(lan("h2d")) == 0);
    const auto original = network.lan_connection_generation("h2d");
    REQUIRE(original != 0);
    CHECK(network.is_current_lan_connection("h2d", original));
    CHECK(network.lan_connection_generation("x1c") == 0);
    CHECK_FALSE(network.is_current_lan_connection("x1c", original));
    network.set_printer_agent(agent);
    CHECK(network.is_current_lan_connection("h2d", original));

    int sends = 0;
    auto queued_success = [&] {
        if (network.is_current_lan_connection("h2d", original)) ++sends;
    };
    queued_success();
    CHECK(sends == 1);
    REQUIRE(network.connect_printer(lan("x1c")) == 0);
    queued_success();
    CHECK(sends == 1);
    CHECK(network.lan_connection_generation("h2d") == 0);
    REQUIRE(network.connect_printer(lan("h2d")) == 0);
    queued_success();
    CHECK(sends == 1);
    CHECK(network.lan_connection_generation("h2d") > original);

    const auto replacement = network.lan_connection_generation("h2d");
    REQUIRE(network.connect_printer(lan("h2d")) == 0);
    CHECK_FALSE(network.is_current_lan_connection("h2d", replacement));
    CHECK(network.is_current_lan_connection("h2d", network.lan_connection_generation("h2d")));
}

TEST_CASE("LAN ownership is invalidated before transport teardown", "[PrinterHandoff][TinMan]")
{
    auto agent = std::make_shared<SelectionTestAgent>();
    Slic3r::NetworkAgent network(nullptr, agent);
    REQUIRE(network.connect_printer(lan("h2d")) == 0);
    const auto generation = network.lan_connection_generation("h2d");
    agent->on_disconnect = [&] { CHECK_FALSE(network.is_current_lan_connection("h2d", generation)); };
    SECTION("Explicit disconnect") { CHECK(network.disconnect_printer() == 0); }
    SECTION("Different transport") { network.set_printer_agent(std::make_shared<SelectionTestAgent>()); }
    CHECK(agent->disconnects == 1);
    CHECK(network.lan_connection_generation("h2d") == 0);
}

TEST_CASE("Rejected LAN connections cannot authorize queued requests", "[PrinterHandoff][TinMan]")
{
    auto agent = std::make_shared<SelectionTestAgent>();
    Slic3r::NetworkAgent network(nullptr, agent);
    REQUIRE(network.connect_printer(lan("h2d")) == 0);
    const auto generation = network.lan_connection_generation("h2d");
    agent->connect_result = -1;
    CHECK(network.connect_printer(lan("h2d")) == -1);
    CHECK(network.lan_connection_generation("h2d") == 0);
    CHECK_FALSE(network.is_current_lan_connection("h2d", generation));
    CHECK(network.connect_printer(lan("")) == -1);
    CHECK_FALSE(network.is_current_lan_connection("", 0));
    Slic3r::NetworkAgent absent(nullptr, nullptr);
    CHECK(absent.connect_printer(lan("h2d")) == -1);
    CHECK(absent.lan_connection_generation("h2d") == 0);
}

TEST_CASE("Recent thumbnail lookup never opens the original project", "[TinMan][ThumbnailCache]")
{
    const auto directory = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("tinman-thumbnails-%%%%-%%%%");
    const Slic3r::RecentProjectThumbnailCache cache(directory);
    const std::string project = "/unavailable-volume/cloud-placeholder.3mf";
    const std::string png = std::string("\x89PNG\r\n\x1a\n", 8) + "fixture";
    CHECK(cache.read(project).empty());
    cache.write(project, png);
    CHECK(cache.read(project) == png);
    CHECK(cache.read(project + ".other").empty());
    cache.write(project, "invalid PNG");
    CHECK(cache.read(project) == png);
    cache.write(project, png + "updated");
    CHECK(cache.read(project) == png + "updated");
    cache.write(project + ".oversized", png + std::string(2 * 1024 * 1024, 'x'));
    CHECK(cache.read(project + ".oversized").empty());
    boost::filesystem::remove_all(directory);
}

TEST_CASE("Cloud profile sessions invalidate account changes without invalidating token refresh", "[CloudSnapshot][TinMan]")
{
    Slic3r::OrcaCloudServiceAgent agent("");
    const auto logged_out = agent.get_profile_session();
    CHECK_FALSE(logged_out.logged_in);
    REQUIRE(agent.set_user_session("fixture-token", "account-a", "fixture", "Fixture", "", "", false));
    const auto original = agent.get_profile_session();
    CHECK_FALSE(logged_out.matches(original));
    REQUIRE(agent.set_user_session("refreshed-token", "account-a", "fixture", "Fixture", "", "", false));
    CHECK(original.matches(agent.get_profile_session()));
    REQUIRE(agent.set_user_session("other-token", "account-b", "fixture", "Fixture", "", "", false));
    CHECK_FALSE(original.matches(agent.get_profile_session()));
    REQUIRE(agent.set_user_session("new-token", "account-a", "fixture", "Fixture", "", "", false));
    CHECK_FALSE(original.matches(agent.get_profile_session()));
    CHECK(agent.get_profile_session().revision > original.revision);
}

TEST_CASE("Empty cloud protocol results start with defined state", "[CloudSnapshot][TinMan]")
{
    Slic3r::SyncPullResponse pull;
    CHECK(pull.next_cursor == 0);
    CHECK(pull.upserts.empty());
    CHECK(pull.deletes.empty());
    Slic3r::SyncPushResult push;
    CHECK_FALSE(push.success);
    CHECK_FALSE(push.server_deleted);
    CHECK(push.http_code == 0);
    CHECK(push.new_updated_time == 0);
    CHECK(push.server_version.updated_time == 0);
    CHECK(push.server_version.created_time == 0);
    Slic3r::SyncState state;
    CHECK(state.last_sync_timestamp == 0);
}

TEST_CASE("Incremental cloud timestamps preserve the full protocol width", "[CloudCursor][TinMan]")
{
    const long long stamp = GENERATE(0LL, 2300000000LL, 1788633045717LL, std::numeric_limits<long long>::max());
    const nlohmann::json body = {
        {"next_cursor", stamp},
        {"upserts", {{{"id", "fixture-id"}, {"name", "Fixture"}, {"updated_time", stamp}, {"created_time", stamp},
                      {"content", {{"type", "filament"}, {"nozzle_temperature", {"280", "285"}}}}}}},
        {"deletes", {"removed-id"}}
    };
    const auto parsed = Slic3r::parse_orca_sync_pull_response(body.dump());
    CHECK(parsed.next_cursor == stamp);
    REQUIRE(parsed.upserts.size() == 1);
    CHECK(parsed.upserts.front().updated_time == stamp);
    CHECK(parsed.upserts.front().created_time == stamp);
    CHECK(parsed.upserts.front().content == body["upserts"][0]["content"]);
    CHECK(parsed.deletes == std::vector<std::string>{"removed-id"});
    CHECK(Slic3r::parse_orca_sync_timestamp(body["upserts"][0], "updated_time") == stamp);
}

TEST_CASE("Incremental cloud timestamps reject unsafe values", "[CloudCursor][TinMan]")
{
    const auto invalid = GENERATE("-1", "1.5", "true", "null", "\"123\"", "[]", "18446744073709551615");
    const nlohmann::json body = {{"updated_time", nlohmann::json::parse(invalid)}};
    CHECK_THROWS(Slic3r::parse_orca_sync_timestamp(body, "updated_time"));
}

TEST_CASE("Incremental cloud responses cannot advance past malformed data", "[CloudCursor][TinMan]")
{
    auto body = nlohmann::json{{"next_cursor", 1788633045717LL}, {"upserts", nlohmann::json::array()},
                             {"deletes", nlohmann::json::array()}};
    SECTION("Missing upserts") { body.erase("upserts"); }
    SECTION("Wrong upserts type") { body["upserts"] = "invalid"; }
    SECTION("Wrong deletes type") { body["deletes"] = "invalid"; }
    SECTION("Missing profile identity") { body["upserts"].push_back({{"name", "Fixture"}, {"content", nlohmann::json::object()}}); }
    SECTION("Missing profile content") { body["upserts"].push_back({{"id", "fixture-id"}, {"name", "Fixture"}}); }
    SECTION("Empty deletion identity") { body["deletes"].push_back(""); }
    SECTION("Wrong timestamp type") { body["next_cursor"] = 1.5; }
    SECTION("Conflicting identity") {
        body["upserts"].push_back({{"id", "fixture-id"}, {"content", {{"setting_id", "other-id"}}}});
    }
    SECTION("Page without continuation") { body["has_more"] = true; body["next_cursor"] = 0; }
    SECTION("Wrong page flag") { body["has_more"] = "false"; }
    CHECK_THROWS(Slic3r::parse_orca_sync_pull_response(body.dump()));
}

TEST_CASE("Incremental cloud parsing preserves valid optional fields and publishes only complete pages", "[CloudCursor][TinMan]")
{
    nlohmann::json body = {{"upserts", nlohmann::json::array()}};
    auto parsed = Slic3r::parse_orca_sync_pull_response(body.dump());
    CHECK(parsed.next_cursor == 0);
    CHECK(parsed.upserts.empty());
    CHECK(parsed.deletes.empty());
    body["upserts"].push_back({{"id", "fixture-id"}, {"content", {{"type", "filament"}, {"nullable_value", nullptr}}}});
    body["next_cursor"] = 1788633045717LL;
    body["has_more"] = true;
    parsed = Slic3r::parse_orca_sync_pull_response(body.dump());
    REQUIRE(parsed.upserts.size() == 1);
    CHECK(parsed.upserts.front().name.empty());
    CHECK(parsed.upserts.front().created_time == 0);
    CHECK(parsed.upserts.front().updated_time == 0);
    CHECK(parsed.upserts.front().content.at("nullable_value").is_null());
    body["upserts"].push_back({{"id", "later-bad-id"}, {"content", "invalid"}});
    CHECK_THROWS(parsed = Slic3r::parse_orca_sync_pull_response(body.dump()));
    REQUIRE(parsed.upserts.size() == 1);
    CHECK(parsed.upserts.front().id == "fixture-id");
    CHECK(parsed.next_cursor == 1788633045717LL);
}

TEST_CASE("Cloud cursor reload cannot leak state across accounts or accept corrupt files", "[CloudCursor][TinMan]")
{
    struct Directory {
        boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("tinman-sync-%%%%-%%%%");
        ~Directory() { boost::filesystem::remove_all(path); }
        void write(const std::string& account, const std::string& value) const {
            boost::filesystem::create_directories(path / "user" / account);
            std::ofstream((path / "user" / account / "sync_state").string()) << value;
        }
    } directory;
    directory.write("account-a", "1788633045717");
    Slic3r::OrcaCloudServiceAgent agent("");
    agent.set_config_dir(directory.path.string());
    auto login = [&](const std::string& user) {
        REQUIRE(agent.set_user_session("fixture-token", user, "fixture", "Fixture", "", "", false));
    };
    login("account-a");
    CHECK(agent.get_sync_state().last_sync_timestamp == 1788633045717LL);
    SECTION("An account without a cursor starts fresh") {
        login("account-b");
        CHECK(agent.get_sync_state().last_sync_timestamp == 0);
        login("account-a");
        CHECK(agent.get_sync_state().last_sync_timestamp == 1788633045717LL);
    }
    SECTION("Invalid persisted cursor resets rather than accepting a prefix") {
        const auto invalid = GENERATE("123junk", "-2", "", "18446744073709551615", "123\n456", "+42", " 42");
        directory.write("account-a", invalid);
        agent.load_sync_state();
        CHECK(agent.get_sync_state().last_sync_timestamp == 0);
    }
    SECTION("A removed cursor does not leave stale memory") {
        boost::filesystem::remove(directory.path / "user" / "account-a" / "sync_state");
        agent.load_sync_state();
        CHECK(agent.get_sync_state().last_sync_timestamp == 0);
    }
    SECTION("A legacy single trailing newline remains valid") {
        const auto ending = GENERATE("\n", "\r\n");
        directory.write("account-a", std::string("1788633045717") + ending);
        agent.load_sync_state();
        CHECK(agent.get_sync_state().last_sync_timestamp == 1788633045717LL);
    }
    SECTION("Token refresh does not roll the current cursor back to disk") {
        directory.write("account-a", "123");
        login("account-a");
        CHECK(agent.get_sync_state().last_sync_timestamp == 1788633045717LL);
    }
    SECTION("Checked save replaces the cursor and can be read again") {
        directory.write("account-a", "123");
        REQUIRE(agent.save_sync_state());
        agent.load_sync_state();
        CHECK(agent.get_sync_state().last_sync_timestamp == 1788633045717LL);
        for (const auto& entry : boost::filesystem::directory_iterator(directory.path / "user" / "account-a"))
            CHECK(entry.path().filename() == "sync_state");
    }
    SECTION("A blocked cursor destination reports failure and retains memory") {
        const auto destination = directory.path / "user" / "account-a" / "sync_state";
        boost::filesystem::remove(destination);
        boost::filesystem::create_directory(destination);
        CHECK_FALSE(agent.save_sync_state());
        CHECK(boost::filesystem::is_directory(destination));
        CHECK(agent.get_sync_state().last_sync_timestamp == 1788633045717LL);
    }
    SECTION("A fresh account can persist a new cursor without changing another account") {
        login("account-b");
        REQUIRE(agent.save_sync_state());
        agent.load_sync_state();
        CHECK(agent.get_sync_state().last_sync_timestamp == 0);
        login("account-a");
        CHECK(agent.get_sync_state().last_sync_timestamp == 1788633045717LL);
    }
}

TEST_CASE("Bambu network manager survives repeated finalization", "[BBLNetworkPlugin][Lifecycle]")
{
    auto *manager = &Slic3r::BBLNetworkPlugin::instance();

    Slic3r::BBLNetworkPlugin::shutdown();
    CHECK(&Slic3r::BBLNetworkPlugin::instance() == manager);
    CHECK_FALSE(manager->has_agent());
    CHECK_FALSE(manager->is_loaded());

    Slic3r::BBLNetworkPlugin::shutdown();
    CHECK(&Slic3r::BBLNetworkPlugin::instance() == manager);
    CHECK_FALSE(manager->has_agent());
    CHECK_FALSE(manager->is_loaded());

    CHECK(manager->unload() == 0);
    CHECK(&Slic3r::BBLNetworkPlugin::instance() == manager);
    CHECK_FALSE(manager->has_agent());
    CHECK_FALSE(manager->is_loaded());
}

TEST_CASE("Print task scheduler shutdown is repeatable", "[TaskManager][Lifecycle]")
{
    Slic3r::TaskStateInfo task(Slic3r::PrintParams{});
    int callback_count = 0;
    task.set_state_changed_fn([&callback_count](Slic3r::TaskState, int) { ++callback_count; });

    task.cancel();
    task.cancel();
    CHECK(task.is_canceled());
    CHECK(task.state() == Slic3r::TaskState::TS_REMOVED);
    CHECK(callback_count == 3);

    Slic3r::TaskManager manager(nullptr);
    manager.start();
    manager.stop();
    manager.stop();
    manager.start();
    manager.stop();
}

TEST_CASE("Check SSL certificates paths", "[Http][NotWorking]") {
    
    Slic3r::Http g = Slic3r::Http::get("https://github.com/");
    
    unsigned status = 0;
    g.on_error([&status](std::string, std::string, unsigned http_status) {
        status = http_status;
    });
    
    g.on_complete([&status](std::string /* body */, unsigned http_status){
        status = http_status;
    });
    
    g.perform_sync();
    
    REQUIRE(status == 200);
}

TEST_CASE("Snapmaker live filament data outranks stale saved metadata", "[SnapmakerPrinterAgent]")
{
    using Slic3r::SnapmakerPrinterAgent;

    CHECK(SnapmakerPrinterAgent::resolve_filament_type("ASA-CF", "", "PET-CF") == "ASA-CF");
    CHECK(SnapmakerPrinterAgent::resolve_filament_type("PLA", "HT-PLA-GF", "PET-CF") == "HT-PLA-GF");
    CHECK(SnapmakerPrinterAgent::resolve_filament_type("PEBA", "", "PET-CF") == "PEBA");
}

TEST_CASE("Snapmaker saved filament metadata remains a missing-live-data fallback", "[SnapmakerPrinterAgent]")
{
    using Slic3r::SnapmakerPrinterAgent;

    CHECK(SnapmakerPrinterAgent::resolve_filament_type("", "", "PCTG-CF") == "PCTG-CF");
    CHECK(SnapmakerPrinterAgent::resolve_filament_type("", "", "PEBA") == "PEBA");
    CHECK(SnapmakerPrinterAgent::resolve_filament_type("", "", "") == "PLA");
}

TEST_CASE("Snapmaker product metadata is authoritative for mixed U1 nozzles", "[SnapmakerPrinterAgent]")
{
    using Slic3r::SnapmakerPrinterAgent;

    const nlohmann::json product = {{"nozzle_diameter", {0.6, 0.4, 0.4, 0.6}}};
    const nlohmann::json saved = {
        {"u1_t0_nozzle_size", 0.4}, {"u1_t0_nozzle_type", "hardened_steel"},
        {"u1_t1_nozzle_size", 0.6}, {"u1_t1_nozzle_type", "stainless_steel"},
        {"u1_t2_nozzle_size", 0.6}, {"u1_t2_nozzle_type", "hardened_steel"},
        {"u1_t3_nozzle_size", 0.4}, {"u1_t3_nozzle_type", "hardened_steel"}
    };

    const auto nozzles = SnapmakerPrinterAgent::parse_nozzle_metadata(product, saved);
    REQUIRE(nozzles.size() == 4);
    CHECK(nozzles[0].diameter == Catch::Approx(0.6));
    CHECK(nozzles[1].diameter == Catch::Approx(0.4));
    CHECK(nozzles[2].diameter == Catch::Approx(0.4));
    CHECK(nozzles[3].diameter == Catch::Approx(0.6));
    CHECK(nozzles[0].type == "hardened_steel");
    CHECK(nozzles[1].type == "stainless_steel");
}

TEST_CASE("Snapmaker saved nozzle metadata is a validated firmware fallback", "[SnapmakerPrinterAgent]")
{
    using Slic3r::SnapmakerPrinterAgent;

    const nlohmann::json saved = {
        {"u1_t0_nozzle_size", 0.6}, {"u1_t0_nozzle_type", "HARDENED_STEEL"},
        {"u1_t1_nozzle_size", 3.0}, {"u1_t1_nozzle_type", "brass"},
        {"u1_t2_nozzle_size", 0.4}, {"u1_t2_nozzle_type", "unknown_material"}
    };

    const auto nozzles = SnapmakerPrinterAgent::parse_nozzle_metadata(nlohmann::json::object(), saved);
    REQUIRE(nozzles.size() == 2);
    CHECK(nozzles[0].tool_id == 0);
    CHECK(nozzles[0].type == "hardened_steel");
    CHECK(nozzles[1].tool_id == 2);
    CHECK(nozzles[1].diameter == Catch::Approx(0.4));
    CHECK(nozzles[1].type == "undefine");
}

// A K2 slot used to sync as its plain polymer (PETG-CF as PETG), another material; it now keeps its family.
TEST_CASE("Material families respect complete material names", "[CrealityPrintAgent][MaterialType]")
{
    using Slic3r::MaterialType;

    CHECK(MaterialType::family("PCTG") == "PCTG");
    CHECK(MaterialType::family("PCTG-CF") == "PCTG-CF");
    CHECK(MaterialType::family(" PC ") == "PC");
    CHECK(MaterialType::family("PC-ABS") == "PC-ABS");
    CHECK(MaterialType::family("PETG-CF") == "PETG-CF");
    CHECK(MaterialType::family("PPA-CF") == "PPA-CF");
    CHECK(MaterialType::family("PCGF") == "PCGF");
    CHECK(MaterialType::family("PPA") == "PPA");
    CHECK(MaterialType::family("PA6-GF") == "PA-GF");
    CHECK(MaterialType::family("PAHT-CF") == "PA-CF");
    CHECK(MaterialType::family("PA6") == "PA6");
    CHECK(MaterialType::family("Nylon") == "PA");
    CHECK(MaterialType::family("PLA+") == "PLA");
    CHECK(MaterialType::family("HT-PLA-GF") == "HT-PLA-GF");
    CHECK(MaterialType::family("PETG HF") == "PETG");
    CHECK(MaterialType::family("").empty());
}

TEST_CASE("Creality CFS uses the direct printer host beside Moonraker", "[CrealityPrintAgent]")
{
    using Slic3r::CrealityPrintAgent;

    CHECK(CrealityPrintAgent::direct_api_host("192.0.2.174:7125") == "192.0.2.174");
    CHECK(CrealityPrintAgent::direct_api_host("http://192.0.2.174:4408/") == "192.0.2.174");
    CHECK(CrealityPrintAgent::direct_api_host("k2-plus.local") == "k2-plus.local");
}

TEST_CASE("Creality test and upload API reject stale Moonraker ports", "[CrealityPrint]")
{
    using Slic3r::CrealityPrint;

    CHECK(CrealityPrint::get_device_api_url("192.0.2.174:7125") == "http://192.0.2.174");
    CHECK(CrealityPrint::get_device_api_url("http://192.0.2.174:4408/") == "http://192.0.2.174");
    CHECK(CrealityPrint::get_device_api_url(" k2-plus.local ") == "http://k2-plus.local");
}

TEST_CASE("Creality CFS handoff requires indexed filament metadata and a confirmed mapping", "[CrealityPrint]")
{
    using Slic3r::CrealityPrint;

    const std::string valid = R"({"retGcodeFileInfo2":[{"name":"part.gcode","validation_completed":true,"material":"PCTG","materialColors":"#1B04AE","materialIds":"PCTG01","printer_model":"Creality K2 Plus","match":"T1A=T1B "}]})";
    std::string error;
    CHECK(CrealityPrint::validate_cfs_file_info_response(valid, "part.gcode", error));
    CHECK(error.empty());

    const std::string missing_metadata = R"({"retGcodeFileInfo2":[{"name":"part.gcode","validation_completed":true,"material":"","materialColors":"","materialIds":"","printer_model":"","match":""}]})";
    CHECK_FALSE(CrealityPrint::validate_cfs_file_info_response(missing_metadata, "part.gcode", error));
    CHECK(error.find("filament metadata") != std::string::npos);

    const std::string missing_mapping = R"({"retGcodeFileInfo2":[{"name":"part.gcode","validation_completed":true,"material":"PCTG","materialColors":"#1B04AE","materialIds":"PCTG01","printer_model":"Creality K2 Plus","match":"T1A=  "}]})";
    CHECK_FALSE(CrealityPrint::validate_cfs_file_info_response(missing_mapping, "part.gcode", error));
    CHECK(error.find("filament mapping") != std::string::npos);
}

TEST_CASE("Http digest authentication", "[Http][NotWorking]") {
    Slic3r::Http g = Slic3r::Http::get("https://httpbingo.org/digest-auth/auth/guest/guest");

    g.auth_digest("guest", "guest");

    unsigned status = 0;
    g.on_error([&status](std::string, std::string, unsigned http_status) {
        status = http_status;
    });

    g.on_complete([&status](std::string /* body */, unsigned http_status){
        status = http_status;
    });

    g.perform_sync();

    REQUIRE(status == 200);
}

TEST_CASE("Http basic authentication", "[Http][NotWorking]") {
    Slic3r::Http g = Slic3r::Http::get("https://httpbingo.org/basic-auth/guest/guest");

    g.auth_basic("guest", "guest");

    unsigned status = 0;
    g.on_error([&status](std::string, std::string, unsigned http_status) {
        status = http_status;
    });

    g.on_complete([&status](std::string /* body */, unsigned http_status){
        status = http_status;
    });

    g.perform_sync();

    REQUIRE(status == 200);
}
