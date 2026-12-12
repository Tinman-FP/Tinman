#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Model.hpp"
#include "libslic3r/ProjectBackups.hpp"
#include "libslic3r/Utils.hpp"

#include "test_utils.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/system/error_code.hpp>

#include <ctime>
#include <string>
#include <vector>

using namespace Slic3r;
namespace pb = Slic3r::ProjectBackups;
namespace fs = boost::filesystem;

namespace {

// No process has this id, so a lock naming it belongs to a Tinman that has exited.
const std::string DEAD_PID = "2147483000";

std::time_t local_time(int year, int month, int day, int hour, int minute, int second)
{
    std::tm tm{};
    tm.tm_year  = year - 1900;
    tm.tm_mon   = month - 1;
    tm.tm_mday  = day;
    tm.tm_hour  = hour;
    tm.tm_min   = minute;
    tm.tm_sec   = second;
    tm.tm_isdst = -1;
    return std::mktime(&tm);
}

// A backup folder as Model::get_backup_path() and the backup writer leave it.
fs::path make_backup(const fs::path &dir, const std::string &lock_pid, bool with_3mf, std::time_t time = 0)
{
    fs::create_directories(dir / "3D" / "Objects");
    if (!lock_pid.empty())
        save_string_file(dir / "lock.txt", lock_pid);
    if (with_3mf) {
        save_string_file(dir / ".3mf", "backup");
        if (time != 0)
            fs::last_write_time(dir / ".3mf", time);
    }
    return dir;
}

std::string own_pid() { return std::to_string(get_current_pid()); }

// Restores the process-wide backups root when a test that sets it ends.
struct ScopedRoot
{
    explicit ScopedRoot(const fs::path &root) : previous(pb::root()) { pb::set_root(root); }
    ~ScopedRoot() { pb::set_root(previous); }
    fs::path previous;
};

} // namespace

TEST_CASE("Backup folder names carry the time and the project name", "[ProjectBackups]")
{
    const std::time_t t = local_time(2026, 12, 11, 14, 5, 9);
    CHECK(pb::timestamp(t) == "2026-12-11_14-05-09");
    CHECK(pb::discarded_folder_name("Benchy", t) == "2026-12-11_14-05-09_Benchy");
    // Later times sort later as text, which is what pruning relies on.
    CHECK(pb::discarded_folder_name("Zed", t) < pb::discarded_folder_name("Abc", t + 1));

    const fs::path root = fs::path("backups-root");
    CHECK(pb::new_backup_dir(root, t, 123, 45) == root / "2026-12-11_14-05-09_123_45");

    SECTION("without a root the CLI keeps the legacy temp layout") {
        ScopedSlic3rTemporaryDir temp("tinman-backups");
        const std::string legacy = pb::new_backup_dir({}, t, 123, 45).string();
        CHECK(legacy.rfind(temp.string() + "/orcaslicer_model/", 0) == 0);
        CHECK(legacy.size() > 7);
        CHECK(legacy.substr(legacy.size() - 7) == "#123#45");
    }
}

TEST_CASE("Project names are made safe for folder names", "[ProjectBackups]")
{
    CHECK(pb::safe_name("Benchy") == "Benchy");
    CHECK(pb::safe_name("a/b\\c:d*e?f\"g<h>i|j") == "a_b_c_d_e_f_g_h_i_j");
    CHECK(pb::safe_name(std::string("tab\there")) == "tab_here");
    CHECK(pb::safe_name("  .hidden. ") == "hidden");
    CHECK(pb::safe_name("") == "Untitled");
    CHECK(pb::safe_name("...") == "Untitled");
    CHECK(pb::safe_name("Teil Größe") == "Teil Größe");

    // A long name is cut at a character boundary: "é" is two bytes.
    std::string long_name;
    for (int i = 0; i < 40; ++i)
        long_name += "\xC3\xA9";
    const std::string cut = pb::safe_name(long_name);
    CHECK(cut.size() == 64);
    CHECK(cut == long_name.substr(0, 64));
    const std::string odd = pb::safe_name("x" + long_name);
    CHECK(odd.size() == 63);
    CHECK((static_cast<unsigned char>(odd.back()) & 0xC0) == 0x80); // ends on a whole character
}

