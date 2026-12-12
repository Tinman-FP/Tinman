#include "StarredSettings.hpp"

#include "AppConfig.hpp"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace StarredSettings {

static const std::string SECTION = "starred_settings";

static bool is_option_key(const std::string &key)
{
    return !key.empty() && std::all_of(key.begin(), key.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    });
}

std::vector<std::string> parse(const std::string &stored)
{
    std::vector<std::string> keys;
    for (size_t begin = 0; begin <= stored.size();) {
        size_t end = stored.find(';', begin);
        if (end == std::string::npos)
            end = stored.size();
        std::string key = stored.substr(begin, end - begin);
        if (is_option_key(key) && !contains(keys, key))
            keys.push_back(std::move(key));
        begin = end + 1;
    }
    return keys;
}

std::string serialize(const std::vector<std::string> &keys)
{
    std::string out;
    for (const std::string &key : keys)
        out += (out.empty() ? "" : ";") + key;
    return out;
}

bool contains(const std::vector<std::string> &keys, const std::string &key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

bool toggle(std::vector<std::string> &keys, const std::string &key)
{
    if (auto it = std::find(keys.begin(), keys.end(), key); it != keys.end()) {
        keys.erase(it);
        return false;
    }
    keys.push_back(key);
    return true;
}

std::vector<size_t> select(const std::vector<std::string> &starred, const std::vector<std::string> &available)
{
    std::vector<size_t>   out;
    std::set<std::string> seen;
    for (size_t i = 0; i < available.size(); ++i)
        if (contains(starred, available[i]) && seen.insert(available[i]).second)
            out.push_back(i);
    return out;
}

std::vector<std::string> load(const AppConfig &config, const std::string &tab)
{
    return parse(config.get(SECTION, tab));
}

void save(AppConfig &config, const std::string &tab, const std::vector<std::string> &keys)
{
    if (keys.empty())
        config.erase(SECTION, tab);
    else
        config.set(SECTION, tab, serialize(keys));
}

}} // namespace Slic3r::StarredSettings
