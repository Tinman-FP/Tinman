#pragma once

#include <boost/filesystem/path.hpp>

#include <cstddef>
#include <ctime>
#include <string>
#include <vector>

// Where unsaved-project backups live, what they are called, and what happens to one the user
// declines to restore. Like PrusaSlicer 3.0 (BackupStore, data_dir()/backup_projects) the GUI keeps
// them in the data directory, where the OS does not clean them up, with the project name and time
// recorded so the restore question can say what it is restoring. Nothing here removes anything
// outside the backups root.
namespace Slic3r { namespace ProjectBackups {

namespace fs = boost::filesystem;

// Name of the backups root inside the data directory.
constexpr const char *ROOT_NAME = "project_backups";
// Sub-folder of the root that keeps backups the user answered No for.
constexpr const char *DISCARDED_NAME = "discarded";
// How many discarded backups are kept.
constexpr size_t KEEP_DISCARDED = 5;

// The GUI sets <data_dir>/project_backups at start-up. The CLI and the tests leave it empty, so their
// scratch models keep the legacy folder in the system temporary directory.
void            set_root(const fs::path &root);
const fs::path &root();

// "2026-12-11_14-05-09", local time. Sorts chronologically.
std::string timestamp(std::time_t t);
// A project name made safe for a folder name on every platform; never empty.
std::string safe_name(const std::string &project_name);
// Folder for a new model's backup: "<timestamp>_<pid>_<model id>" in `root`, or the legacy
// "<temp>/orcaslicer_model/<day>/<time>#<pid>#<id>" when `root` is empty.
fs::path new_backup_dir(const fs::path &root, std::time_t now, unsigned pid, size_t model_id);
// Name of a declined backup in discarded/: "<timestamp of its last backup>_<project name>".
std::string discarded_folder_name(const std::string &project_name, std::time_t backup_time);
// True when `path` lies strictly inside `dir` (compared lexically, after making both absolute).
bool is_inside(const fs::path &path, const fs::path &dir);

struct Backup
{
    fs::path    dir;
    std::string project_name; // project_name.txt, else the origin file's stem; may be empty
    std::string origin;       // origin.txt: the project file the work came from; may be empty
    std::time_t time = 0;     // when the backup's .3mf was last written

    fs::path file() const { return dir / ".3mf"; }
};

// Records the project name next to the backup, for the restore question and the discarded folder.
void   write_project_name(const fs::path &dir, const std::string &project_name);
Backup read_backup(const fs::path &dir);

enum class State { Locked, Restorable, Spent };
// Locked: a running Tinman owns it (or its state could not be read); Restorable: its owner is gone
// and it holds a .3mf; Spent: its owner is gone and it holds nothing to restore.
State state(const fs::path &dir);

// Restorable backups in `root`, newest first. Backups of a running Tinman are left alone.
std::vector<Backup> find_restorable(const fs::path &root);
// Removes folders in `root` whose owner has exited without leaving anything to restore.
void remove_spent(const fs::path &root);

// Older builds kept one backup in the system temporary folder and recorded it in the app config as
// last_backup_path. It is offered once, from a copy in `root`, if it still holds unsaved work.
bool should_import_legacy(const std::string &last_backup_path, const fs::path &root, bool restorable);
// Copies the legacy backup into `root`, keeping the original; returns the copy, or empty on failure.
fs::path import_legacy(const fs::path &legacy_dir, const fs::path &root, std::time_t now);

// Moves a backup the user declined into root/discarded and keeps only the newest `keep` there.
// Returns the new folder, or empty if the backup is not in `root` or could not be moved.
fs::path discard(const Backup &backup, const fs::path &root, size_t keep = KEEP_DISCARDED);
// Removes all but the newest `keep` discarded backups in `dir`; returns the removed folders.
std::vector<fs::path> prune(const fs::path &dir, size_t keep);
// The kept discarded backups, newest first.
std::vector<Backup> list_discarded(const fs::path &root);
// Moves a discarded backup back into `root`, locked by `pid`, so it restores like a crash backup.
// Returns the new folder, or empty on failure.
fs::path reclaim(const Backup &discarded, const fs::path &root, std::time_t now, unsigned pid);

}} // namespace Slic3r::ProjectBackups