TEST_CASE("is_inside compares whole path components", "[ProjectBackups]")
{
    ScopedTemporaryDir temp("tinman-backups");
    const fs::path root = temp.path() / "project_backups";
    CHECK(pb::is_inside(root / "a", root));
    CHECK(pb::is_inside(root / "discarded" / "a", root));
    CHECK_FALSE(pb::is_inside(root, root));
    CHECK_FALSE(pb::is_inside(root / ".", root));
    CHECK_FALSE(pb::is_inside(root / "a" / ".." / "..", root));
    CHECK_FALSE(pb::is_inside(temp.path() / "project_backups2" / "a", root));
    CHECK_FALSE(pb::is_inside(temp.path(), root));
    CHECK_FALSE(pb::is_inside({}, root));
    CHECK_FALSE(pb::is_inside(root / "a", {}));
}

TEST_CASE("Backups of running and exited Tinmans are told apart", "[ProjectBackups]")
{
    ScopedTemporaryDir temp("tinman-backups");
    const fs::path root = temp.path();

    const fs::path ours      = make_backup(root / "2026-12-11_10-00-00_1_1", own_pid(), true);
    const fs::path older     = make_backup(root / "2026-12-11_09-00-00_2_1", DEAD_PID, true, local_time(2026, 12, 11, 9, 0, 0));
    const fs::path newer     = make_backup(root / "2026-12-11_11-00-00_3_1", DEAD_PID, true, local_time(2026, 12, 11, 11, 0, 0));
    const fs::path spent     = make_backup(root / "2026-12-11_08-00-00_4_1", DEAD_PID, false);
    const fs::path ours_idle = make_backup(root / "2026-12-11_08-30-00_5_1", own_pid(), false);
    const fs::path unlocked  = make_backup(root / "2026-12-11_07-00-00_6_1", "", false); // may still be being created
    const fs::path foreign   = make_backup(root / "notes", DEAD_PID, false);              // not a name we give
    const fs::path discarded = make_backup(root / pb::DISCARDED_NAME / "2026-12-11_06-00-00_Old", DEAD_PID, true);
    save_string_file(newer / "project_name.txt", "Benchy\n");
    save_string_file(older / "origin.txt", (root / "parts" / "Bracket v2.3mf").string());

    CHECK(pb::state(ours) == pb::State::Locked);
    CHECK(pb::state(older) == pb::State::Restorable);
    CHECK(pb::state(spent) == pb::State::Spent);
    CHECK(pb::state(ours_idle) == pb::State::Locked);

    const std::vector<pb::Backup> restorable = pb::find_restorable(root);
    REQUIRE(restorable.size() == 2);
    CHECK(restorable[0].dir == newer);
    CHECK(restorable[0].project_name == "Benchy");
    CHECK(restorable[0].origin.empty());
    CHECK(restorable[0].time == local_time(2026, 12, 11, 11, 0, 0));
    CHECK(restorable[1].dir == older);
    CHECK(restorable[1].project_name == "Bracket v2");
    CHECK(restorable[1].file() == older / ".3mf");

    pb::remove_spent(root);
    CHECK_FALSE(fs::exists(spent));
    for (const fs::path &kept : {ours, older, newer, ours_idle, unlocked, foreign, discarded})
        CHECK(fs::exists(kept));
}

