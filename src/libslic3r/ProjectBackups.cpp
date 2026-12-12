#include "ProjectBackups.hpp"

#include "Utils.hpp"
#include "Format/bbs_3mf.hpp"

#include <boost/algorithm/string/trim.hpp>
#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <exception>
#include <iomanip>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace ProjectBackups {

namespace {

fs::path s_root;

constexpr const char *PROJECT_NAME_FILE = "project_name.txt";

// The components of the absolute, normalised `p`; empty if it cannot be made absolute.
std::vector<fs::path> components(const fs::path &p)
{
    std::vector<fs::path> parts;
    boost::system::error_code ec;
    const fs::path abs = p.empty() ? fs::path() : fs::absolute(p, ec);
    if (ec)
        return parts;
    for (const fs::path &part : abs.lexically_normal())
        if (!part.empty() && part != ".")
            parts.push_back(part);
    return parts;
}

// `path` is `dir` or lies inside it.
bool is_within(const fs::path &path, const fs::path &dir)
{
    const std::vector<fs::path> inner = components(path), outer = components(dir);
    return !outer.empty() && inner.size() >= outer.size() && std::equal(outer.begin(), outer.end(), inner.begin());
}

// Every folder this module names, live or discarded, starts with a timestamp; removal is limited to those.
bool has_timestamp_prefix(const std::string &name)
{
    static const std::regex prefix(R"(^\d{4}-\d{2}-\d{2}_\d{2}-\d{2}-\d{2}_)");
    return std::regex_search(name, prefix);
}

// A real directory directly in `dir`, not a link to one elsewhere.
bool is_plain_dir(const fs::directory_entry &entry)
{
    boost::system::error_code ec;
    return fs::symlink_status(entry.path(), ec).type() == fs::directory_file && !ec;
}

std::vector<fs::path> child_dirs(const fs::path &dir)
{
    std::vector<fs::path> dirs;
    boost::system::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (is_plain_dir(*it))
            dirs.push_back(it->path());
    return dirs;
}

// The single place this module deletes from: a folder it named, inside `root`.
bool remove_backup_dir(const fs::path &dir, const fs::path &root)
{
    if (!is_inside(dir, root) || !has_timestamp_prefix(dir.filename().string())) {
        BOOST_LOG_TRIVIAL(error) << "ProjectBackups: refusing to remove " << dir << ", not a backup folder in " << root;
        return false;
    }
    boost::system::error_code ec;
    fs::remove_all(dir, ec);
    if (ec)
        BOOST_LOG_TRIVIAL(error) << "ProjectBackups: failed to remove " << dir << ": " << ec.message();
    else
        BOOST_LOG_TRIVIAL(info) << "ProjectBackups: removed " << dir;
    return !ec;
}

// `name`, or `name_2`, `name_3`... whichever does not exist in `dir` yet.
fs::path unused_path(const fs::path &dir, const std::string &name)
{
    boost::system::error_code ec;
    fs::path path = dir / name;
    for (int i = 2; fs::exists(path, ec) && i < 1000; ++i)
        path = dir / (name + "_" + std::to_string(i));
    return path;
}

std::vector<Backup> newest_first(std::vector<Backup> backups)
{
    std::stable_sort(backups.begin(), backups.end(), [](const Backup &l, const Backup &r) { return l.time > r.time; });
    return backups;
}

} // namespace

void set_root(const fs::path &root) { s_root = root; }

const fs::path &root() { return s_root; }

std::string timestamp(std::time_t t)
{
    std::ostringstream out;
    if (const std::tm *tm = std::localtime(&t))
        out << std::put_time(tm, "%Y-%m-%d_%H-%M-%S");
    return out.str();
}

std::string safe_name(const std::string &project_name)
{
    constexpr size_t max_bytes = 64;
    std::string name;
    for (const char c : project_name)
        name += (static_cast<unsigned char>(c) < 0x20 || std::strchr("<>:\"/\\|?*", c) != nullptr) ? '_' : c;
    if (name.size() > max_bytes) {
        // Cut at a UTF-8 character boundary.
        size_t n = max_bytes;
        while (n > 0 && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80)
            --n;
        name.resize(n);
    }
    // Windows drops trailing dots and spaces from folder names.
    boost::trim_if(name, [](char c) { return c == ' ' || c == '.'; });
    return name.empty() ? "Untitled" : name;
}

fs::path new_backup_dir(const fs::path &root, std::time_t now, unsigned pid, size_t model_id)
{
    if (root.empty()) {
        std::ostringstream buf;
        buf << "/orcaslicer_model/" << std::put_time(std::localtime(&now), "%a_%b_%d/%H_%M_%S#") << pid << "#" << model_id;
        return fs::path(temporary_dir() + buf.str());
    }
    return root / (timestamp(now) + "_" + std::to_string(pid) + "_" + std::to_string(model_id));
}

std::string discarded_folder_name(const std::string &project_name, std::time_t backup_time)
{
    return timestamp(backup_time) + "_" + safe_name(project_name);
}

bool is_inside(const fs::path &path, const fs::path &dir)
{
    return is_within(path, dir) && components(path).size() > components(dir).size();
}

void write_project_name(const fs::path &dir, const std::string &project_name)
{
    try {
        save_string_file(dir / PROJECT_NAME_FILE, project_name);
    } catch (const std::exception &ex) {
        BOOST_LOG_TRIVIAL(warning) << "ProjectBackups: failed to record the project name in " << dir << ": " << ex.what();
    }
}

