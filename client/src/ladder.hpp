// The difficulty ladder: named opponents at measured Elo ratings.
//
// bots/ladder.txt is written by python -m keyumi.training.build_ladder. Each
// [tier] section names one opponent, which is either the scripted bot at a
// given skill or an exported policy, and records the ruleset it was rated
// under. A tier rated under different rules is still playable but marked
// stale, since its rating no longer means what it says.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/policy.hpp"

namespace keyumi::client {

struct LadderTier {
    std::string name;
    double elo = 0.0;
    bool scripted = true;      // otherwise an exported policy
    double skill = 0.75;       // scripted only
    std::string path;          // policy only, resolved against the ladder file
    // Policy only: one trained for lobbies, played instead in a versus match
    // of three or more, since a duel's policy does not carry over; and one
    // trained with a teammate, for team matches; and one trained as a
    // partner against monsters. Empty plays `path`, or against monsters the
    // scripted bot at full skill.
    std::string lobby_path;
    std::string team_path;
    std::string monsters_path;
    // Policy only: one trained alone against monsters (the solo lab's), for a
    // party of one. Empty plays as the monsters policy would.
    std::string solo_path;
    double temperature = 0.0;  // policy only; zero plays greedily
    std::uint64_t ruleset_hash = 0;

    // Whether its policies load, and why not, from load_ladder.
    bool playable = true;
    std::string problem;
    // Filled in by check_ladder.
    bool stale = false;
};

struct Ladder {
    std::string source;
    std::vector<LadderTier> tiers;  // weakest first
};

// Looks for `requested`, then bots/ladder.txt beside the working directory,
// then in the source tree. Returns an empty string when none exists.
std::string resolve_ladder_path(const std::string& requested);

// Reads the ladder and marks tiers whose policy will not load as unplayable.
bool load_ladder(const std::string& path, Ladder& ladder, std::string& error);

// Marks tiers rated under a different ruleset as stale. Rerun after the
// ruleset is reloaded; it reads no files, so it costs nothing to.
void check_ladder(Ladder& ladder, const GameConfig& config);

// Case-insensitive.
const LadderTier* find_tier(const Ladder& ladder, const std::string& name);

// Which of a tier's policies a match wants. Against monsters a trained tier
// without a monsters policy plays as the scripted bot at full skill, since a
// duel's policy is a poor partner. Solo is against monsters with a party of
// one: the solo policy, or as Monsters without one.
enum class TierTable : std::uint8_t { Duel, Lobby, Teams, Monsters, Solo };

std::unique_ptr<IPolicy> make_tier_policy(const LadderTier& tier, std::string& error,
                                          TierTable table = TierTable::Duel);

}  // namespace keyumi::client