TEST_CASE("Discarded backups are kept, newest first, up to the limit", "[ProjectBackups]")
{
    ScopedTemporaryDir temp("tinman-backups");
    const fs::path root = temp.path() / "project_backups";
    const fs::path dir  = root / pb::DISCARDED_NAME;

    SECTION("discard moves the backup under its project name and time") {
        const std::time_t t = local_time(2026, 12, 11, 14, 5, 9);
        pb::Backup backup = pb::read_backup(make_backup(root / "2026-12-11_14-00-00_7_1", DEAD_PID, true, t));
        backup.project_name = "Benchy";
        const fs::path moved = pb::discard(backup, root);
        CHECK(moved == dir / "2026-12-11_14-05-09_Benchy");
        CHECK(fs::exists(moved / ".3mf"));
        CHECK_FALSE(fs::exists(backup.dir));

        // A second backup with the same name and time gets its own folder.
        pb::Backup twin = pb::read_backup(make_backup(root / "2026-12-11_14-00-01_7_2", DEAD_PID, true, t));
        twin.project_name = "Benchy";
        CHECK(pb::discard(twin, root) == dir / "2026-12-11_14-05-09_Benchy_2");

        const std::vector<pb::Backup> listed = pb::list_discarded(root);
        CHECK(listed.size() == 2);
    }

    SECTION("only the newest are kept, and nothing else is touched") {
        for (int hour = 1; hour <= 7; ++hour)
            make_backup(dir / ("2026-12-0" + std::to_string(hour) + "_10-00-00_P" + std::to_string(hour)), DEAD_PID, true,
                        local_time(2026, 12, hour, 10, 0, 0));
        const fs::path mine = dir / "my notes";
        fs::create_directories(mine);
        save_string_file(dir / "readme.txt", "keep");

        const std::vector<fs::path> removed = pb::prune(dir, pb::KEEP_DISCARDED);
        REQUIRE(removed.size() == 2);
        CHECK_FALSE(fs::exists(dir / "2026-12-01_10-00-00_P1"));
        CHECK_FALSE(fs::exists(dir / "2026-12-02_10-00-00_P2"));
        for (int hour = 3; hour <= 7; ++hour)
            CHECK(fs::exists(dir / ("2026-12-0" + std::to_string(hour) + "_10-00-00_P" + std::to_string(hour))));
        CHECK(fs::exists(mine));
        CHECK(fs::exists(dir / "readme.txt"));

        const std::vector<pb::Backup> listed = pb::list_discarded(root);
        REQUIRE(listed.size() == 5);
        CHECK(listed.front().dir == dir / "2026-12-07_10-00-00_P7");
        CHECK(listed.back().dir == dir / "2026-12-03_10-00-00_P3");

        // Discarding one more pushes out the oldest left.
        make_backup(root / "2026-12-08_10-00-00_9_1", DEAD_PID, true, local_time(2026, 12, 8, 10, 0, 0));
        CHECK_FALSE(pb::discard(pb::read_backup(root / "2026-12-08_10-00-00_9_1"), root).empty());
        CHECK_FALSE(fs::exists(dir / "2026-12-03_10-00-00_P3"));
        CHECK(pb::list_discarded(root).size() == 5);
    }

    SECTION("a link to a folder elsewhere is never followed or removed") {
        const fs::path outside = temp.path() / "elsewhere";
        make_backup(outside, DEAD_PID, true);
        fs::create_directories(dir);
        boost::system::error_code ec;
        fs::create_directory_symlink(outside, dir / "2026-01-01_00-00-00_link", ec);
        if (ec)
            SKIP("cannot create a directory symlink here: " << ec.message());
        for (int day = 1; day <= 6; ++day)
            make_backup(dir / ("2026-12-0" + std::to_string(day) + "_10-00-00_P"), DEAD_PID, true);
        pb::prune(dir, 1);
        CHECK(fs::exists(outside / ".3mf"));
        CHECK(fs::is_symlink(dir / "2026-01-01_00-00-00_link"));
    }

    SECTION("backups outside the root are not discarded") {
        const fs::path outside = make_backup(temp.path() / "elsewhere", DEAD_PID, true);
        CHECK(pb::discard(pb::read_backup(outside), root).empty());
        CHECK(fs::exists(outside / ".3mf"));
        // Nor is one that is already discarded moved again.
        const fs::path old = make_backup(dir / "2026-12-01_10-00-00_Old", DEAD_PID, true);
        CHECK(pb::discard(pb::read_backup(old), root).empty());
        CHECK(fs::exists(old / ".3mf"));
    }

    SECTION("a discarded backup can be taken back for restoring") {
        const fs::path old  = make_backup(dir / "2026-12-01_10-00-00_Old", DEAD_PID, true);
        const fs::path back = pb::reclaim(pb::read_backup(old), root, local_time(2026, 12, 11, 15, 0, 0), 4321);
        CHECK(back == root / "2026-12-11_15-00-00_4321_restored");
        CHECK_FALSE(fs::exists(old));
        CHECK(fs::exists(back / ".3mf"));
        std::string lock;
        load_string_file(back / "lock.txt", lock);
        CHECK(lock == "4321");
        // Only backups from discarded/ are taken back.
        CHECK(pb::reclaim(pb::read_backup(back), root, std::time(nullptr), 4321).empty());
        CHECK(fs::exists(back / ".3mf"));
    }
}

