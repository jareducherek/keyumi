// Reading, writing, and checking rulesets.
//
// config.hpp is the ruleset the simulation reads; this is everything that
// turns one into text and back: the field tables the X-macros expand into,
// the TOML reader with its includes and maps, the writer, and the range
// checks. It needs strings and containers, which the tick's files have no use
// for, so it lives apart and only what loads, saves, or edits a ruleset
// includes it.

#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "keyumi/config.hpp"

namespace keyumi {

// ---------------------------------------------------------------------------
// Parse tables
// ---------------------------------------------------------------------------

struct ConfigField {
    const char* name;
    FieldKind kind;
    std::size_t offset;  // within the struct the table describes
    const char* doc;
    // Null-terminated option names for Choice fields, otherwise null.
    const char* const* choices;
};

// Match fields, offsets into GameConfig.
const std::vector<ConfigField>& config_fields();
// Level fields, offsets into GameConfig. Maps set these.
const std::vector<ConfigField>& level_fields();
// Player fields, offsets into PlayerRules.
const std::vector<ConfigField>& player_fields();
// Monster fields, offsets into MonsterRules.
const std::vector<ConfigField>& monster_fields();
// Ability fields, offsets into AbilityRules.
const std::vector<ConfigField>& ability_fields();

// Reads and writes one field in its authoring units: world units, units per
// second, ticks, degrees, or a choice's index.
double config_read_field(const void* object, const ConfigField& field);
void config_write_field(void* object, const ConfigField& field, double value);

struct ConfigParseResult {
    bool ok = true;
    std::vector<std::string> errors;
    // From the [ruleset] table of the file that was loaded, not its includes.
    std::string name;
    std::string description;
    // False for a mode kept for tests, training, or the command line rather
    // than for the menu's list.
    bool listed = true;
};

// Ruleset files are TOML: config/ruleset.toml, config/monsters.toml, and the
// modes in config/modes. A file holds, all optional:
//
//   include = ["../ruleset.toml"]   files applied first, in order
//   map = "pillars"                 the level, from config/maps
//   [ruleset]                       name, description, and listed, for menus
//   [match]                         KEYUMI_CONFIG_FIELDS
//   [players]                       KEYUMI_PLAYER_FIELDS, for every seat
//   [player.2]                      one seat, applied after everything else
//   [ability.NAME]                  KEYUMI_ABILITY_FIELDS, plus summon = "KIND"
//   [monster.NAME]                  KEYUMI_MONSTER_FIELDS, plus abilities = [...]
//   [[stages]]                      max_alive, and [[stages.waves]] of spawns
//   [level]                         a whole level inline, in a map's schema
//
// [level] is what config_to_text writes, so a replay carries its level; a
// shipped file names a map instead. Unknown keys and bad values are collected
// rather than thrown, each with its file and line, and the valid parts still
// apply, so a typo during live tuning reports itself instead of taking the
// client down. A value outside the range the simulation is built for (see
// validate_config) is a bad value like any other. Includes resolve against
// `base_directory`.
//
// Rules from this machine's files may name other files: includes, a map, a
// map's base. Rules that came from somewhere else, another machine in a lobby
// or a replay someone shared, are Untrusted: anything naming a file is an
// error, and reading them never touches the filesystem. config_to_text writes
// the level out inline, so its output reads the same either way.
enum class ConfigSource : std::uint8_t { Local, Untrusted };

ConfigParseResult config_apply_text(const std::string& text, GameConfig& config,
                                    const std::string& base_directory = ".",
                                    ConfigSource source = ConfigSource::Local);

// Rules from another machine or a replay, which have no directory to resolve
// against.
inline ConfigParseResult config_apply_text(const std::string& text, GameConfig& config, ConfigSource source) {
    return config_apply_text(text, config, ".", source);
}

// Returns false if the file cannot be read; problems land in `result`.
// Includes and maps resolve relative to the file that names them.
bool config_load_file(const std::string& path, GameConfig& config, ConfigParseResult& result);

// Writes the whole ruleset, its level included, as TOML that
// config_apply_text reads back to the same hash.
std::string config_to_text(const GameConfig& config);

// Checks every value in `config` against the widest range the simulation is
// built for: counts that size a loop or fill a fixed pool, an arena neither
// vanishing nor too wide for Q16.16 distances, walls and ledges of real size,
// stage spawns that name what exists. Each value outside its range adds a
// line to `problems`; returns true when there were none. The readers check
// each value as they read it and run this once they are done, so there it
// only finds something when a config was edited by hand before it was read
// into.
bool validate_config(const GameConfig& config, std::vector<std::string>& problems);

}  // namespace keyumi
