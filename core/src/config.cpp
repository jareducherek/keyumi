#include "keyumi/config_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <sstream>

#include "keyumi/map.hpp"
#include "map_reader.hpp"

namespace keyumi {
namespace {

const char* const kModeChoices[] = {"pvp", "pvm", nullptr};
const char* const kHitboxChoices[] = {"circle", "box", "capsule", nullptr};
const char* const kAbilityChoices[] = {"melee", "projectile", "lunge", "slam", "summon", nullptr};
const char* const kLocomotionChoices[] = {"walk", "hover", "hop", "still", nullptr};
const char* const kBrainChoices[] = {"brute", "skirmisher", "swarm", "sniper", "turret", "support", nullptr};
const char* const kWaveChoices[] = {"start", "after", "cleared", "remaining", nullptr};
const char* const kStompChoices[] = {"kill", "bounce", nullptr};
const char* const kLungeChoices[] = {"straight", "ground", "leap", nullptr};
const char* const kArmorChoices[] = {"none", "startup", nullptr};
const char* const kRetryChoices[] = {"none", "stage", "mission", nullptr};
const char* const kQuiverChoices[] = {"normal", "ricochet", "explosive", nullptr};

const char* const* choices_for(const char* name) {
    if (std::strcmp(name, "mode") == 0) return kModeChoices;
    if (std::strcmp(name, "hitbox") == 0) return kHitboxChoices;
    if (std::strcmp(name, "type") == 0) return kAbilityChoices;
    if (std::strcmp(name, "locomotion") == 0) return kLocomotionChoices;
    if (std::strcmp(name, "brain") == 0) return kBrainChoices;
    if (std::strcmp(name, "stomp") == 0) return kStompChoices;
    if (std::strcmp(name, "lunge") == 0) return kLungeChoices;
    if (std::strcmp(name, "armor") == 0) return kArmorChoices;
    if (std::strcmp(name, "stage_retry") == 0) return kRetryChoices;
    if (std::strcmp(name, "start_arrows") == 0) return kQuiverChoices;
    if (std::strcmp(name, "rival_arrows") == 0) return kQuiverChoices;
    return nullptr;
}

std::size_t stored_width(FieldKind kind) { return kind == FieldKind::Degrees ? sizeof(angle_t) : sizeof(std::int32_t); }

std::string list_choices(const char* const* choices) {
    std::string options;
    for (int index = 0; choices[index] != nullptr; ++index) {
        options += (index == 0 ? "" : ", ") + std::string(choices[index]);
    }
    return options;
}

int find_choice(const char* const* choices, const std::string& text) {
    for (int index = 0; choices[index] != nullptr; ++index) {
        if (text == choices[index]) return index;
    }
    return -1;
}

const ConfigField* find_field(const std::vector<ConfigField>& table, std::string_view key) {
    for (const ConfigField& field : table) {
        if (key == field.name) return &field;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Ranges
// ---------------------------------------------------------------------------

// The values a field may take, in authoring units, from `low` to `high`.
struct Range {
    double low = 0.0;
    double high = 0.0;
    bool above_low = false;  // `low` itself is out
};

// Every kind has a range wide enough for anything a mode would want, and a
// few fields a narrower one: a count that sizes a loop or fills a fixed pool
// goes no further than the pool, and a fraction stays a fraction.
Range range_of(const ConfigField& field) {
    using namespace detail;
    const std::string_view name = field.name;
    if (name == "player_count") return {1, kMaxPlayers};
    if (name == "team") return {-1, kMaxPlayers - 1};
    if (name == "mirror_observation") return {-1, 1};
    if (name == "rival_count") return {0, kMaxPlayers - 1};
    if (name == "rival_stage") return {0, kMaxStages};
    // A quiver spills arrow by arrow, a chest's charges fill one, and a volley
    // or a summon is one arrow or monster at a time, all from fixed pools.
    if (name == "bow_max_ammo" || name == "pickup_charges" || name == "count") return {0, kMaxArrows};
    if (name == "summon_cap") return {0, kMaxMonsters};
    if (name == "sword_max_targets") return {0, kMaxCombatants};
    if (name == "rival_skill" || name == "flee_health") return {0, 1};
    // Counted down in a byte of the player's state.
    if (name == "dash_jump_grace") return {0, 255};
    if (name == "arena_half_width" || name == "arena_half_height") return {kMinArenaHalf, kMaxArenaHalf};
    // A burst's damage falls off across its radius, which it is divided by.
    if (name == "explosion_radius") return {0, kMaxDistance, true};
    switch (field.kind) {
        case FieldKind::Distance: return {0, kMaxDistance};
        case FieldKind::Speed: return {0, kMaxSpeed};
        case FieldKind::Scale: return {0, kMaxScale};
        case FieldKind::Ticks: return {0, kMaxTicks};
        case FieldKind::Count: return {0, kMaxCount};
        case FieldKind::Degrees: return {-kMaxDegrees, kMaxDegrees};
        case FieldKind::Choice: {
            int count = 0;
            while (field.choices[count] != nullptr) ++count;
            return {0, static_cast<double>(count - 1)};
        }
        case FieldKind::Flag: return {0, 1};
    }
    return {};
}

bool within(const Range& range, double value) {
    return (range.above_low ? value > range.low : value >= range.low) && value <= range.high;
}

// `step` is the spacing of the values the field can store.
std::string format_number(double value, double step = 1.0 / static_cast<double>(kFxOne)) {
    std::ostringstream out;
    // Durations and counts are integral; print them without a decimal point so
    // the file reads like frame data rather than floating point noise.
    if (value == std::floor(value) && std::fabs(value) < 1e9) {
        out << static_cast<long long>(value);
        return out.str();
    }
    // The fewest places that land within half a step of the value, which
    // reading rounds back to the same stored number. Replays depend on that:
    // they carry their ruleset as text. Six places always suffice.
    const double reads_back = 0.49 * step;
    std::string text;
    for (int places = 1; places <= 6; ++places) {
        out.str({});
        out.precision(places);
        out << std::fixed << value;
        text = out.str();
        if (std::fabs(std::strtod(text.c_str(), nullptr) - value) < reads_back) break;
    }
    while (text.size() > 1 && text.back() == '0') text.pop_back();
    if (!text.empty() && text.back() == '.') text.pop_back();
    return text;
}

// "from 0 to 128", or "more than 0 and at most 128".
std::string describe(const Range& range) {
    if (range.above_low) return "more than " + format_number(range.low) + " and at most " + format_number(range.high);
    return "from " + format_number(range.low) + " to " + format_number(range.high);
}

double fx_text(fx value) { return static_cast<double>(value) / static_cast<double>(kFxOne); }

std::string number(fx value) { return format_number(fx_text(value)); }

std::string pair(const Vec2& value) { return "[" + number(value.x) + ", " + number(value.y) + "]"; }

std::string degrees(angle_t value) {
    return format_number(static_cast<double>(value) * (360.0 / 65536.0), 360.0 / 65536.0);
}

// A TOML string, quoted.
std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

// A name as a TOML key: bare when it can be, quoted otherwise.
std::string key(const std::string& name) {
    const bool bare = !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-';
    });
    return bare ? name : quoted(name);
}

std::string format_field(const void* object, const ConfigField& field) {
    const double value = config_read_field(object, field);
    if (field.choices != nullptr) {
        int count = 0;
        while (field.choices[count] != nullptr) ++count;
        const auto index = static_cast<int>(value);
        if (index >= 0 && index < count) return quoted(field.choices[index]);
    }
    if (field.kind == FieldKind::Flag) return value != 0.0 ? "true" : "false";
    if (field.kind == FieldKind::Degrees) return format_number(value, 360.0 / 65536.0);
    return format_number(value);
}

bool same_bytes(const void* a, const void* b, const ConfigField& field) {
    return std::memcmp(static_cast<const std::byte*>(a) + field.offset, static_cast<const std::byte*>(b) + field.offset,
                       stored_width(field.kind)) == 0;
}

// Index of `name` among the first `count` of `names`, or -1.
int find_name(const char (*names)[kNameLength], int count, std::string_view name) {
    for (int index = 0; index < count; ++index) {
        if (name == names[index]) return index;
    }
    return -1;
}

template <typename Named>
int find_named(const Named* items, int count, std::string_view name) {
    for (int index = 0; index < count; ++index) {
        if (name == items[index].name) return index;
    }
    return -1;
}

void copy_name(char (&destination)[kNameLength], const std::string& name) {
    std::memset(destination, 0, sizeof(destination));
    std::memcpy(destination, name.c_str(), name.size());
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------

// Per-seat overrides are held back and applied after everything else, so a
// [player.N] value wins over a [players] value no matter which file in an
// include chain set which.
struct PendingOverride {
    int seat = 0;
    const ConfigField* field = nullptr;
    double value = 0.0;
};

// Names that point at other sections - a spawn's monster kind and group, a
// monster's abilities, a summon's kind - may be defined later or in another
// file, so they are resolved once everything has been read.
struct PendingEntry {
    int stage = 0;
    std::string kind;
    std::string group;
    StageEntry entry;
    std::string location;
};

struct PendingAbilities {
    int kind = 0;
    std::vector<std::string> names;
    std::string location;
};

struct PendingSummon {
    int ability = 0;
    std::string kind;
    std::string location;
};

class RulesetReader {
public:
    RulesetReader(GameConfig& config, ConfigParseResult& result, ConfigSource trust = ConfigSource::Local)
        : config_(config), result_(result), trust_(trust) {}

    // Reads one file and everything it includes. `named_by` is the location
    // of the line that named it, empty for the file asked for.
    bool read_file(const std::string& path, const std::string& named_by) {
        if (depth_ >= 8) {
            error(named_by + "includes nested too deeply at '" + path + "'");
            return false;
        }
        toml::table root;
        try {
            root = toml::parse_file(path);
        } catch (const toml::parse_error& failure) {
            if (!detail::file_exists(path)) {
                error(named_by + "cannot open '" + path + "'");
                return false;
            }
            error(path + ":" + std::to_string(failure.source().begin.line) + ": " + std::string(failure.description()));
            return true;
        }
        const std::string outer = source_;
        source_ = path;
        ++depth_;
        read_root(root, detail::directory_of(path));
        --depth_;
        source_ = outer;
        return true;
    }

    void read_text(const std::string& text, const std::string& base_directory) {
        toml::table root;
        try {
            root = toml::parse(text);
        } catch (const toml::parse_error& failure) {
            error("line " + std::to_string(failure.source().begin.line) + ": " + std::string(failure.description()));
            return;
        }
        read_root(root, base_directory);
    }

    void finish() {
        for (const PendingOverride& pending : overrides_) {
            config_write_field(&config_.players[pending.seat], *pending.field, pending.value);
        }

        for (const PendingSummon& pending : summons_) {
            const int kind = config_.find_monster_kind(pending.kind);
            if (kind < 0) {
                error(pending.location + "no monster kind named '" + pending.kind + "' to summon");
                continue;
            }
            config_.abilities[pending.ability].summon_kind = kind;
        }

        for (const PendingAbilities& pending : ability_lists_) {
            MonsterRules& kind = config_.monster_kinds[pending.kind];
            kind.ability_count = 0;
            for (const std::string& name : pending.names) {
                const int ability = config_.find_ability(name);
                if (ability < 0) {
                    error(pending.location + "no ability named '" + name + "'");
                    continue;
                }
                kind.abilities[kind.ability_count++] = ability;
            }
        }

        for (const PendingEntry& pending : entries_) {
            const int kind = config_.find_monster_kind(pending.kind);
            if (kind < 0) {
                error(pending.location + "no monster kind named '" + pending.kind + "'");
                continue;
            }
            int group = -1;
            if (!pending.group.empty()) {
                group = config_.find_spawn_group(pending.group);
                if (group < 0) {
                    error(pending.location + "no monster spawn group named '" + pending.group + "'");
                    continue;
                }
            }
            StageRules& stage = config_.stages[pending.stage];
            if (stage.entry_count >= kMaxStageEntries) {
                error(pending.location + "a stage holds at most " + std::to_string(kMaxStageEntries) + " spawns");
                continue;
            }
            StageEntry entry = pending.entry;
            entry.kind = kind;
            entry.group = group;
            stage.entries[stage.entry_count++] = entry;
        }
        // Every value read was checked as it was read; this catches what the
        // config held before, and anything only the whole can show.
        validate_config(config_, result_.errors);
        result_.ok = result_.errors.empty();
    }

    // Something thrown from deep in the parser or the standard library is
    // reported like any other problem rather than ending the program.
    void failed(const std::exception& failure) {
        error(std::string("the ruleset could not be read: ") + failure.what());
        result_.ok = false;
    }

private:
    // ---- Reporting ----------------------------------------------------------

    void error(const std::string& message) { result_.errors.push_back(message); }

    std::string where(const toml::node& node) const {
        const std::string line = std::to_string(node.source().begin.line);
        return (source_.empty() ? "line " + line : source_ + ":" + line) + ": ";
    }

    void error(const toml::node& node, const std::string& message) { error(where(node) + message); }

    const toml::table* table_at(const toml::table& parent, const char* name, const char* written) {
        const toml::node* node = parent.get(name);
        if (node == nullptr) return nullptr;
        if (const toml::table* table = node->as_table()) return table;
        error(*node, std::string("'") + name + "' should be a table, written " + written);
        return nullptr;
    }

    bool valid_name(const toml::node& node, const std::string& name, const char* what) {
        if (!name.empty() && name.size() < static_cast<std::size_t>(kNameLength)) return true;
        error(node, std::string(what) + " names are 1 to " + std::to_string(kNameLength - 1) + " characters");
        return false;
    }

    // ---- Values -------------------------------------------------------------

    // A value inside the field's range, or nothing, reported, when it is not.
    std::optional<double> in_range(const toml::node& node, const ConfigField& field, double value) {
        const Range range = range_of(field);
        if (within(range, value)) return value;
        error(node, std::string(field.name) + " should be " + describe(range));
        return std::nullopt;
    }

    // A field's value in its authoring units, checked against its kind and
    // its range.
    std::optional<double> field_value(const toml::node& node, const ConfigField& field) {
        switch (field.kind) {
            case FieldKind::Choice: {
                if (const auto text = node.value_exact<std::string>()) {
                    const int index = find_choice(field.choices, *text);
                    if (index >= 0) return index;
                }
                error(node, std::string(field.name) + " should be one of " + list_choices(field.choices) +
                                ", as a quoted string");
                return std::nullopt;
            }
            case FieldKind::Flag:
                if (const auto flag = node.value_exact<bool>()) return *flag ? 1.0 : 0.0;
                error(node, std::string(field.name) + " should be true or false");
                return std::nullopt;
            case FieldKind::Ticks:
            case FieldKind::Count:
                if (const auto whole = node.value_exact<std::int64_t>()) {
                    return in_range(node, field, static_cast<double>(*whole));
                }
                error(node, std::string(field.name) + " should be a whole number");
                return std::nullopt;
            case FieldKind::Distance:
            case FieldKind::Speed:
            case FieldKind::Scale:
            case FieldKind::Degrees:
                if (const auto value = node.value<double>(); value && std::isfinite(*value)) {
                    return in_range(node, field, *value);
                }
                error(node, std::string(field.name) + " should be a number");
                return std::nullopt;
        }
        return std::nullopt;
    }

    // A whole number from zero to `high`.
    std::optional<std::int32_t> whole(const toml::node& node, const char* what, double high) {
        const auto value = node.value_exact<std::int64_t>();
        if (value && *value >= 0 && static_cast<double>(*value) <= high) return static_cast<std::int32_t>(*value);
        error(node, std::string(what) + " should be a whole number from 0 to " + format_number(high));
        return std::nullopt;
    }

    std::optional<std::string> text(const toml::node& node, const char* what) {
        if (const auto value = node.value_exact<std::string>()) return value;
        error(node, std::string(what) + " should be a quoted string");
        return std::nullopt;
    }

    // Applies every key of `table` that names a field in `fields`, and
    // reports the rest unless `extra` claims them.
    template <typename Extra>
    void assign_fields(const toml::table& table, void* object, const std::vector<ConfigField>& fields,
                       const std::string& where_written, Extra extra) {
        for (const auto& [name, node_pointer] : detail::in_file_order(table)) {
            const toml::node& node = *node_pointer;
            if (extra(name, node)) continue;
            const ConfigField* field = find_field(fields, name);
            if (field == nullptr) {
                error(node, "unknown key '" + std::string(name) + "' in " + where_written);
                continue;
            }
            if (const auto value = field_value(node, *field)) config_write_field(object, *field, *value);
        }
    }

    // ---- The file -------------------------------------------------------------

    // Includes first, then the level, then everything else, whatever order
    // the file writes them in.
    void read_root(const toml::table& root, const std::string& directory) {
        static const char* const kKeys[] = {"include", "map",     "ruleset", "match",  "players",
                                            "player",  "ability", "monster", "stages", "level"};
        for (const auto& [name, node_pointer] : detail::in_file_order(root)) {
            const toml::node& node = *node_pointer;
            if (std::find(std::begin(kKeys), std::end(kKeys), name) != std::end(kKeys)) continue;
            error(node, "unknown key '" + std::string(name) +
                            "' (expected include, map, ruleset, match, players, player, ability, monster, "
                            "stages, or level)");
        }

        if (const toml::node* include = root.get("include")) read_includes(*include, directory);
        read_level(root, directory);
        if (const toml::table* about = table_at(root, "ruleset", "[ruleset]")) read_about(*about);
        if (const toml::table* match = table_at(root, "match", "[match]")) read_match(*match);
        if (const toml::table* players = table_at(root, "players", "[players]")) read_players(*players);
        if (const toml::table* seats = table_at(root, "player", "[player.N]")) read_seats(*seats);
        if (const toml::table* abilities = table_at(root, "ability", "[ability.NAME]")) read_abilities(*abilities);
        if (const toml::table* monsters = table_at(root, "monster", "[monster.NAME]")) read_monsters(*monsters);
        if (const toml::node* stages = root.get("stages")) read_stages(*stages);
    }

    void read_includes(const toml::node& node, const std::string& directory) {
        if (trust_ == ConfigSource::Untrusted) {
            error(node, "a ruleset from another machine or a replay cannot include files");
            return;
        }
        std::vector<const toml::node*> paths;
        if (const toml::array* list = node.as_array()) {
            for (const toml::node& item : *list) paths.push_back(&item);
        } else {
            paths.push_back(&node);
        }
        for (const toml::node* item : paths) {
            if (const auto path = text(*item, "include")) read_file(detail::join(directory, *path), where(*item));
        }
    }

    void read_level(const toml::table& root, const std::string& directory) {
        const toml::node* map = root.get("map");
        const toml::node* level = root.get("level");
        if (map != nullptr && level != nullptr) {
            error(*level, "a ruleset names a map or writes out a [level], not both");
            return;
        }
        if (map != nullptr) {
            if (trust_ == ConfigSource::Untrusted) {
                error(*map, "a ruleset from another machine or a replay writes its level out as [level], "
                            "rather than naming a map");
                return;
            }
            const auto name = text(*map, "map");
            if (!name) return;
            const std::string path = map_resolve(*name, directory);
            std::vector<std::string> problems;
            if (!detail::file_exists(path)) {
                error(*map, "cannot open map '" + path + "'");
                return;
            }
            map_load_file(path, config_, nullptr, problems);
            for (const std::string& problem : problems) error(problem);
        } else if (level != nullptr) {
            if (const toml::table* table = level->as_table()) {
                std::vector<std::string> problems;
                detail::map_read_level(*table, source_, config_, problems, trust_);
                for (const std::string& problem : problems) error(problem);
            } else {
                error(*level, "'level' should be a table, written [level]");
            }
        }
    }

    void read_about(const toml::table& about) {
        for (const auto& [name, node_pointer] : detail::in_file_order(about)) {
            const toml::node& node = *node_pointer;
            if (name == "listed") {
                const toml::value<bool>* listed = node.as_boolean();
                if (listed == nullptr) {
                    error(node, "'listed' in [ruleset] should be true or false");
                } else if (depth_ <= 1) {
                    result_.listed = listed->get();
                }
                continue;
            }
            if (name != "name" && name != "description") {
                error(node, "unknown key '" + std::string(name) + "' in [ruleset] (expected name, description, listed)");
                continue;
            }
            const auto value = text(node, name == "name" ? "name" : "description");
            // What a ruleset calls itself is the loaded file's, not its includes'.
            if (!value || depth_ > 1) continue;
            (name == "name" ? result_.name : result_.description) = *value;
        }
    }

    void read_match(const toml::table& match) {
        assign_fields(match, &config_, config_fields(), "[match]", [&](std::string_view name, const toml::node& node) {
            if (find_field(level_fields(), name) == nullptr) return false;
            error(node, "'" + std::string(name) + "' is part of the level, so it belongs in the map");
            return true;
        });
    }

    // Each value is checked once and then written to every seat.
    void read_players(const toml::table& players) {
        for (const auto& [name, node_pointer] : detail::in_file_order(players)) {
            const toml::node& node = *node_pointer;
            const ConfigField* field = find_field(player_fields(), name);
            if (field == nullptr) {
                error(node, "unknown key '" + std::string(name) + "' in [players]");
                continue;
            }
            const auto value = field_value(node, *field);
            if (!value) continue;
            for (PlayerRules& rules : config_.players) config_write_field(&rules, *field, *value);
        }
    }

    void read_seats(const toml::table& seats) {
        for (const auto& [name, node_pointer] : detail::in_file_order(seats)) {
            const toml::node& node = *node_pointer;
            const std::string number(name);
            const int seat = number.size() == 1 && number[0] >= '1' && number[0] <= '0' + kMaxPlayers
                                 ? number[0] - '1'
                                 : -1;
            const toml::table* table = node.as_table();
            if (seat < 0 || table == nullptr) {
                error(node, "seats are [player.1] to [player." + std::to_string(kMaxPlayers) + "]");
                continue;
            }
            for (const auto& [field_name, value_node_pointer] : detail::in_file_order(*table)) {
            const toml::node& value_node = *value_node_pointer;
                const ConfigField* field = find_field(player_fields(), field_name);
                if (field == nullptr) {
                    error(value_node, "unknown key '" + std::string(field_name) + "' in [player." + number + "]");
                    continue;
                }
                if (const auto value = field_value(value_node, *field)) {
                    overrides_.push_back(PendingOverride{seat, field, *value});
                }
            }
        }
    }

    // The entry named `name` in a list of named things, created on first
    // mention, or -1 when the list is full.
    template <typename Named>
    int named_slot(Named* items, std::int32_t& count, int capacity, const std::string& name, const toml::node& node,
                   const char* what) {
        const int found = find_named(items, count, name);
        if (found >= 0) return found;
        if (count >= capacity) {
            error(node, "at most " + std::to_string(capacity) + " " + what);
            return -1;
        }
        items[count] = Named{};
        copy_name(items[count].name, name);
        return count++;
    }

    void read_abilities(const toml::table& abilities) {
        for (const auto& [name, node_pointer] : detail::in_file_order(abilities)) {
            const toml::node& node = *node_pointer;
            const std::string ability_name(name);
            const toml::table* table = node.as_table();
            if (table == nullptr || !valid_name(node, ability_name, "ability")) {
                if (table == nullptr) error(node, "an ability is a table, written [ability." + ability_name + "]");
                continue;
            }
            const int index = named_slot(config_.abilities, config_.ability_count, kMaxAbilities, ability_name, node,
                                         "abilities");
            if (index < 0) continue;
            assign_fields(*table, &config_.abilities[index], ability_fields(), "[ability." + ability_name + "]",
                          [&](std::string_view key_name, const toml::node& value) {
                              if (key_name != "summon") return false;
                              if (const auto kind = text(value, "summon")) {
                                  summons_.push_back(PendingSummon{index, *kind, where(value)});
                              }
                              return true;
                          });
        }
    }

    void read_monsters(const toml::table& monsters) {
        for (const auto& [name, node_pointer] : detail::in_file_order(monsters)) {
            const toml::node& node = *node_pointer;
            const std::string kind_name(name);
            const toml::table* table = node.as_table();
            if (table == nullptr || !valid_name(node, kind_name, "monster")) {
                if (table == nullptr) error(node, "a monster is a table, written [monster." + kind_name + "]");
                continue;
            }
            const int index = named_slot(config_.monster_kinds, config_.monster_kind_count, kMaxMonsterKinds,
                                         kind_name, node, "monster kinds");
            if (index < 0) continue;
            assign_fields(*table, &config_.monster_kinds[index], monster_fields(), "[monster." + kind_name + "]",
                          [&](std::string_view key_name, const toml::node& value) {
                              if (key_name != "abilities") return false;
                              read_ability_list(value, index);
                              return true;
                          });
        }
    }

    void read_ability_list(const toml::node& node, int kind) {
        const toml::array* list = node.as_array();
        PendingAbilities pending{kind, {}, where(node)};
        if (list == nullptr) {
            error(node, "abilities should be a list of ability names, written [\"claw\", \"bite\"]");
            return;
        }
        for (const toml::node& item : *list) {
            if (const auto name = text(item, "an ability name")) pending.names.push_back(*name);
        }
        if (pending.names.size() > static_cast<std::size_t>(kMaxMonsterAbilities)) {
            error(node, "a monster has at most " + std::to_string(kMaxMonsterAbilities) + " abilities");
            pending.names.resize(kMaxMonsterAbilities);
        }
        ability_lists_.push_back(std::move(pending));
    }

    // A file's stages replace any its includes listed: a mode's stages are
    // its own.
    void read_stages(const toml::node& node) {
        const toml::array* list = node.as_array();
        if (list == nullptr) {
            error(node, "'stages' should be a list of tables, each written [[stages]]");
            return;
        }
        std::fill(std::begin(config_.stages), std::end(config_.stages), StageRules{});
        config_.stage_count = 0;
        entries_.clear();
        for (const toml::node& item : *list) {
            const toml::table* stage = item.as_table();
            if (stage == nullptr) {
                error(item, "each stage should be a table, written [[stages]]");
                continue;
            }
            if (config_.stage_count >= kMaxStages) {
                error(item, "at most " + std::to_string(kMaxStages) + " stages");
                return;
            }
            read_stage(*stage, config_.stage_count++);
        }
    }

    void read_stage(const toml::table& table, int index) {
        StageRules& stage = config_.stages[index];
        stage.wave_count = 0;
        for (const auto& [name, node_pointer] : detail::in_file_order(table)) {
            const toml::node& node = *node_pointer;
            if (name == "max_alive") {
                if (const auto count = whole(node, "max_alive", detail::kMaxCount)) stage.max_alive = *count;
            } else if (name != "waves") {
                error(node, "unknown key '" + std::string(name) + "' in a stage (expected max_alive, waves)");
            }
        }
        const toml::array* waves = table.get("waves") != nullptr ? table.get("waves")->as_array() : nullptr;
        if (table.get("waves") != nullptr && waves == nullptr) {
            error(*table.get("waves"), "'waves' should be a list of tables, each written [[stages.waves]]");
        }
        if (waves != nullptr) {
            for (const toml::node& item : *waves) {
                const toml::table* wave = item.as_table();
                if (wave == nullptr) {
                    error(item, "each wave should be a table, written [[stages.waves]]");
                    continue;
                }
                if (stage.wave_count >= kMaxStageWaves) {
                    error(item, "a stage holds at most " + std::to_string(kMaxStageWaves) + " waves");
                    break;
                }
                read_wave(*wave, index, stage.wave_count++);
            }
        }
        // A stage with no waves still has the one that starts with it.
        if (stage.wave_count == 0) stage.wave_count = 1;
    }

    // trigger = "start" | "after" with ticks | "cleared" | "remaining" with
    // alive. The first wave starts with its stage and takes no trigger.
    void read_wave(const toml::table& table, int stage, int index) {
        StageWave& wave = config_.stages[stage].waves[index];
        wave = StageWave{};
        for (const auto& [name, node_pointer] : detail::in_file_order(table)) {
            const toml::node& node = *node_pointer;
            const std::string_view key_name = name;
            if (key_name != "trigger" && key_name != "ticks" && key_name != "alive" && key_name != "spawns") {
                error(node, "unknown key '" + std::string(key_name) +
                                "' in a wave (expected trigger, ticks, alive, spawns)");
            }
        }
        if (const toml::node* trigger = table.get("trigger")) {
            const auto name = text(*trigger, "trigger");
            const int found = name ? find_choice(kWaveChoices, *name) : -1;
            if (name && found < 0) error(*trigger, "trigger should be one of " + list_choices(kWaveChoices));
            if (found > 0 && index == 0) {
                error(*trigger, "the first wave starts with its stage, so it takes no trigger");
            } else if (found >= 0) {
                wave.trigger = found;
            }
        }
        const auto needs = [&](const char* key_name, bool wanted, double high) {
            const toml::node* node = table.get(key_name);
            if (wanted && node == nullptr) error(table, std::string("this trigger needs '") + key_name + "'");
            if (!wanted && node != nullptr) error(*node, std::string("'") + key_name + "' does not apply to this trigger");
            if (wanted && node != nullptr) {
                if (const auto value = whole(*node, key_name, high)) wave.value = *value;
            }
        };
        needs("ticks", wave.trigger == kWaveAfter, detail::kMaxTicks);
        needs("alive", wave.trigger == kWaveRemaining, detail::kMaxCount);

        const toml::node* spawns = table.get("spawns");
        if (spawns == nullptr) return;
        const toml::array* list = spawns->as_array();
        if (list == nullptr) {
            error(*spawns, "'spawns' should be a list of tables, written [{ monster = \"grunt\", count = 3 }]");
            return;
        }
        for (const toml::node& item : *list) {
            if (const toml::table* spawn = item.as_table()) {
                read_spawn(*spawn, stage, index);
            } else {
                error(item, "each spawn should be a table, written { monster = \"grunt\", count = 3 }");
            }
        }
    }

    // { monster = KIND, count = N, delay = TICKS, interval = TICKS,
    //   per_player = N, at = GROUP }; only monster and count are required.
    void read_spawn(const toml::table& table, int stage, int wave) {
        PendingEntry pending;
        pending.stage = stage;
        pending.location = where(table);
        pending.entry.wave = wave;
        pending.entry.interval = 30;
        bool complete = true;
        for (const auto& [name, node_pointer] : detail::in_file_order(table)) {
            const toml::node& node = *node_pointer;
            const std::string_view key_name = name;
            if (key_name == "monster") {
                const auto kind = text(node, "monster");
                complete = complete && kind.has_value();
                if (kind) pending.kind = *kind;
            } else if (key_name == "at") {
                const auto group = text(node, "at");
                complete = complete && group.has_value();
                if (group) pending.group = *group;
            } else if (key_name == "count" || key_name == "delay" || key_name == "interval" ||
                       key_name == "per_player") {
                const bool ticks = key_name == "delay" || key_name == "interval";
                const double high = ticks ? detail::kMaxTicks : detail::kMaxCount;
                const auto value = whole(node, std::string(key_name).c_str(), high);
                complete = complete && value.has_value();
                if (!value) continue;
                if (key_name == "count") pending.entry.count = *value;
                if (key_name == "delay") pending.entry.delay = *value;
                if (key_name == "interval") pending.entry.interval = *value;
                if (key_name == "per_player") pending.entry.per_player = *value;
            } else {
                error(node, "unknown key '" + std::string(key_name) +
                                "' in a spawn (expected monster, count, delay, interval, per_player, at)");
                complete = false;
            }
        }
        if (table.get("monster") == nullptr || table.get("count") == nullptr) {
            error(table, "a spawn needs a monster and a count");
            return;
        }
        if (complete) entries_.push_back(std::move(pending));
    }

    GameConfig& config_;
    ConfigParseResult& result_;
    ConfigSource trust_ = ConfigSource::Local;
    std::string source_;
    int depth_ = 0;
    std::vector<PendingOverride> overrides_;
    std::vector<PendingEntry> entries_;
    std::vector<PendingAbilities> ability_lists_;
    std::vector<PendingSummon> summons_;
};

// ---------------------------------------------------------------------------
// Writing
// ---------------------------------------------------------------------------

void write_fields(std::ostringstream& out, const void* object, const std::vector<ConfigField>& fields,
                  bool with_docs) {
    for (const ConfigField& field : fields) {
        if (with_docs) out << "\n# " << field.doc << "\n";
        out << field.name << " = " << format_field(object, field) << "\n";
    }
}

void write_level(std::ostringstream& out, const GameConfig& config) {
    out << "\n# ---- Level ------------------------------------------------------------\n"
        << "# The level, written out. A mode names a map from config/maps instead,\n"
        << "# which replaces all of it.\n"
        << "\n[level.arena]\n"
        << "half_width = " << number(config.arena_half_width) << "\n"
        << "half_height = " << number(config.arena_half_height) << "\n"
        << "spawn_separation = " << number(config.spawn_separation) << "\n"
        << "wrap = { x = " << (config.wrap_x != 0 ? "true" : "false")
        << ", y = " << (config.wrap_y != 0 ? "true" : "false") << " }\n"
        << "\n[level.gravity]\n"
        << "angle = " << degrees(config.gravity_angle) << "\n"
        << "player = " << number(config.gravity_player) << "\n"
        << "arrow = " << number(config.gravity_arrow) << "\n"
        << "terminal_speed = " << number(config.terminal_speed) << "\n";

    for (int i = 0; i < std::min(config.wall_count, kMaxWalls); ++i) {
        out << "\n[[level.walls]]\ncenter = " << pair(config.walls[i].center) << "\nhalf = " << pair(config.walls[i].half)
            << "\n";
    }
    for (int i = 0; i < std::min(config.platform_count, kMaxPlatforms); ++i) {
        const Platform& platform = config.platforms[i];
        out << "\n[[level.platforms]]\ncenter = " << pair(platform.center)
            << "\nhalf_length = " << number(platform.half_width) << "\n";
        if (platform.vertical != 0) out << "vertical = true\n";
    }
    for (int i = 0; i < std::min(config.spawn_count, kMaxPlayers); ++i) {
        out << "\n[[level.spawns]]\nat = " << pair(config.spawns[i]) << "\n";
    }
    for (int i = 0; i < std::min(config.monster_spawn_count, kMaxMonsterSpawns); ++i) {
        out << "\n[[level.monster_spawns]]\nat = " << pair(config.monster_spawns[i]) << "\n";
        const int group = config.monster_spawn_groups[i];
        if (group >= 0 && group < config.spawn_group_count) {
            out << "group = " << quoted(config.spawn_group_names[group]) << "\n";
        }
    }
    for (int i = 0; i < std::min(config.world_event_count, kMaxWorldEvents); ++i) {
        const WorldEvent& event = config.world_events[i];
        if (event.action < 0 || event.action >= kWorldActionCount) continue;
        out << "\n[[level.events]]\nat = " << event.at << "\n";
        if (event.every > 0) out << "every = " << event.every << "\n";
        if (event.warn > 0) out << "warn = " << event.warn << "\n";
        out << detail::kWorldActionNames[event.action] << " = ";
        switch (event.action) {
            case kWorldGravity:
            case kWorldTurnGravity: out << degrees(event.angle) << "\n"; break;
            case kWorldPlayerGravity:
            case kWorldArrowGravity: out << number(event.amount) << "\n"; break;
            case kWorldWrapX:
            case kWorldWrapY: out << (event.value == 2 ? "\"toggle\"" : event.value != 0 ? "true" : "false") << "\n"; break;
            case kWorldMoveWall:
                out << event.target + 1 << "\nto = " << pair(event.position) << "\n";
                if (event.size != Vec2()) out << "half = " << pair(event.size) << "\n";
                break;
            case kWorldMovePlatform:
                out << event.target + 1 << "\nto = " << pair(event.position) << "\n";
                if (event.size.x != 0) out << "half_length = " << number(event.size.x) << "\n";
                break;
            default: break;
        }
    }
}

void write_stages(std::ostringstream& out, const GameConfig& config) {
    for (int i = 0; i < std::min(config.stage_count, kMaxStages); ++i) {
        const StageRules& stage = config.stages[i];
        out << "\n[[stages]]\n";
        if (stage.max_alive > 0) out << "max_alive = " << stage.max_alive << "\n";
        for (int w = 0; w < std::min(stage.wave_count, kMaxStageWaves); ++w) {
            const StageWave& wave = stage.waves[w];
            out << "\n[[stages.waves]]\n";
            if (w > 0) out << "trigger = " << quoted(kWaveChoices[wave.trigger]) << "\n";
            if (w > 0 && wave.trigger == kWaveAfter) out << "ticks = " << wave.value << "\n";
            if (w > 0 && wave.trigger == kWaveRemaining) out << "alive = " << wave.value << "\n";
            out << "spawns = [\n";
            for (int e = 0; e < std::min(stage.entry_count, kMaxStageEntries); ++e) {
                const StageEntry& entry = stage.entries[e];
                if (entry.wave != w) continue;
                const char* kind = entry.kind >= 0 && entry.kind < config.monster_kind_count
                                       ? config.monster_kinds[entry.kind].name
                                       : "?";
                out << "  { monster = " << quoted(kind) << ", count = " << entry.count << ", delay = " << entry.delay
                    << ", interval = " << entry.interval;
                if (entry.per_player != 0) out << ", per_player = " << entry.per_player;
                if (entry.group >= 0 && entry.group < config.spawn_group_count) {
                    out << ", at = " << quoted(config.spawn_group_names[entry.group]);
                }
                out << " },\n";
            }
            out << "]\n";
        }
    }
}

// ---------------------------------------------------------------------------
// Hashing
// ---------------------------------------------------------------------------

struct Digest {
    std::uint64_t value = 1469598103934665603ULL;

    void bytes(const void* data, std::size_t size) {
        const auto* cursor = static_cast<const std::uint8_t*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            value ^= cursor[i];
            value *= 1099511628211ULL;
        }
    }
    void i32(std::int32_t number) { bytes(&number, sizeof(number)); }
    void vec(const Vec2& v) {
        i32(v.x);
        i32(v.y);
    }
    void table(const void* object, const std::vector<ConfigField>& fields) {
        for (const ConfigField& field : fields) {
            bytes(static_cast<const std::byte*>(object) + field.offset, stored_width(field.kind));
        }
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// Tables
// ---------------------------------------------------------------------------

const std::vector<ConfigField>& config_fields() {
    static const std::vector<ConfigField> fields = {
#define KEYUMI_FIELD_ENTRY(type, name, default_value, kind, doc) \
    ConfigField{#name, FieldKind::kind, offsetof(GameConfig, name), doc, choices_for(#name)},
        KEYUMI_CONFIG_FIELDS(KEYUMI_FIELD_ENTRY)
#undef KEYUMI_FIELD_ENTRY
    };
    return fields;
}

const std::vector<ConfigField>& level_fields() {
    static const std::vector<ConfigField> fields = {
#define KEYUMI_FIELD_ENTRY(type, name, default_value, kind, doc) \
    ConfigField{#name, FieldKind::kind, offsetof(GameConfig, name), doc, choices_for(#name)},
        KEYUMI_LEVEL_FIELDS(KEYUMI_FIELD_ENTRY)
#undef KEYUMI_FIELD_ENTRY
    };
    return fields;
}

const std::vector<ConfigField>& player_fields() {
    static const std::vector<ConfigField> fields = {
#define KEYUMI_FIELD_ENTRY(type, name, default_value, kind, doc) \
    ConfigField{#name, FieldKind::kind, offsetof(PlayerRules, name), doc, choices_for(#name)},
        KEYUMI_PLAYER_FIELDS(KEYUMI_FIELD_ENTRY)
#undef KEYUMI_FIELD_ENTRY
    };
    return fields;
}

const std::vector<ConfigField>& monster_fields() {
    static const std::vector<ConfigField> fields = {
#define KEYUMI_FIELD_ENTRY(type, name, default_value, kind, doc) \
    ConfigField{#name, FieldKind::kind, offsetof(MonsterRules, name), doc, choices_for(#name)},
        KEYUMI_MONSTER_FIELDS(KEYUMI_FIELD_ENTRY)
#undef KEYUMI_FIELD_ENTRY
    };
    return fields;
}

const std::vector<ConfigField>& ability_fields() {
    static const std::vector<ConfigField> fields = {
#define KEYUMI_FIELD_ENTRY(type, name, default_value, kind, doc) \
    ConfigField{#name, FieldKind::kind, offsetof(AbilityRules, name), doc, choices_for(#name)},
        KEYUMI_ABILITY_FIELDS(KEYUMI_FIELD_ENTRY)
#undef KEYUMI_FIELD_ENTRY
    };
    return fields;
}

double config_read_field(const void* object, const ConfigField& field) {
    const auto* base = static_cast<const std::byte*>(object) + field.offset;
    switch (field.kind) {
        case FieldKind::Distance:
        case FieldKind::Speed:
        case FieldKind::Scale: {
            fx stored = 0;
            std::memcpy(&stored, base, sizeof(stored));
            return fx_text(stored);
        }
        case FieldKind::Ticks:
        case FieldKind::Count:
        case FieldKind::Choice:
        case FieldKind::Flag: {
            std::int32_t stored = 0;
            std::memcpy(&stored, base, sizeof(stored));
            return static_cast<double>(stored);
        }
        case FieldKind::Degrees: {
            angle_t stored = 0;
            std::memcpy(&stored, base, sizeof(stored));
            return static_cast<double>(stored) * (360.0 / 65536.0);
        }
    }
    return 0.0;
}

// The readers only write values inside a field's range, but anything else
// can call this too, so each conversion saturates rather than leaving what a
// value past the stored type becomes up to the processor. Values in range
// convert exactly as they always have.
void config_write_field(void* object, const ConfigField& field, double value) {
    auto* base = static_cast<std::byte*>(object) + field.offset;
    switch (field.kind) {
        case FieldKind::Distance:
        case FieldKind::Speed:
        case FieldKind::Scale: {
            const fx stored = fx_from_double_saturating(value);
            std::memcpy(base, &stored, sizeof(stored));
            break;
        }
        case FieldKind::Ticks:
        case FieldKind::Count:
        case FieldKind::Choice:
        case FieldKind::Flag: {
            const double held = std::isnan(value) ? 0.0 : std::clamp(value, -2147483648.0, 2147483647.0);
            const auto stored = static_cast<std::int32_t>(std::llround(held));
            std::memcpy(base, &stored, sizeof(stored));
            break;
        }
        case FieldKind::Degrees: {
            // Turns enough to leave an int64 of steps behind fold into one first.
            const double turns = std::fabs(value) < 1e12 ? value : std::fmod(value, 360.0);
            const double held = std::isfinite(value) ? turns : 0.0;
            const auto wrapped = static_cast<std::int64_t>(std::llround(held * (65536.0 / 360.0)));
            const auto stored = static_cast<angle_t>(static_cast<std::uint64_t>(wrapped) & 0xFFFFu);
            std::memcpy(base, &stored, sizeof(stored));
            break;
        }
    }
}

int GameConfig::find_monster_kind(std::string_view name) const {
    return find_named(monster_kinds, std::min(monster_kind_count, kMaxMonsterKinds), name);
}

int GameConfig::find_ability(std::string_view name) const {
    return find_named(abilities, std::min(ability_count, kMaxAbilities), name);
}

int GameConfig::find_spawn_group(std::string_view name) const {
    return find_name(spawn_group_names, std::min(spawn_group_count, kMaxSpawnGroups), name);
}

std::uint64_t GameConfig::hash() const {
    // FNV-1a over the declared fields rather than over the raw struct bytes:
    // 16-bit angle fields leave padding behind, and uninitialized padding
    // would make the digest differ between two identical rulesets. Unused
    // geometry and stage slots are skipped for the same reason.
    Digest digest;
    digest.table(this, config_fields());
    digest.table(this, level_fields());
    for (const PlayerRules& rules : players) digest.table(&rules, player_fields());

    digest.i32(wall_count);
    for (int i = 0; i < wall_count && i < kMaxWalls; ++i) {
        digest.vec(walls[i].center);
        digest.vec(walls[i].half);
    }
    digest.i32(platform_count);
    for (int i = 0; i < platform_count && i < kMaxPlatforms; ++i) {
        digest.vec(platforms[i].center);
        digest.i32(platforms[i].half_width);
        digest.i32(platforms[i].vertical);
    }
    digest.i32(world_event_count);
    for (int i = 0; i < world_event_count && i < kMaxWorldEvents; ++i) {
        const WorldEvent& event = world_events[i];
        digest.i32(event.at);
        digest.i32(event.every);
        digest.i32(event.warn);
        digest.i32(event.action);
        digest.i32(event.target);
        digest.i32(event.value);
        digest.i32(event.amount);
        digest.vec(event.position);
        digest.vec(event.size);
        digest.i32(event.angle);
    }
    digest.i32(spawn_count);
    for (int i = 0; i < spawn_count && i < kMaxPlayers; ++i) digest.vec(spawns[i]);
    digest.i32(monster_spawn_count);
    for (int i = 0; i < monster_spawn_count && i < kMaxMonsterSpawns; ++i) {
        digest.vec(monster_spawns[i]);
        digest.i32(monster_spawn_groups[i]);
    }
    digest.i32(spawn_group_count);
    for (int i = 0; i < spawn_group_count && i < kMaxSpawnGroups; ++i) {
        digest.bytes(spawn_group_names[i], sizeof(spawn_group_names[i]));
    }

    digest.i32(ability_count);
    for (int i = 0; i < ability_count && i < kMaxAbilities; ++i) {
        digest.bytes(abilities[i].name, sizeof(abilities[i].name));
        digest.table(&abilities[i], ability_fields());
        digest.i32(abilities[i].summon_kind);
    }
    digest.i32(monster_kind_count);
    for (int i = 0; i < monster_kind_count && i < kMaxMonsterKinds; ++i) {
        const MonsterRules& kind = monster_kinds[i];
        digest.bytes(kind.name, sizeof(kind.name));
        digest.table(&kind, monster_fields());
        digest.i32(kind.ability_count);
        for (int slot = 0; slot < kind.ability_count && slot < kMaxMonsterAbilities; ++slot) {
            digest.i32(kind.abilities[slot]);
        }
    }
    digest.i32(stage_count);
    for (int i = 0; i < stage_count && i < kMaxStages; ++i) {
        const StageRules& stage = stages[i];
        digest.i32(stage.max_alive);
        digest.i32(stage.wave_count);
        for (int w = 0; w < stage.wave_count && w < kMaxStageWaves; ++w) {
            digest.i32(stage.waves[w].trigger);
            digest.i32(stage.waves[w].value);
        }
        digest.i32(stage.entry_count);
        for (int e = 0; e < stage.entry_count && e < kMaxStageEntries; ++e) {
            const StageEntry& entry = stage.entries[e];
            digest.i32(entry.kind);
            digest.i32(entry.count);
            digest.i32(entry.delay);
            digest.i32(entry.interval);
            digest.i32(entry.wave);
            digest.i32(entry.group);
            digest.i32(entry.per_player);
        }
    }
    return digest.value;
}

// ---------------------------------------------------------------------------
// Validation
// ---------------------------------------------------------------------------

namespace {

constexpr fx kFarthest = fx_from_double(detail::kMaxDistance);

// A name as stored, which a config built by hand may not have terminated.
std::string name_of(const char (&name)[kNameLength]) {
    return std::string(name, static_cast<std::size_t>(std::find(name, name + kNameLength, '\0') - name));
}

class Validator {
public:
    explicit Validator(std::vector<std::string>& problems) : problems_(problems) {}

    void fields(const void* object, const std::vector<ConfigField>& fields, const std::string& where) {
        for (const ConfigField& field : fields) {
            const Range range = range_of(field);
            const double value = config_read_field(object, field);
            if (within(range, value)) continue;
            report(where + field.name + " is " + format_number(value) + ", and should be " + describe(range));
        }
    }

    // How many of something are in use, which indexes a fixed array.
    bool count(std::int32_t used, int capacity, const std::string& owner, const char* what) {
        if (used >= 0 && used <= capacity) return true;
        report(owner + " has " + std::to_string(used) + " " + what + ", and room for at most " +
               std::to_string(capacity));
        return false;
    }

    void index(std::int32_t value, int low, std::int32_t end, const std::string& what) {
        if (value >= low && value < end) return;
        report(what + " is " + std::to_string(value) + ", which names nothing");
    }

    void whole(std::int32_t value, double high, const std::string& what) {
        if (value >= 0 && static_cast<double>(value) <= high) return;
        report(what + " is " + std::to_string(value) + ", and should be from 0 to " + format_number(high));
    }

    void point(const Vec2& at, const std::string& what) {
        if (at.x >= -kFarthest && at.x <= kFarthest && at.y >= -kFarthest && at.y <= kFarthest) return;
        report(what + " is at " + pair(at) + ", more than " + format_number(detail::kMaxDistance) +
               " from the middle");
    }

    // A half size of a wall or a ledge, or of what an event resizes one to.
    void size(fx half, const std::string& what) {
        if (half > 0 && half <= kFarthest) return;
        report(what + " is " + number(half) + ", and should be more than 0 and at most " +
               format_number(detail::kMaxDistance));
    }

    void speed(fx value, const std::string& what) {
        if (value >= 0 && value <= fx_from_double(detail::kMaxSpeed)) return;
        report(what + " is " + number(value) + ", and should be from 0 to " + format_number(detail::kMaxSpeed));
    }

private:
    void report(const std::string& problem) { problems_.push_back(problem); }

    std::vector<std::string>& problems_;
};

void validate_level(const GameConfig& config, Validator& check) {
    if (check.count(config.wall_count, kMaxWalls, "the level", "walls")) {
        for (int i = 0; i < config.wall_count; ++i) {
            const std::string wall = "wall " + std::to_string(i + 1);
            check.point(config.walls[i].center, wall);
            check.size(config.walls[i].half.x, wall + "'s half width");
            check.size(config.walls[i].half.y, wall + "'s half height");
        }
    }
    if (check.count(config.platform_count, kMaxPlatforms, "the level", "platforms")) {
        for (int i = 0; i < config.platform_count; ++i) {
            const std::string platform = "platform " + std::to_string(i + 1);
            check.point(config.platforms[i].center, platform);
            check.size(config.platforms[i].half_width, platform + "'s half length");
            check.index(config.platforms[i].vertical, 0, 2, platform + "'s vertical");
        }
    }
    if (check.count(config.spawn_count, kMaxPlayers, "the level", "player spawns")) {
        for (int i = 0; i < config.spawn_count; ++i) check.point(config.spawns[i], "spawn " + std::to_string(i + 1));
    }
    const bool groups = check.count(config.spawn_group_count, kMaxSpawnGroups, "the level", "spawn groups");
    if (check.count(config.monster_spawn_count, kMaxMonsterSpawns, "the level", "monster spawns")) {
        for (int i = 0; i < config.monster_spawn_count; ++i) {
            const std::string spawn = "monster spawn " + std::to_string(i + 1);
            check.point(config.monster_spawns[i], spawn);
            if (groups) check.index(config.monster_spawn_groups[i], -1, config.spawn_group_count, spawn + "'s group");
        }
    }
    if (!check.count(config.world_event_count, kMaxWorldEvents, "the level", "events")) return;
    for (int i = 0; i < config.world_event_count; ++i) {
        const WorldEvent& event = config.world_events[i];
        const std::string name = "event " + std::to_string(i + 1);
        check.whole(event.at, detail::kMaxTicks, name + "'s at");
        check.whole(event.every, detail::kMaxTicks, name + "'s every");
        check.whole(event.warn, detail::kMaxTicks, name + "'s warn");
        switch (event.action) {
            case kWorldGravity:
            case kWorldTurnGravity: break;
            case kWorldPlayerGravity:
            case kWorldArrowGravity: check.speed(event.amount, name + "'s gravity"); break;
            case kWorldWrapX:
            case kWorldWrapY: check.index(event.value, 0, 3, name + "'s wrap"); break;
            case kWorldMoveWall:
                check.index(event.target, 0, config.wall_count, name + "'s wall");
                check.point(event.position, name + "'s wall");
                if (event.size != Vec2()) {
                    check.size(event.size.x, name + "'s half width");
                    check.size(event.size.y, name + "'s half height");
                }
                break;
            case kWorldMovePlatform:
                check.index(event.target, 0, config.platform_count, name + "'s platform");
                check.point(event.position, name + "'s platform");
                if (event.size.x != 0) check.size(event.size.x, name + "'s half length");
                break;
            default: check.index(event.action, 0, kWorldActionCount, name + "'s action"); break;
        }
    }
}

void validate_stages(const GameConfig& config, Validator& check) {
    if (!check.count(config.stage_count, kMaxStages, "the ruleset", "stages")) return;
    for (int i = 0; i < config.stage_count; ++i) {
        const StageRules& stage = config.stages[i];
        const std::string name = "stage " + std::to_string(i + 1);
        check.whole(stage.max_alive, detail::kMaxCount, name + "'s max_alive");
        if (stage.wave_count < 1 || stage.wave_count > kMaxStageWaves) {
            check.index(stage.wave_count, 1, kMaxStageWaves + 1, name + "'s wave count");
            continue;
        }
        for (int w = 0; w < stage.wave_count; ++w) {
            const std::string wave = name + " wave " + std::to_string(w + 1);
            check.index(stage.waves[w].trigger, 0, kWaveRemaining + 1, wave + "'s trigger");
            check.whole(stage.waves[w].value, detail::kMaxTicks, wave + "'s ticks or alive");
        }
        if (!check.count(stage.entry_count, kMaxStageEntries, name, "spawns")) continue;
        for (int e = 0; e < stage.entry_count; ++e) {
            const StageEntry& entry = stage.entries[e];
            const std::string spawn = name + " spawn " + std::to_string(e + 1);
            check.index(entry.kind, 0, config.monster_kind_count, spawn + "'s monster");
            check.whole(entry.count, detail::kMaxCount, spawn + "'s count");
            check.whole(entry.per_player, detail::kMaxCount, spawn + "'s per_player");
            check.whole(entry.delay, detail::kMaxTicks, spawn + "'s delay");
            check.whole(entry.interval, detail::kMaxTicks, spawn + "'s interval");
            check.index(entry.wave, 0, stage.wave_count, spawn + "'s wave");
            check.index(entry.group, -1, config.spawn_group_count, spawn + "'s group");
        }
    }
}

}  // namespace

bool validate_config(const GameConfig& config, std::vector<std::string>& problems) {
    const std::size_t before = problems.size();
    Validator check(problems);
    check.fields(&config, config_fields(), "");
    check.fields(&config, level_fields(), "");
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        check.fields(&config.players[seat], player_fields(), "seat " + std::to_string(seat + 1) + ": ");
    }
    validate_level(config, check);
    const bool kinds = check.count(config.monster_kind_count, kMaxMonsterKinds, "the ruleset", "monster kinds");
    if (check.count(config.ability_count, kMaxAbilities, "the ruleset", "abilities")) {
        for (int i = 0; i < config.ability_count; ++i) {
            const AbilityRules& ability = config.abilities[i];
            const std::string name = "ability '" + name_of(ability.name) + "'";
            check.fields(&ability, ability_fields(), name + ": ");
            if (kinds) check.index(ability.summon_kind, -1, config.monster_kind_count, name + "'s summon");
        }
    }
    if (kinds) {
        for (int i = 0; i < config.monster_kind_count; ++i) {
            const MonsterRules& kind = config.monster_kinds[i];
            const std::string name = "monster '" + name_of(kind.name) + "'";
            check.fields(&kind, monster_fields(), name + ": ");
            if (!check.count(kind.ability_count, kMaxMonsterAbilities, name, "abilities")) continue;
            for (int slot = 0; slot < kind.ability_count; ++slot) {
                const std::string ability = name + "'s ability " + std::to_string(slot + 1);
                check.index(kind.abilities[slot], 0, config.ability_count, ability);
            }
        }
    }
    validate_stages(config, check);
    return problems.size() == before;
}

ConfigParseResult config_apply_text(const std::string& text, GameConfig& config, const std::string& base_directory,
                                    ConfigSource source) {
    ConfigParseResult result;
    RulesetReader reader(config, result, source);
    try {
        reader.read_text(text, base_directory);
        reader.finish();
    } catch (const std::exception& failure) {
        reader.failed(failure);
    }
    return result;
}

bool config_load_file(const std::string& path, GameConfig& config, ConfigParseResult& result) {
    result = ConfigParseResult{};
    RulesetReader reader(config, result);
    try {
        const bool read = reader.read_file(path, "");
        reader.finish();
        return read;
    } catch (const std::exception& failure) {
        reader.failed(failure);
        return true;
    }
}

std::string config_to_text(const GameConfig& config) {
    std::ostringstream out;
    out << "# Keyumi ruleset. Distances are world units, speeds units per second,\n"
        << "# durations ticks at " << kTickRate << " Hz, angles degrees. Every key is optional;\n"
        << "# one left out keeps its default.\n"
        << "\n[match]\n";
    write_fields(out, &config, config_fields(), true);

    // Seat 1 is written as the template every seat starts from; the other
    // seats only record where they differ from it.
    const PlayerRules& base = config.players[0];
    out << "\n# ---- Players ----------------------------------------------------------\n"
        << "# These set every seat. A [player.N] table overrides one seat.\n"
        << "\n[players]\n";
    write_fields(out, &base, player_fields(), true);
    for (int seat = 1; seat < kMaxPlayers; ++seat) {
        bool opened = false;
        for (const ConfigField& field : player_fields()) {
            if (same_bytes(&base, &config.players[seat], field)) continue;
            if (!opened) {
                out << "\n[player." << seat + 1 << "]\n";
                opened = true;
            }
            out << field.name << " = " << format_field(&config.players[seat], field) << "\n";
        }
    }

    write_level(out, config);

    for (int i = 0; i < std::min(config.ability_count, kMaxAbilities); ++i) {
        const AbilityRules& ability = config.abilities[i];
        out << "\n[ability." << key(ability.name) << "]\n";
        write_fields(out, &ability, ability_fields(), false);
        if (ability.summon_kind >= 0 && ability.summon_kind < config.monster_kind_count) {
            out << "summon = " << quoted(config.monster_kinds[ability.summon_kind].name) << "\n";
        }
    }

    for (int i = 0; i < std::min(config.monster_kind_count, kMaxMonsterKinds); ++i) {
        const MonsterRules& kind = config.monster_kinds[i];
        out << "\n[monster." << key(kind.name) << "]\n";
        write_fields(out, &kind, monster_fields(), false);
        out << "abilities = [";
        for (int slot = 0; slot < std::min(kind.ability_count, kMaxMonsterAbilities); ++slot) {
            out << (slot == 0 ? "" : ", ") << quoted(config.abilities[kind.abilities[slot]].name);
        }
        out << "]\n";
    }

    write_stages(out, config);
    return out.str();
}

}  // namespace keyumi
