#include "keyumi/config_io.hpp"
#include "keyumi/map.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <string_view>

#include "map_reader.hpp"

namespace keyumi {

namespace detail {

// '/' everywhere, and '\\' too on Windows, where a path from the filesystem
// may use either.
bool path_is_absolute(const std::string& path) {
    if (path.empty()) return false;
    if (path.front() == '/' || path.front() == '\\') return true;
    // A drive letter, as in C:\maps or C:/maps.
    return path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' &&
           (path[2] == '/' || path[2] == '\\');
}

std::string directory_of(const std::string& path) {
    const auto slash = path.find_last_of("/\\");
    if (slash == std::string::npos) return ".";
    return slash == 0 ? path.substr(0, 1) : path.substr(0, slash);
}

std::string join(const std::string& directory, const std::string& path) {
    if (path_is_absolute(path)) return path;
    if (directory.empty() || directory == ".") return path;
    return directory + "/" + path;
}

std::string parent_of(const std::string& directory) {
    const auto slash = directory.find_last_of("/\\");
    if (slash == std::string::npos) return directory == "." ? ".." : ".";
    return slash == 0 ? directory.substr(0, 1) : directory.substr(0, slash);
}

bool file_exists(const std::string& path) { return std::ifstream(path).good(); }

}  // namespace detail

namespace {

using detail::directory_of;
using detail::file_exists;
using detail::join;
using detail::parent_of;

// Only ever given a number already checked to be within a turn either way.
angle_t to_angle(double degrees) {
    const auto wrapped = static_cast<std::int64_t>(std::llround(degrees * (65536.0 / 360.0)));
    return static_cast<angle_t>(static_cast<std::uint64_t>(wrapped) & 0xFFFFu);
}

// A limit or a size, for a message: whole numbers without a decimal point.
std::string format(double value) {
    if (value == std::floor(value) && std::fabs(value) < 1e15) return std::to_string(static_cast<long long>(value));
    std::ostringstream out;
    out << value;
    return out.str();
}

bool arena_fits(double half) { return half >= detail::kMinArenaHalf && half <= detail::kMaxArenaHalf; }

// The most rows a [tiles] grid has, and the most cells in a row.
constexpr std::size_t kMaxTileSpan = 256;
// The most world units one cell can be.
constexpr double kMaxTileCell = 16.0;

// Parses one file, reporting a failure the way every other problem is.
std::optional<toml::table> parse(const std::string& path, std::vector<std::string>& errors,
                                 const std::string& named_by = "") {
    try {
        return toml::parse_file(path);
    } catch (const toml::parse_error& failure) {
        if (!file_exists(path)) {
            errors.push_back(named_by + "cannot open map '" + path + "'");
        } else {
            errors.push_back(path + ":" + std::to_string(failure.source().begin.line) + ": " +
                             std::string(failure.description()));
        }
        return std::nullopt;
    }
}

class MapReader {
public:
    MapReader(const std::string& path, GameConfig& config, MapInfo& info, std::vector<std::string>& errors,
              ConfigSource trust = ConfigSource::Local)
        : path_(path), config_(config), info_(info), errors_(errors), trust_(trust) {}

    void read(const toml::table& root) {
        // Stage spawns name their entrance group by its index in the level,
        // and a new level numbers its groups afresh: each is found again by
        // name, or a map laid over a mode would send its waves to the wrong
        // entrances.
        const std::vector<std::string> named = stage_groups();
        clear_level();
        read_level(root, 0);
        regroup(root, named);
        // What a map says about itself is its own, never its base's.
        read_info(table_at(root, "map"));
        if (info_.name.empty()) error(root, "a map needs a name under [map]");
    }

    // A level written inline, as a ruleset's [level].
    void read_inline(const toml::table& level) {
        clear_level();
        if (const toml::node* about = level.get("map")) {
            error(*about, "[level] holds a level only; a map with a name and a base is its own file");
        }
        read_level(level, 0);
    }

private:
    // The group each stage spawn names, in order, empty for any entrance.
    [[nodiscard]] std::vector<std::string> stage_groups() const {
        std::vector<std::string> names;
        for (int stage = 0; stage < config_.stage_count && stage < kMaxStages; ++stage) {
            const StageRules& rules = config_.stages[stage];
            for (int entry = 0; entry < rules.entry_count && entry < kMaxStageEntries; ++entry) {
                const int group = rules.entries[entry].group;
                names.emplace_back(group >= 0 && group < config_.spawn_group_count ? config_.spawn_group_names[group] : "");
            }
        }
        return names;
    }

