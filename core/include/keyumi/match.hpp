// A whole match as a deterministic function of the players' inputs.
//
// GameState is one round. A Match wraps it with everything around the round:
// the countdown before it, the pause after it, the score, and the best-of
// rule that decides when the match is over. All of it advances in ticks and
// none of it reads a clock, so a match can be snapshotted, rolled back, and
// replayed the same way a round can, which is what netplay needs: every peer
// has to agree not only on the fight but on when each round starts.
//
// Match is trivially copyable for the same reason GameState is.

#pragma once

#include <cstdint>
#include <type_traits>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"

namespace keyumi {

// How a match is run around its rounds. Durations are ticks.
struct MatchRules {
    // Rounds to win a PvP match is best_of / 2 + 1. PvM is always one run.
    std::int32_t best_of = 3;
    // Short beats either side of a round: the final blow's slow-motion plays
    // inside the second one, and the next round counts in without a key.
    std::int32_t countdown_ticks = 60;    // 1 s before each round
    std::int32_t round_over_ticks = 60;   // 1 s after each round
};

enum class MatchStage : std::uint8_t {
    Countdown = 0,  // the round is set up; nobody moves
    Fighting = 1,   // the round is being played
    RoundOver = 2,  // the round has a result; the next one is coming
    Over = 3,       // the match is decided
};

struct Match {
    GameState game;
    std::uint64_t seed = 0;  // the match's seed; each round derives its own
    std::uint32_t tick = 0;  // ticks since the match began, every stage counted
    std::int32_t round = 0;  // rounds started, so the current round is round - 1
    std::int32_t rounds_played = 0;
    std::int32_t wins[kMaxPlayers] = {};  // by team
    std::int32_t round_winner = -1;       // the last round's winning team
    std::int32_t timer = 0;               // ticks left in a countdown or round over
    // PvM under stage_retry: how many times everyone has fallen, and the
    // stage the next round starts on, -1 when this round is not a retry.
    std::int32_t retries = 0;
    std::int32_t retry_stage = -1;
    MatchStage stage = MatchStage::Countdown;
    std::uint8_t padding[3] = {};

    [[nodiscard]] bool over() const { return stage == MatchStage::Over; }
    [[nodiscard]] bool fighting() const { return stage == MatchStage::Fighting; }
};

static_assert(std::is_trivially_copyable_v<Match>, "snapshots are taken with memcpy");
// Every byte a field, as in GameState.
static_assert(std::has_unique_object_representations_v<Match>);

// Rounds a team needs, and the most rounds played before the match is called
// even if nobody got there (draws award nobody).
[[nodiscard]] int match_rounds_to_win(const GameConfig& config, const MatchRules& rules);
[[nodiscard]] int match_round_limit(const GameConfig& config, const MatchRules& rules);

// The seed round `round` (from 0) is played with: the match's seed mixed
// with the round, so no two rounds' draws are related.
[[nodiscard]] std::uint64_t match_round_seed(std::uint64_t match_seed, int round);

// Sets up the first round's countdown.
void match_start(Match& match, const GameConfig& config, const MatchRules& rules, std::uint64_t seed);

// Advances the match one tick. While fighting, the round is simulated with
// `inputs` (kMaxPlayers of them) and the built-in brains think for the
// monsters; in every other stage the inputs are ignored. Returns true on the
// tick a new round is set up, so a host can reset whatever it keeps per round,
// such as a bot's memory.
bool match_tick(Match& match, const GameConfig& config, const MatchRules& rules, const PlayerInput* inputs);

// Order-sensitive digest of the match, round included, for desync checks.
[[nodiscard]] std::uint64_t match_hash(const Match& match);

}  // namespace keyumi
