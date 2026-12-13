#include "keyumi/match.hpp"

#include <algorithm>
#include <cstring>

#include "keyumi/simulation.hpp"

namespace keyumi {
namespace {

void begin_round(Match& match, const GameConfig& config, const MatchRules& rules) {
    game_state_reset(match.game, config, match_round_seed(match.seed, match.round));
    // A retry starts on the stage everyone fell on, with everyone back.
    if (match.retry_stage > 0 && match.retry_stage < config.stage_count) match.game.stage.index = match.retry_stage;
    match.retry_stage = -1;
    ++match.round;
    match.stage = MatchStage::Countdown;
    match.timer = rules.countdown_ticks;
    match.round_winner = -1;
}

bool decided(const Match& match, const GameConfig& config, const MatchRules& rules) {
    const int needed = match_rounds_to_win(config, rules);
    for (const std::int32_t won : match.wins) {
        if (won >= needed) return true;
    }
    return match.rounds_played >= match_round_limit(config, rules);
}

}  // namespace

int match_rounds_to_win(const GameConfig& config, const MatchRules& rules) {
    if (config.pvm()) return 1;
    return config.rounds_to_win > 0 ? config.rounds_to_win : rules.best_of / 2 + 1;
}

// Enough rounds for every team to fall one short and one more to settle
// it, and two to spare for draws.
int match_round_limit(const GameConfig& config, const MatchRules& rules) {
    if (config.pvm()) return 1;
    bool present[kMaxPlayers] = {};
    int teams = 0;
    for (int seat = 0; seat < config.active_players(); ++seat) {
        const int team = config.team_of_player(seat);
        if (!present[team]) ++teams;
        present[team] = true;
    }
    return (match_rounds_to_win(config, rules) - 1) * std::max(teams, 2) + 3;
}

// Output round + 1 of splitmix64 seeded with the match's seed. The round's
// Rng takes its seed as its state, and xorshift64* started from two states
// a step apart draws alike for a while: with the seed plus the round handed
// over as it was, two rounds in a row opened on the same spawn shuffle or
// chest roll noticeably more often than chance. Mixed, each round's draws
// are unrelated to the last's. A replay stores every round's seed, so the
// ones recorded before this still play back.
std::uint64_t match_round_seed(std::uint64_t match_seed, int round) {
    std::uint64_t mixed = match_seed + (static_cast<std::uint64_t>(round) + 1) * 0x9e3779b97f4a7c15ULL;
    mixed = (mixed ^ (mixed >> 30)) * 0xbf58476d1ce4e5b9ULL;
    mixed = (mixed ^ (mixed >> 27)) * 0x94d049bb133111ebULL;
    return mixed ^ (mixed >> 31);
}

void match_start(Match& match, const GameConfig& config, const MatchRules& rules, std::uint64_t seed) {
    // Zeroed first, padding fields and all, so a snapshot compares equal.
    std::memset(&match, 0, sizeof(match));
    match.seed = seed;
    match.round_winner = -1;
    match.retry_stage = -1;
    begin_round(match, config, rules);
}

bool match_tick(Match& match, const GameConfig& config, const MatchRules& rules, const PlayerInput* inputs) {
    ++match.tick;
    switch (match.stage) {
        case MatchStage::Countdown:
            if (--match.timer <= 0) match.stage = MatchStage::Fighting;
            return false;

        case MatchStage::Fighting:
            simulate_tick(match.game, config, inputs);
            if (match.game.finished() && config.pvm() && match.game.winner == kTeamMonsters &&
                config.stage_retry != kRetryNone) {
                // Everyone fell: a beat, then again, from the stage or the top.
                match.round_winner = match.game.winner;
                ++match.retries;
                match.retry_stage = config.stage_retry == kRetryStage ? match.game.stage.index : 0;
                match.stage = MatchStage::RoundOver;
                // Half a round's pause, so with the count-in it is back in
                // play inside two seconds.
                match.timer = std::max(rules.round_over_ticks / 2, 1);
            } else if (match.game.finished()) {
                match.round_winner = match.game.winner;
                if (match.game.winner >= 0 && match.game.winner < kMaxPlayers) ++match.wins[match.game.winner];
                ++match.rounds_played;
                match.stage = MatchStage::RoundOver;
                match.timer = rules.round_over_ticks;
            }
            return false;

        case MatchStage::RoundOver:
            if (--match.timer > 0) return false;
            if (decided(match, config, rules)) {
                match.stage = MatchStage::Over;
                return false;
            }
            begin_round(match, config, rules);
            return true;

        case MatchStage::Over: return false;
    }
    return false;
}

std::uint64_t match_hash(const Match& match) {
    std::uint64_t digest = match.game.hash();
    const auto mix = [&](std::uint64_t value) {
        digest ^= value + 0x9e3779b97f4a7c15ULL + (digest << 6) + (digest >> 2);
    };
    mix(match.seed);
    mix(match.tick);
    mix(static_cast<std::uint32_t>(match.round));
    mix(static_cast<std::uint32_t>(match.rounds_played));
    for (const std::int32_t won : match.wins) mix(static_cast<std::uint32_t>(won));
    mix(static_cast<std::uint32_t>(match.round_winner));
    mix(static_cast<std::uint32_t>(match.timer));
    mix(static_cast<std::uint32_t>(match.retries));
    mix(static_cast<std::uint32_t>(match.retry_stage));
    mix(static_cast<std::uint32_t>(match.stage));
    return digest;
}

}  // namespace keyumi