Backup read_backup(const fs::path &dir)
{
    Backup backup;
    backup.dir = dir;
    boost::system::error_code ec;
    try {
        if (fs::exists(dir / "origin.txt", ec))
            load_string_file(dir / "origin.txt", backup.origin);
        if (fs::exists(dir / PROJECT_NAME_FILE, ec))
            load_string_file(dir / PROJECT_NAME_FILE, backup.project_name);
    } catch (...) {}
    boost::trim(backup.origin);
    boost::trim(backup.project_name);
    if (backup.project_name.empty() && !backup.origin.empty())
        backup.project_name = fs::path(backup.origin).stem().string();
    const std::time_t time = fs::last_write_time(backup.file(), ec);
    backup.time = ec ? 0 : time;
    return backup;
}

State state(const fs::path &dir)
{
    std::string path = dir.string(), origin;
    if (has_restore_data(path, origin))
        return State::Restorable;
    // has_restore_data() reports "<lock>" for a running owner and for anything it could not read.
    return origin == "<lock>" ? State::Locked : State::Spent;
}

std::vector<Backup> find_restorable(const fs::path &root)
{
    std::vector<Backup> backups;
    for (const fs::path &dir : child_dirs(root))
        if (dir.filename() != DISCARDED_NAME && state(dir) == State::Restorable)
            backups.push_back(read_backup(dir));
    return newest_first(std::move(backups));
}

void remove_spent(const fs::path &root)
{
    boost::system::error_code ec;
    for (const fs::path &dir : child_dirs(root))
        // Only a folder whose lock names an owner that has exited; one without a lock may still be
        // in the middle of being created by another Tinman.
        if (has_timestamp_prefix(dir.filename().string()) && fs::exists(dir / "lock.txt", ec) && state(dir) == State::Spent)
            remove_backup_dir(dir, root);
}

bool should_import_legacy(const std::string &last_backup_path, const fs::path &root, bool restorable)
{
    if (root.empty() || last_backup_path.empty() || !restorable)
        return false;
    // Not one already in the root (find_restorable() offers it), nor a folder the root is in.
    const fs::path last(last_backup_path);
    return !is_within(last, root) && !is_within(root, last);
}

fs::path import_legacy(const fs::path &legacy_dir, const fs::path &root, std::time_t now)
{
    boost::system::error_code ec;
    const fs::path dest = unused_path(root, timestamp(now) + "_legacy");
    try {
        fs::create_directories(root);
        copy_directory_recursively(legacy_dir, dest);
        // Keep the time of the backup itself for the restore question.
        fs::last_write_time(dest / ".3mf", fs::last_write_time(legacy_dir / ".3mf"));
    } catch (const std::exception &ex) {
        BOOST_LOG_TRIVIAL(error) << "ProjectBackups: failed to copy the backup " << legacy_dir << " to " << dest << ": " << ex.what();
        if (fs::exists(dest, ec))
            remove_backup_dir(dest, root);
        return {};
    }
    BOOST_LOG_TRIVIAL(info) << "ProjectBackups: copied the backup " << legacy_dir << " to " << dest;
    return dest;
}

fs::path discard(const Backup &backup, const fs::path &root, size_t keep)
{
    const fs::path dir = root / DISCARDED_NAME;
    if (!is_inside(backup.dir, root) || is_inside(backup.dir, dir)) {
        BOOST_LOG_TRIVIAL(error) << "ProjectBackups: not discarding " << backup.dir << ", it is not a backup in " << root;
        return {};
    }
    boost::system::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path dest = unused_path(dir, discarded_folder_name(backup.project_name, backup.time));
    fs::rename(backup.dir, dest, ec);
    if (ec) {
        BOOST_LOG_TRIVIAL(error) << "ProjectBackups: failed to move " << backup.dir << " to " << dest << ": " << ec.message();
        return {};
    }
    BOOST_LOG_TRIVIAL(info) << "ProjectBackups: kept the declined backup " << backup.dir << " as " << dest;
    prune(dir, keep);
    return dest;
}

std::vector<fs::path> prune(const fs::path &dir, size_t keep)
{
    std::vector<fs::path> dirs;
    for (const fs::path &child : child_dirs(dir))
        if (has_timestamp_prefix(child.filename().string()))
            dirs.push_back(child);
    // Timestamp first, so the newest sort last.
    std::sort(dirs.begin(), dirs.end(), [](const fs::path &l, const fs::path &r) { return l.filename() > r.filename(); });
    std::vector<fs::path> removed;
    for (size_t i = keep; i < dirs.size(); ++i)
        if (remove_backup_dir(dirs[i], dir))
            removed.push_back(dirs[i]);
    return removed;
}

std::vector<Backup> list_discarded(const fs::path &root)
{
    std::vector<Backup> backups;
    boost::system::error_code ec;
    for (const fs::path &dir : child_dirs(root / DISCARDED_NAME))
        if (fs::exists(dir / ".3mf", ec))
            backups.push_back(read_backup(dir));
    return newest_first(std::move(backups));
}

fs::path reclaim(const Backup &discarded, const fs::path &root, std::time_t now, unsigned pid)
{
    if (!is_inside(discarded.dir, root / DISCARDED_NAME))
        return {};
    boost::system::error_code ec;
    const fs::path dest = unused_path(root, timestamp(now) + "_" + std::to_string(pid) + "_restored");
    fs::rename(discarded.dir, dest, ec);
    if (ec) {
        BOOST_LOG_TRIVIAL(error) << "ProjectBackups: failed to move " << discarded.dir << " to " << dest << ": " << ec.message();
        return {};
    }
    // Ours from now on, so another Tinman starting meanwhile does not offer it.
    try {
        save_string_file(dest / "lock.txt", std::to_string(pid));
    } catch (...) {}
    return dest;
}

}} // namespace Slic3r::ProjectBackups