    void regroup(const toml::table& root, const std::vector<std::string>& names) {
        std::size_t next = 0;
        for (int stage = 0; stage < config_.stage_count && stage < kMaxStages; ++stage) {
            StageRules& rules = config_.stages[stage];
            for (int entry = 0; entry < rules.entry_count && entry < kMaxStageEntries; ++entry) {
                const std::string& name = names[next++];
                if (name.empty()) continue;
                rules.entries[entry].group = config_.find_spawn_group(name);
                if (rules.entries[entry].group < 0) error(root, "the stages send monsters through '" + name + "', which this map has no entrance for");
            }
        }
    }

    // A base map's level comes first, then this file's: its tables override
    // the base's values key by key and its lists add to the base's.
    void read_level(const toml::table& root, int depth) {
        only_keys(root,
                  {"map", "arena", "gravity", "tiles", "walls", "platforms", "spawns", "monster_spawns", "events"},
                  "the top level");
        if (const toml::table* about = table_at(root, "map")) {
            if (const auto base = text(*about, "base")) read_base(*about->get("base"), *base, depth);
        }
        const toml::table* tiles = table_at(root, "tiles");
        if (tiles != nullptr) size_from_tiles(*tiles);
        read_arena(table_at(root, "arena"));
        read_gravity(table_at(root, "gravity"));
        for_each_table(root, "walls", [&](const toml::table& wall) { read_wall(wall); });
        for_each_table(root, "platforms", [&](const toml::table& platform) { read_platform(platform); });
        for_each_table(root, "spawns", [&](const toml::table& spawn) { read_spawn(spawn); });
        for_each_table(root, "monster_spawns", [&](const toml::table& spawn) { read_monster_spawn(spawn); });
        // After the lists, so walls and platforms listed by hand keep their
        // numbers for events.
        if (tiles != nullptr) read_tiles(*tiles);
        for_each_table(root, "events", [&](const toml::table& event) { read_event(event); });
    }

    // ---- Tiles ----------------------------------------------------------------

    // A level drawn as text, one character per cell, the top row first:
    //
    //   #        a solid block; neighbouring blocks merge into walls
    //   -        a one-way ledge along the top of the cell
    //   1 to 8   that seat's spawn, standing on the bottom of the cell
    //   a letter a monster entrance in the group `monsters` names for it
    //   * or ?   a monster entrance in no group
    //   . space  open air
    //
    // The grid sets the arena's size, cell by cell, unless [arena] says
    // otherwise, and covers it from the top left corner.
    struct Grid {
        double cell = 1.0;
        std::vector<std::string> rows;
        int columns = 0;
    };

    // A grid is at most kMaxTileSpan cells each way, which no arena needs more
    // than, and which keeps a damaged or hostile one from asking for more
    // memory than there is.
    std::optional<Grid> grid_of(const toml::table& table) {
        only_keys(table, {"cell", "rows", "monsters"}, "[tiles]");
        Grid grid;
        if (const auto cell = number(table, "cell")) {
            if (*cell <= 0.0 || *cell > kMaxTileCell) {
                error(*table.get("cell"), "'cell' should be more than zero and at most " + format(kMaxTileCell));
                return std::nullopt;
            }
            grid.cell = *cell;
        }
        const auto rows = text(table, "rows");
        if (!rows) {
            if (table.get("rows") == nullptr) error(table, "[tiles] needs 'rows', the grid as a multi-line string");
            return std::nullopt;
        }
        std::string line;
        std::size_t widest = 0;
        for (const char c : *rows + "\n") {
            if (c == '\r') continue;
            if (c != '\n') {
                line += c;
                continue;
            }
            if (!line.empty()) grid.rows.push_back(line);
            widest = std::max(widest, line.size());
            line.clear();
            if (grid.rows.size() > kMaxTileSpan) break;
        }
        if (grid.rows.size() > kMaxTileSpan || widest > kMaxTileSpan) {
            error(*table.get("rows"), "'rows' holds at most " + std::to_string(kMaxTileSpan) + " rows of " +
                                          std::to_string(kMaxTileSpan) + " cells");
            return std::nullopt;
        }
        grid.columns = static_cast<int>(widest);
        if (grid.rows.empty()) {
            error(*table.get("rows"), "'rows' has no cells");
            return std::nullopt;
        }
        return grid;
    }

