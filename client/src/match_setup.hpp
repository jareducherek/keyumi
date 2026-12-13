// What the menu lets you choose about a versus match beyond its mode: the
// arena, how many play, and a variant of the rules.
//
// A mode file names one map and one seat count; the menu can swap in any
// arena tagged for versus play and any count its spawns allow, and lay one
// variant over the rules. Each is a ruleset option the mode files could set
// themselves, so a match set up here records and replays like any other,
// and the host's whole config is what an online lobby plays.

#pragma once

#include <string>
#include <vector>

#include "keyumi/config.hpp"

namespace keyumi::client {

struct ArenaChoice {
    std::string title;
    std::string path;
    std::string stem;
    std::string theme;
    int max_players = 2;  // the fewer of its spawns and what the map claims
    bool trial = false;   // a trial's map, for Trials only
};

// Maps in `directory` tagged duel, lobby, or teams and not for monsters,
// and the maps tagged trials.
std::vector<ArenaChoice> find_arenas(const std::string& directory);

enum class Variant : int {
    Standard = 0,
    NoSwords,
    SwordsOnly,
    Shields,
    BombArrows,
    RicochetArrows,
    Wings,
    NoChests,
    Count,
};

const char* variant_title(Variant variant);
const char* variant_detail(Variant variant);

struct MatchSetup {
    int arena = -1;    // index into the arenas, -1 for the mode's own map
    int players = 0;   // 0 for the mode's own count
    Variant variant = Variant::Standard;
    int goal = 0;      // rounds to win, or kills in headhunters; 0 for the mode's own
};

// The goal's range: rounds 1 to 10, kills 3 to 20.
int goal_min(const GameConfig& config);
int goal_max(const GameConfig& config);
// The goal in force: the setup's, or the mode's, or the host's best-of of 3.
int goal_of(const GameConfig& config);

// True for rules the setup applies to: versus, with seats not tied to teams
// for the player count.
bool setup_applies(const GameConfig& config);
bool players_adjustable(const GameConfig& config);
// Against monsters, whether the party can be smaller than the mode's own
// (rules as the mode file loads them); rivals keep their seats.
bool party_adjustable(const GameConfig& config);
// Trials: one stage of nothing but targets, whose arena is any trial map.
bool is_trial(const GameConfig& config);
// Whether `arena` is one a mode with these rules can be played on.
bool arena_fits(const GameConfig& config, const ArenaChoice& arena);

// The most players `config` can seat on the arena the setup picks.
int setup_max_players(const GameConfig& config, const MatchSetup& setup, const std::vector<ArenaChoice>& arenas);

// Lays the setup over rules freshly loaded from a mode. Returns a problem
// loading the arena, or empty.
std::string apply_setup(GameConfig& config, const MatchSetup& setup, const std::vector<ArenaChoice>& arenas);

}  // namespace keyumi::client