TEST_CASE("A backup from the old temp location is offered once, from a copy", "[ProjectBackups]")
{
    ScopedTemporaryDir temp("tinman-backups");
    const fs::path root   = temp.path() / "data" / "project_backups";
    const fs::path legacy = temp.path() / "tmp" / "orcaslicer_model" / "Thu_Dec_11" / "14_05_09#123#45";

    SECTION("the decision") {
        CHECK(pb::should_import_legacy(legacy.string(), root, true));
        CHECK_FALSE(pb::should_import_legacy(legacy.string(), root, false)); // spent or still in use
        CHECK_FALSE(pb::should_import_legacy("", root, true));
        CHECK_FALSE(pb::should_import_legacy(legacy.string(), {}, true));
        CHECK_FALSE(pb::should_import_legacy((root / "2026-12-11_14-05-09_1_1").string(), root, true)); // already in the root
        CHECK_FALSE(pb::should_import_legacy(root.string(), root, true));
        CHECK_FALSE(pb::should_import_legacy((temp.path() / "data").string(), root, true)); // contains the root
    }

    SECTION("the copy") {
        const std::time_t t = local_time(2026, 12, 11, 14, 5, 9);
        make_backup(legacy, DEAD_PID, true, t);
        save_string_file(legacy / "3D" / "Objects" / "Benchy_1.model", "mesh");
        save_string_file(legacy / "origin.txt", "/Users/me/Benchy.3mf");

        const fs::path copy = pb::import_legacy(legacy, root, local_time(2026, 12, 12, 9, 0, 0));
        CHECK(copy == root / "2026-12-12_09-00-00_legacy");
        CHECK(fs::exists(copy / "3D" / "Objects" / "Benchy_1.model"));
        CHECK(fs::exists(legacy / ".3mf")); // the original is left alone

        const std::vector<pb::Backup> restorable = pb::find_restorable(root);
        REQUIRE(restorable.size() == 1);
        CHECK(restorable[0].dir == copy);
        CHECK(restorable[0].project_name == "Benchy");
        CHECK(restorable[0].time == t);
        // Once copied, the recorded path is in the root and the decision says no.
        CHECK_FALSE(pb::should_import_legacy(copy.string(), root, true));
    }
}

TEST_CASE("The GUI's models keep their backups under the backups root", "[ProjectBackups]")
{
    ScopedTemporaryDir temp("tinman-backups");
    const fs::path root = temp.path() / "project_backups";
    ScopedRoot     scoped_root(root);

    Model model;
    const fs::path dir = model.get_backup_path();
    // Let the test's temp dir go without the backup manager's deferred removal.
    struct Detach { Model &m; ~Detach() { m.set_backup_path("detach"); } } detach{model};

    CHECK(pb::is_inside(dir, root));
    CHECK(fs::exists(dir / "3D" / "Objects"));
    std::string lock;
    load_string_file(dir / "lock.txt", lock);
    CHECK(lock == own_pid());
    CHECK(pb::state(dir) == pb::State::Locked);
    CHECK(pb::find_restorable(root).empty());
    pb::remove_spent(root);
    CHECK(fs::exists(dir));
}
