// The map reader, for the ruleset reader to share: a ruleset's [level] table
// is a level in a map's schema, and the two files should agree on what that
// means, and on how far any value may go. Nothing outside core/src includes
// this; it is the only place besides the readers themselves that sees toml++.

#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "keyumi/config_io.hpp"
#include "toml.hpp"

namespace keyumi::detail {

// The widest each kind of value may be, in authoring units. Nothing shipped
// comes near these. They are there so a ruleset from another machine or a
// replay cannot ask for a loop a billion long, or for a number past what
// Q16.16 holds, which converts differently from one processor to the next.
// Distances and coordinates alike stay within the widest arena's width.
inline constexpr double kMinArenaHalf = 1.0;
inline constexpr double kMaxArenaHalf = 64.0;
inline constexpr double kMaxDistance = 2.0 * kMaxArenaHalf;
inline constexpr double kMaxSpeed = 1000.0;
inline constexpr double kMaxScale = 10.0;
inline constexpr double kMaxTicks = 1'000'000.0;  // over four and a half hours
inline constexpr double kMaxCount = 10'000.0;
inline constexpr double kMaxDegrees = 360.0;

// What an event's action is called in a file, by WorldAction. The map reader
// reads these and the ruleset writer writes them, so a ruleset written out
// with a level event reads back as the same event only while both use this
// one list.
inline constexpr const char* kWorldActionNames[] = {"gravity", "turn_gravity", "player_gravity", "arrow_gravity",
                                                    "wrap_x",  "wrap_y",       "wall",           "platform"};
static_assert(std::size(kWorldActionNames) == kWorldActionCount);

// Paths as both readers resolve them, with '/' between parts. The directory
// a file is in, "." for a bare name; `path` from `directory`, unchanged when
// it is absolute; the directory above; and whether a file can be opened.
// Windows paths may use '\\' as well as '/'.
bool path_is_absolute(const std::string& path);
std::string directory_of(const std::string& path);
std::string join(const std::string& directory, const std::string& path);
std::string parent_of(const std::string& directory);
bool file_exists(const std::string& path);

// A table's entries in the order the file writes them. toml++ keeps a table
// sorted by key, but names are numbered in the order they are authored (the
// bestiary's kinds, a level's walls) and problems read best top to bottom.
inline std::vector<std::pair<std::string_view, const toml::node*>> in_file_order(const toml::table& table) {
    std::vector<std::pair<std::string_view, const toml::node*>> entries;
    for (auto&& [key, node] : table) entries.emplace_back(key.str(), &node);
    std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        const toml::source_position& x = a.second->source().begin;
        const toml::source_position& y = b.second->source().begin;
        return x.line != y.line ? x.line < y.line : x.column < y.column;
    });
    return entries;
}

// Replaces `config`'s level with the one described by `level`, which holds a
// map's [arena], [gravity], and lists but no [map] table. `source` names the
// file for error messages, or is empty for text, which reports "line N".
// Untrusted text never reaches the filesystem: a base map is refused, not read.
void map_read_level(const toml::table& level, const std::string& source, GameConfig& config,
                    std::vector<std::string>& errors, ConfigSource trust = ConfigSource::Local);

}  // namespace keyumi::detail