    void size_from_tiles(const toml::table& table) {
        const std::optional<Grid> grid = grid_of(table);
        if (!grid) return;
        const double half_width = grid->columns * grid->cell / 2.0;
        const double half_height = static_cast<double>(grid->rows.size()) * grid->cell / 2.0;
        if (!arena_fits(half_width) || !arena_fits(half_height)) {
            error(*table.get("rows"), "the grid makes an arena " + format(half_width * 2) + " by " +
                                          format(half_height * 2) + ", and each way should be from " +
                                          format(detail::kMinArenaHalf * 2) + " to " +
                                          format(detail::kMaxArenaHalf * 2));
            return;
        }
        config_.arena_half_width = fx_from_double(half_width);
        config_.arena_half_height = fx_from_double(half_height);
    }

    void read_tiles(const toml::table& table) {
        const std::size_t errors_before = errors_.size();
        const std::optional<Grid> found = grid_of(table);
        // grid_of reported its problems once already, from size_from_tiles.
        errors_.resize(errors_before);
        if (!found) return;
        const Grid& grid = *found;
        const int rows = static_cast<int>(grid.rows.size());
        const int columns = grid.columns;
        const auto at = [&](int row, int column) {
            const std::string& line = grid.rows[static_cast<std::size_t>(row)];
            return column < static_cast<int>(line.size()) ? line[static_cast<std::size_t>(column)] : '.';
        };
        // Cell edges in world units, measured from the arena's top left.
        const double left = -static_cast<double>(config_.arena_half_width) / kFxOne;
        const double top = static_cast<double>(config_.arena_half_height) / kFxOne;
        const double cell = grid.cell;

        std::vector<std::pair<char, std::string>> groups;
        if (const toml::node* node = table.get("monsters")) {
            if (const toml::table* legend = node->as_table()) {
                for (const auto& [key, value] : detail::in_file_order(*legend)) {
                    const auto name = value->value_exact<std::string>();
                    const bool letter = key.size() == 1 && std::isalpha(static_cast<unsigned char>(key[0])) != 0;
                    if (!letter || !name) {
                        error(*value, "each entry in 'monsters' maps one letter to a group name");
                        continue;
                    }
                    groups.emplace_back(key[0], *name);
                }
            } else {
                error(*node, "'monsters' should be written { a = \"east\", b = \"west\" }");
            }
        }

        // Blocks: runs along each row, then runs that line up exactly in the
        // rows below merged into one box, so a wall of cells is one wall.
        const auto cell_index = [&](int row, int column) {
            return static_cast<std::size_t>(row) * static_cast<std::size_t>(columns) + static_cast<std::size_t>(column);
        };
        std::vector<bool> taken(static_cast<std::size_t>(rows) * static_cast<std::size_t>(columns), false);
        const auto used = [&](int row, int column) { return taken[cell_index(row, column)]; };
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                if (at(row, column) != '#' || used(row, column)) continue;
                int end = column;
                while (end + 1 < columns && at(row, end + 1) == '#' && !used(row, end + 1)) ++end;
                int bottom = row;
                const auto row_matches = [&](int below) {
                    for (int c = column; c <= end; ++c) {
                        if (at(below, c) != '#' || used(below, c)) return false;
                    }
                    const bool wider = (column > 0 && at(below, column - 1) == '#' && !used(below, column - 1)) ||
                                       (end + 1 < columns && at(below, end + 1) == '#' && !used(below, end + 1));
                    return !wider;
                };
                while (bottom + 1 < rows && row_matches(bottom + 1)) ++bottom;
                for (int r = row; r <= bottom; ++r) {
                    for (int c = column; c <= end; ++c) taken[cell_index(r, c)] = true;
                }
                if (config_.wall_count >= kMaxWalls) {
                    error(table, "the tiles make more than " + std::to_string(kMaxWalls) + " walls");
                    return;
                }
                const double width = (end - column + 1) * cell;
                const double height = (bottom - row + 1) * cell;
                const Vec2 center(fx_from_double(left + column * cell + width / 2),
                                  fx_from_double(top - row * cell - height / 2));
                config_.walls[config_.wall_count++] = WallBox{center, Vec2(fx_from_double(width / 2), fx_from_double(height / 2))};
                wall_ids_.emplace_back();
            }
        }

        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                const char c = at(row, column);
                const double x = left + (column + 0.5) * cell;
                if (c == '-') {
                    if (column > 0 && at(row, column - 1) == '-') continue;
                    int end = column;
                    while (end + 1 < columns && at(row, end + 1) == '-') ++end;
                    if (config_.platform_count >= kMaxPlatforms) {
                        error(table, "the tiles make more than " + std::to_string(kMaxPlatforms) + " ledges");
                        return;
                    }
                    const double length = (end - column + 1) * cell;
                    config_.platforms[config_.platform_count++] =
                        Platform{Vec2(fx_from_double(left + column * cell + length / 2), fx_from_double(top - row * cell)),
                                 fx_from_double(length / 2), 0};
                    platform_ids_.emplace_back();
                } else if (c >= '1' && c <= '8') {
                    const int seat = c - '1';
                    if (seat >= kMaxPlayers) continue;
                    // Half a unit up from the cell's floor, so a body stands
                    // on whatever is below it whatever the cell size.
                    const Vec2 spot(fx_from_double(x), fx_from_double(top - (row + 1) * cell + 0.5));
                    config_.spawns[seat] = spot;
                    config_.spawn_count = std::max(config_.spawn_count, seat + 1);
                } else if (c == '*' || c == '?' || std::isalpha(static_cast<unsigned char>(c)) != 0) {
                    std::string group;
                    if (c != '*' && c != '?') {
                        const auto named = std::find_if(groups.begin(), groups.end(),
                                                        [&](const auto& entry) { return entry.first == c; });
                        if (named == groups.end()) {
                            error(table, std::string("tile '") + c + "' is not in 'monsters' and means nothing");
                            continue;
                        }
                        group = named->second;
                    }
                    add_monster_spawn(table, Vec2(fx_from_double(x), fx_from_double(top - (row + 0.5) * cell)), group);
                } else if (c != '.' && c != ' ' && c != '#') {
                    error(table, std::string("tile '") + c + "' means nothing (# - 1-8 letters * . are known)");
                }
            }
        }
    }

    // A base is another map in the same directory, by name, or a path from it.
    void read_base(const toml::node& node, const std::string& name, int depth) {
        if (trust_ == ConfigSource::Untrusted) {
            error(node, "a level from another machine or a replay is written out whole, and cannot build on a base");
            return;
        }
        if (depth >= 8) {
            error(node, "bases nested too deeply at '" + name + "'");
            return;
        }
        const bool path = name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
                          detail::path_is_absolute(name) ||
                          (name.size() > 5 && name.compare(name.size() - 5, 5, ".toml") == 0);
        const std::string base_path = join(directory_of(path_), path ? name : name + ".toml");
        const std::string location = path_ + ":" + std::to_string(node.source().begin.line) + ": ";
        const std::optional<toml::table> base = parse(base_path, errors_, location);
        if (!base) return;
        const std::string child = path_;
        path_ = base_path;
        read_level(*base, depth + 1);
        path_ = child;
    }

    // ---- Reporting ----------------------------------------------------------

    void error(const toml::node& node, const std::string& message) {
        const std::string line = std::to_string(node.source().begin.line);
        errors_.push_back((path_.empty() ? "line " + line : path_ + ":" + line) + ": " + message);
    }

    void only_keys(const toml::table& table, std::initializer_list<std::string_view> allowed, const char* where) {
        for (const auto& [key, node_pointer] : detail::in_file_order(table)) {
            const toml::node& node = *node_pointer;
            if (std::find(allowed.begin(), allowed.end(), key) != allowed.end()) continue;
            std::string expected;
            for (const std::string_view name : allowed) expected += (expected.empty() ? "" : ", ") + std::string(name);
            error(node, "unknown key '" + std::string(key) + "' in " + where + " (expected " + expected + ")");
        }
    }

    // ---- Reading values -----------------------------------------------------

    const toml::table* table_at(const toml::table& root, const char* key) {
        const toml::node* node = root.get(key);
        if (node == nullptr) return nullptr;
        if (const toml::table* table = node->as_table()) return table;
        error(*node, std::string("'") + key + "' should be a table, written [" + key + "]");
        return nullptr;
    }

    template <typename Each>
    void for_each_table(const toml::table& root, const char* key, Each each) {
        const toml::node* node = root.get(key);
        if (node == nullptr) return;
        const toml::array* array = node->as_array();
        if (array == nullptr) {
            error(*node, std::string("'") + key + "' should be a list of tables, each written [[" + key + "]]");
            return;
        }
        for (const toml::node& item : *array) {
            if (const toml::table* table = item.as_table()) {
                each(*table);
            } else {
                error(item, std::string("each entry in '") + key + "' should be a table");
            }
        }
    }

    std::optional<double> number(const toml::table& table, const char* key, bool required = false) {
        const toml::node* node = table.get(key);
        if (node == nullptr) {
            if (required) error(table, std::string("missing '") + key + "'");
            return std::nullopt;
        }
        if (const auto value = node->value<double>(); value && std::isfinite(*value)) return value;
        error(*node, std::string("'") + key + "' should be a number");
        return std::nullopt;
    }

    // A number from `low` to `high`.
    std::optional<double> number_in(const toml::table& table, const char* key, double low, double high) {
        const auto value = number(table, key);
        if (!value || (*value >= low && *value <= high)) return value;
        error(*table.get(key), std::string("'") + key + "' should be from " + format(low) + " to " + format(high));
        return std::nullopt;
    }

    std::optional<double> degrees(const toml::table& table, const char* key) {
        return number_in(table, key, -detail::kMaxDegrees, detail::kMaxDegrees);
    }

    std::optional<double> speed(const toml::table& table, const char* key) {
        return number_in(table, key, 0.0, detail::kMaxSpeed);
    }

    std::optional<std::int32_t> ticks(const toml::table& table, const char* key) {
        const toml::node* node = table.get(key);
        if (node == nullptr) return std::nullopt;
        const auto value = node->value_exact<std::int64_t>();
        if (value && *value >= 0 && static_cast<double>(*value) <= detail::kMaxTicks) {
            return static_cast<std::int32_t>(*value);
        }
        error(*node, std::string("'") + key + "' should be a whole number of ticks, from 0 to " +
                         format(detail::kMaxTicks));
        return std::nullopt;
    }

    std::optional<bool> flag(const toml::table& table, const char* key) {
        const toml::node* node = table.get(key);
        if (node == nullptr) return std::nullopt;
        if (const auto value = node->value_exact<bool>()) return value;
        error(*node, std::string("'") + key + "' should be true or false");
        return std::nullopt;
    }

    std::optional<std::string> text(const toml::table& table, const char* key) {
        const toml::node* node = table.get(key);
        if (node == nullptr) return std::nullopt;
        if (const auto value = node->value_exact<std::string>()) return value;
        error(*node, std::string("'") + key + "' should be a string");
        return std::nullopt;
    }

    // A point or a size, written [x, y], each no further from zero than the
    // widest arena is wide.
    std::optional<Vec2> pair(const toml::table& table, const char* key, bool required = true) {
        const toml::node* node = table.get(key);
        if (node == nullptr) {
            if (required) error(table, std::string("missing '") + key + "', written [x, y]");
            return std::nullopt;
        }
        const toml::array* array = node->as_array();
        if (array != nullptr && array->size() == 2) {
            const auto x = (*array)[0].value<double>();
            const auto y = (*array)[1].value<double>();
            const auto fits = [](double value) { return std::fabs(value) <= detail::kMaxDistance; };
            if (x && y && fits(*x) && fits(*y)) return Vec2(fx_from_double(*x), fx_from_double(*y));
            if (x && y) {
                error(*node, std::string("'") + key + "' should be two numbers from " + format(-detail::kMaxDistance) +
                                 " to " + format(detail::kMaxDistance));
                return std::nullopt;
            }
        }
        error(*node, std::string("'") + key + "' should be two numbers, written [x, y]");
        return std::nullopt;
    }

    std::vector<std::string> strings(const toml::table& table, const char* key) {
        std::vector<std::string> out;
        const toml::node* node = table.get(key);
        if (node == nullptr) return out;
        const toml::array* array = node->as_array();
        if (array == nullptr) {
            error(*node, std::string("'") + key + "' should be a list of strings");
            return out;
        }
        for (const toml::node& item : *array) {
            if (const auto value = item.value_exact<std::string>()) {
                out.push_back(*value);
            } else {
                error(item, std::string("'") + key + "' should hold only strings");
            }
        }
        return out;
    }

    // ---- The level ----------------------------------------------------------

    void clear_level() {
        config_.wall_count = 0;
        config_.platform_count = 0;
        config_.spawn_count = 0;
        config_.monster_spawn_count = 0;
        config_.spawn_group_count = 0;
        config_.world_event_count = 0;
        std::fill(std::begin(config_.walls), std::end(config_.walls), WallBox{});
        std::fill(std::begin(config_.platforms), std::end(config_.platforms), Platform{});
        std::fill(std::begin(config_.spawns), std::end(config_.spawns), Vec2{});
        std::fill(std::begin(config_.monster_spawns), std::end(config_.monster_spawns), Vec2{});
        std::fill(std::begin(config_.monster_spawn_groups), std::end(config_.monster_spawn_groups), -1);
        std::memset(config_.spawn_group_names, 0, sizeof(config_.spawn_group_names));
        std::fill(std::begin(config_.world_events), std::end(config_.world_events), WorldEvent{});
    }

    void read_info(const toml::table* table) {
        if (table == nullptr) return;
        only_keys(*table, {"name", "base", "description", "tags", "players", "symmetry", "theme"}, "[map]");
        if (auto name = text(*table, "name")) info_.name = *name;
        if (auto description = text(*table, "description")) info_.description = *description;
        if (auto theme = text(*table, "theme")) info_.theme = *theme;
        info_.tags = strings(*table, "tags");

        if (const toml::node* players = table->get("players")) {
            // Either one count, or [fewest, most].
            const toml::array* range = players->as_array();
            const auto single = players->value_exact<std::int64_t>();
            std::optional<std::int64_t> low = single;
            std::optional<std::int64_t> high = single;
            if (range != nullptr && range->size() == 2) {
                low = (*range)[0].value_exact<std::int64_t>();
                high = (*range)[1].value_exact<std::int64_t>();
            }
            if (low && high && *low >= 1 && *low <= *high && *high <= kMaxPlayers) {
                info_.min_players = static_cast<int>(*low);
                info_.max_players = static_cast<int>(*high);
            } else {
                error(*players, "'players' should be a count, or [fewest, most], from 1 to " +
                                    std::to_string(kMaxPlayers));
            }
        }

        for (const std::string& symmetry : strings(*table, "symmetry")) {
            if (symmetry == "mirror_x") {
                info_.mirror_x = true;
            } else if (symmetry == "mirror_y") {
                info_.mirror_y = true;
            } else if (symmetry == "rotate_180") {
                info_.rotate_180 = true;
            } else if (symmetry == "rotate_90") {
                info_.rotate_90 = true;
            } else {
                error(*table->get("symmetry"),
                      "unknown symmetry '" + symmetry + "' (mirror_x, mirror_y, rotate_180, rotate_90)");
            }
        }
    }

    void read_arena(const toml::table* table) {
        if (table == nullptr) return;
        only_keys(*table, {"half_width", "half_height", "spawn_separation", "wrap"}, "[arena]");
        const auto half = [&](const char* key, fx& field) {
            const auto value = number(*table, key);
            if (!value) return;
            if (!arena_fits(*value)) {
                error(*table->get(key), std::string("'") + key + "' should be from " + format(detail::kMinArenaHalf) +
                                            " to " + format(detail::kMaxArenaHalf));
                return;
            }
            field = fx_from_double(*value);
        };
        half("half_width", config_.arena_half_width);
        half("half_height", config_.arena_half_height);
        if (const auto separation = number(*table, "spawn_separation")) {
            if (*separation <= 0.0 || *separation > detail::kMaxDistance) {
                error(*table->get("spawn_separation"),
                      "'spawn_separation' should be more than zero and at most " + format(detail::kMaxDistance));
            } else {
                config_.spawn_separation = fx_from_double(*separation);
            }
        }

        if (const toml::node* wrap = table->get("wrap")) {
            if (const toml::table* axes = wrap->as_table()) {
                only_keys(*axes, {"x", "y"}, "[arena] wrap");
                if (const auto x = flag(*axes, "x")) config_.wrap_x = *x ? 1 : 0;
                if (const auto y = flag(*axes, "y")) config_.wrap_y = *y ? 1 : 0;
            } else {
                error(*wrap, "'wrap' should be written { x = true, y = false }");
            }
        }

    }

    void read_gravity(const toml::table* table) {
        if (table == nullptr) return;
        only_keys(*table, {"angle", "player", "arrow", "terminal_speed"}, "[gravity]");
        if (const auto angle = degrees(*table, "angle")) config_.gravity_angle = to_angle(*angle);
        if (const auto player = speed(*table, "player")) config_.gravity_player = fx_from_double(*player);
        if (const auto arrow = speed(*table, "arrow")) config_.gravity_arrow = fx_from_double(*arrow);
        if (const auto terminal = speed(*table, "terminal_speed")) config_.terminal_speed = fx_from_double(*terminal);
    }

    // An id, unique within its list.
    void remember_id(const toml::table& table, std::vector<std::string>& ids) {
        std::string id;
        if (const auto value = text(table, "id")) {
            id = *value;
            if (id.empty() || std::find(ids.begin(), ids.end(), id) != ids.end()) {
                error(*table.get("id"), "ids must be non-empty and unique, and '" + id + "' is not");
                id.clear();
            }
        }
        ids.push_back(id);
    }

    bool room(const toml::table& table, std::int32_t count, int capacity, const char* what) {
        if (count < capacity) return true;
        error(table, "a map holds at most " + std::to_string(capacity) + " " + what);
        return false;
    }

    void read_wall(const toml::table& table) {
        only_keys(table, {"id", "center", "half"}, "[[walls]]");
        if (!room(table, config_.wall_count, kMaxWalls, "walls")) return;
        const auto center = pair(table, "center");
        const auto half = pair(table, "half");
        if (!center || !half) return;
        if (half->x <= 0 || half->y <= 0) {
            error(*table.get("half"), "a wall's 'half' sizes should be more than zero");
            return;
        }
        remember_id(table, wall_ids_);
        config_.walls[config_.wall_count++] = WallBox{*center, *half};
    }

    bool half_length_fits(const toml::table& table, double length) {
        if (length > 0.0 && length <= detail::kMaxDistance) return true;
        error(*table.get("half_length"),
              "'half_length' should be more than zero and at most " + format(detail::kMaxDistance));
        return false;
    }

    void read_platform(const toml::table& table) {
        only_keys(table, {"id", "center", "half_length", "vertical"}, "[[platforms]]");
        if (!room(table, config_.platform_count, kMaxPlatforms, "platforms")) return;
        const auto center = pair(table, "center");
        const auto length = number(table, "half_length", true);
        const bool vertical = flag(table, "vertical").value_or(false);
        if (!center || !length) return;
        if (!half_length_fits(table, *length)) return;
        remember_id(table, platform_ids_);
        config_.platforms[config_.platform_count++] = Platform{*center, fx_from_double(*length), vertical ? 1 : 0};
    }

    void read_spawn(const toml::table& table) {
        only_keys(table, {"at"}, "[[spawns]]");
        if (!room(table, config_.spawn_count, kMaxPlayers, "player spawns, one per seat")) return;
        if (const auto at = pair(table, "at")) config_.spawns[config_.spawn_count++] = *at;
    }

    void read_monster_spawn(const toml::table& table) {
        only_keys(table, {"at", "group"}, "[[monster_spawns]]");
        const auto at = pair(table, "at");
        if (!at) return;
        add_monster_spawn(table, *at, text(table, "group").value_or(""));
    }

    // An entrance, in the group by that name (made on first mention) or in
    // none when the name is empty.
    void add_monster_spawn(const toml::table& table, const Vec2& at, const std::string& name) {
        if (!room(table, config_.monster_spawn_count, kMaxMonsterSpawns, "monster spawns")) return;
        int group = -1;
        if (!name.empty() || table.get("group") != nullptr) {
            if (name.empty() || name.size() >= static_cast<std::size_t>(kNameLength)) {
                error(table, "group names are 1 to " + std::to_string(kNameLength - 1) + " characters");
                return;
            }
            group = config_.find_spawn_group(name);
            if (group < 0) {
                if (!room(table, config_.spawn_group_count, kMaxSpawnGroups, "spawn groups")) return;
                group = config_.spawn_group_count++;
                std::memcpy(config_.spawn_group_names[group], name.c_str(), name.size());
            }
        }
        const int slot = config_.monster_spawn_count++;
        config_.monster_spawns[slot] = at;
        config_.monster_spawn_groups[slot] = group;
    }

    // A wall or platform by its id, or by its place in the list from 1.
    std::optional<std::int32_t> reference(const toml::node& node, const std::vector<std::string>& ids,
                                          const char* what) {
        if (const auto id = node.value_exact<std::string>()) {
            const auto found = std::find(ids.begin(), ids.end(), *id);
            if (found != ids.end()) return static_cast<std::int32_t>(found - ids.begin());
            error(node, std::string("no ") + what + " has the id '" + *id + "'");
            return std::nullopt;
        }
        if (const auto number = node.value_exact<std::int64_t>()) {
            if (*number >= 1 && *number <= static_cast<std::int64_t>(ids.size())) {
                return static_cast<std::int32_t>(*number - 1);
            }
            error(node, std::string("there is no ") + what + " number " + std::to_string(*number));
            return std::nullopt;
        }
        error(node, std::string("a ") + what + " is named by its id or its number from 1");
        return std::nullopt;
    }

    void read_event(const toml::table& table) {
        only_keys(table,
                  {"at", "every", "warn", "gravity", "turn_gravity", "player_gravity", "arrow_gravity", "wrap_x",
                   "wrap_y", "wall", "platform", "to", "half", "half_length"},
                  "[[events]]");
        if (!room(table, config_.world_event_count, kMaxWorldEvents, "events")) return;

        WorldEvent event;
        const auto at = ticks(table, "at");
        if (!at) {
            if (table.get("at") == nullptr) error(table, "an event needs 'at', the tick it first fires on");
            return;
        }
        event.at = *at;
        event.every = ticks(table, "every").value_or(0);
        event.warn = ticks(table, "warn").value_or(0);

        const auto& actions = detail::kWorldActionNames;
        int chosen = -1;
        for (int index = 0; index < kWorldActionCount; ++index) {
            if (table.get(actions[index]) == nullptr) continue;
            if (chosen >= 0) {
                error(table, std::string("an event does one thing, but this one has both '") + actions[chosen] +
                                 "' and '" + actions[index] + "'");
                return;
            }
            chosen = index;
        }
        if (chosen < 0) {
            error(table, "an event needs one of gravity, turn_gravity, player_gravity, arrow_gravity, wrap_x, "
                         "wrap_y, wall, or platform");
            return;
        }
        event.action = chosen;
        const toml::node& value = *table.get(actions[chosen]);

        switch (chosen) {
            case kWorldGravity:
            case kWorldTurnGravity: {
                const auto turn = degrees(table, actions[chosen]);
                if (!turn) return;
                event.angle = to_angle(*turn);
                break;
            }
            case kWorldPlayerGravity:
            case kWorldArrowGravity: {
                const auto amount = speed(table, actions[chosen]);
                if (!amount) return;
                event.amount = fx_from_double(*amount);
                break;
            }
            case kWorldWrapX:
            case kWorldWrapY:
                if (const auto wraps = value.value_exact<bool>()) {
                    event.value = *wraps ? 1 : 0;
                } else if (value.value_exact<std::string>() == std::optional<std::string>("toggle")) {
                    event.value = 2;
                } else {
                    error(value, std::string("'") + actions[chosen] + "' should be true, false, or \"toggle\"");
                    return;
                }
                break;
            case kWorldMoveWall: {
                const auto target = reference(value, wall_ids_, "wall");
                const auto to = pair(table, "to");
                if (!target || !to) return;
                event.target = *target;
                event.position = *to;
                if (const auto half = pair(table, "half", false)) {
                    if (half->x <= 0 || half->y <= 0) {
                        error(*table.get("half"), "a wall's 'half' sizes should be more than zero");
                        return;
                    }
                    event.size = *half;
                }
                break;
            }
            case kWorldMovePlatform: {
                const auto target = reference(value, platform_ids_, "platform");
                const auto to = pair(table, "to");
                if (!target || !to) return;
                event.target = *target;
                event.position = *to;
                if (const auto length = number(table, "half_length")) {
                    if (!half_length_fits(table, *length)) return;
                    event.size = Vec2(fx_from_double(*length), 0);
                }
                break;
            }
            default: return;
        }

        // Keys that only mean something for another action are a mistake
        // worth hearing about.
        const auto applies = [&](std::string_view key) {
            if (chosen == kWorldMoveWall) return key == "to" || key == "half";
            if (chosen == kWorldMovePlatform) return key == "to" || key == "half_length";
            return false;
        };
        for (const char* key : {"to", "half", "half_length"}) {
            if (table.get(key) != nullptr && !applies(key)) {
                error(*table.get(key), std::string("'") + key + "' does not apply to " + actions[chosen]);
            }
        }
        config_.world_events[config_.world_event_count++] = event;
    }

    std::string path_;
    GameConfig& config_;
    MapInfo& info_;
    std::vector<std::string>& errors_;
    ConfigSource trust_ = ConfigSource::Local;
    std::vector<std::string> wall_ids_;
    std::vector<std::string> platform_ids_;
};

}  // namespace

