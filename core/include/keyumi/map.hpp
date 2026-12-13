// Map files: one level per TOML file in config/maps.
//
// A ruleset says how a match plays; a map says where it happens. A map holds
// the whole level and nothing else: the arena's size and which edges wrap,
// gravity, walls, one-way platforms, player and monster spawn points, and the
// world events that change the level mid-round. A ruleset picks one with
// `map = NAME`, which replaces whatever level it had at that point, the same
// way an include applies at the line that names it, so later lines can still
// adjust it.
//
// A map can build on another, named by `base` under [map]: the base's level
// comes first, then the map's own values override it and its lists add to it.
//
// Every value is named, walls and platforms can carry ids that world events
// refer to, and a [map] table describes the map for whoever is browsing a
// library of them: a title, tags, how many players it suits, and which
// symmetries it claims, which the tests check. Units are the ruleset's:
// world units, units per second, ticks, and degrees.
//
// A replay carries its level expanded into ruleset text, so it never needs
// the map file it came from.
//
//   [map]
//   name = "Flip Arena"
//   tags = ["platforming", "gravity"]
//   players = [2, 2]
//   symmetry = ["mirror_x", "mirror_y"]
//   theme = "ice"             how the client draws it; see assets/themes.toml
//
//   [arena]
//   half_width = 16
//   half_height = 9
//   wrap = { x = true, y = false }
//
//   [gravity]
//   player = 32
//   arrow = 8
//
//   [[walls]]
//   id = "floor_bump"
//   center = [0, -7.5]
//   half = [0.6, 1.5]
//
//   [[platforms]]
//   center = [-8, -5.5]
//   half_length = 3
//
//   [[spawns]]
//   at = [-12, -8.5]
//
//   [[events]]
//   at = 720
//   every = 720
//   warn = 90
//   turn_gravity = 180
//
// The full schema is in architecture.md, section 4.

#pragma once

#include <string>
#include <vector>

#include "keyumi/config.hpp"

namespace keyumi {

// What a map says about itself. None of it affects play.
struct MapInfo {
    std::string name;
    std::string description;
    std::vector<std::string> tags;
    // How the client draws it: a palette and tiles from assets/themes.toml.
    // Empty for the standard look.
    std::string theme;
    int min_players = 1;
    int max_players = kMaxPlayers;
    // Claimed symmetries: left-right, top-bottom, a half turn, a quarter turn.
    bool mirror_x = false;
    bool mirror_y = false;
    bool rotate_180 = false;
    bool rotate_90 = false;
};

// The file `map = NAME` refers to, from the directory of the file naming it.
// A bare name is NAME.toml in a maps directory beside that file or beside its
// parent, so a mode in config/modes and the base ruleset in config both find
// config/maps. Anything with a slash or a .toml extension is a path.
std::string map_resolve(const std::string& name, const std::string& base_directory);

// Replaces `config`'s level with the map at `path`. Problems are appended to
// `errors`, each naming the file and line, and whatever is valid still
// applies. Returns false if the file could not be read or parsed at all.
bool map_load_file(const std::string& path, GameConfig& config, MapInfo* info, std::vector<std::string>& errors);

}  // namespace keyumi
