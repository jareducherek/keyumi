// Checks a level for mistakes the map reader cannot see: walls inside other
// walls, ledges buried in walls, spawns and monster entrances in walls or
// outside the arena, and spawns a player cannot get from one to another.
//
// Reachability is tested with the rules the level is played under, so a mode
// is checked with its own jump and dash, and a bare map with the standard
// ruleset's. Top-down, it is a flood fill of where the body fits. Under
// gravity it runs the real movement code: from each place a player can stand,
// it tries walking, jumping (with and without the air jump), dashing (along
// the ground, and up or up and across out of a jump as the second jump), and
// dropping through ledges, and records where each lands. World events are
// left out; the level is checked as a round starts.

#pragma once

#include <string>
#include <vector>

#include "keyumi/config.hpp"

namespace keyumi {

// Problems found, each one sentence; empty when the level is sound. `seats`
// is how many player spawns to check when the level lists none and spawns
// fall on the default circle.
std::vector<std::string> check_level(const GameConfig& config, int seats);

}  // namespace keyumi