std::string map_resolve(const std::string& name, const std::string& base_directory) {
    const bool path = name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
                      detail::path_is_absolute(name) ||
                      (name.size() > 5 && name.compare(name.size() - 5, 5, ".toml") == 0);
    if (path) return join(base_directory, name);
    const std::string file = "maps/" + name + ".toml";
    const std::string beside = join(base_directory, file);
    if (file_exists(beside)) return beside;
    const std::string above = join(parent_of(base_directory), file);
    return file_exists(above) ? above : beside;
}

namespace detail {

void map_read_level(const toml::table& level, const std::string& source, GameConfig& config,
                    std::vector<std::string>& errors, ConfigSource trust) {
    MapInfo ignored;
    MapReader(source, config, ignored, errors, trust).read_inline(level);
}

}  // namespace detail

bool map_load_file(const std::string& path, GameConfig& config, MapInfo* info, std::vector<std::string>& errors) {
    const std::optional<toml::table> root = parse(path, errors);
    if (!root) return false;
    MapInfo ignored;
    try {
        MapReader(path, config, info != nullptr ? *info : ignored, errors).read(*root);
    } catch (const std::exception& failure) {
        errors.push_back(path + ": the map could not be read: " + failure.what());
    }
    return true;
}

}  // namespace keyumi
