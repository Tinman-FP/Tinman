#ifndef slic3r_StarredSettings_hpp_
#define slic3r_StarredSettings_hpp_

#include <cstddef>
#include <string>
#include <vector>

namespace Slic3r {

class AppConfig;

// The settings a user starred on the process, filament or printer tab, which that tab shows together
// on its "Starred" page (as PrusaSlicer 3.0 shows its favourite settings, its app config's
// "favorite_params"). A per-user preference of the app config: one ';'-separated list of option keys
// per tab in the "starred_settings" section, so presets and projects never carry it. The keys keep
// the order they were starred in. A key no line of the tab has (an option of another version, or one
// that was removed) is kept, and shows nothing.
namespace StarredSettings {

// Parses a stored list. Entries that are not option keys, and repeats, are dropped.
std::vector<std::string> parse(const std::string &stored);
std::string              serialize(const std::vector<std::string> &keys);

bool contains(const std::vector<std::string> &keys, const std::string &key);
// Stars `key` (appended) or unstars it (removed). The other keys keep their order. Returns whether
// `key` is starred now.
bool toggle(std::vector<std::string> &keys, const std::string &key);

// Positions in `available` (the keys of a tab's lines, in page order) of the starred keys, in page
// order and each key once. Starred keys that are not available are ignored.
std::vector<size_t> select(const std::vector<std::string> &starred, const std::vector<std::string> &available);

// The list of a tab in the app config, named by its preset type (Preset::get_type_string(): "process",
// "filament" or "machine"). Saving an empty list removes it.
std::vector<std::string> load(const AppConfig &config, const std::string &tab);
void                     save(AppConfig &config, const std::string &tab, const std::vector<std::string> &keys);

} // namespace StarredSettings
} // namespace Slic3r

#endif // slic3r_StarredSettings_hpp_
