// Replays.
//
// A match is reproducible from three things: the ruleset, each round's seed,
// and the players' inputs, frame by frame. A replay is exactly that, plus
// each round's final state hash so playback can tell when it has drifted
// from what was recorded.
//
// Monster inputs are not stored. The built-in scripted brains are a pure
// function of the state, so playback recomputes them; a match played with a
// host-supplied brain would need its monster inputs recorded too, which is
// what the format's version is for.
//
// The ruleset travels as TOML text, written by config_to_text with its level
// written out, which reads back to the identical config. A replay therefore
// plays without the mode or map file it was recorded under, and the stored
// hash confirms nothing changed.
//
// The ruleset is most of a short replay (15.6 KB of a trial's 18.6 before
// format 5), so a replay can name it by its hash instead and keep the text
// once, in rules/<hash>.toml beside it; one written to be passed around
// keeps the text inline. Inputs mostly repeat from tick to tick, so each
// player's are stored as runs.
//
// File layout, little-endian:
//
//   magic          4 bytes   "KRPL"
//   version        uint32    5 (4 stored inputs raw, 3 had no stage per
//                            round, 2 no game version; 1 carried the old
//                            line-based ruleset text)
//   game_version   uint32 size, then that many bytes: the build that recorded it
//   ruleset_hash   uint64
//   players        uint32
//   rules          uint8: 0 inline, then uint32 size and that many bytes of
//                  ruleset text; 1 shared, in rules/<hash>.toml beside the file
//   round_count    uint32
//   per round:     seed uint64, stage uint32, ticks uint32, final_hash uint64,
//                  winner int32, then for each player its inputs as runs until
//                  they add up to ticks: a run's length as a LEB128 varint,
//                  then the input, 5 bytes: move_x int8, move_y int8,
//                  buttons uint8, aim uint16

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"

namespace keyumi {

struct ReplayRound {
    std::uint64_t seed = 0;
    // The PvM stage it starts on: 0, except for a retry under stage_retry.
    std::int32_t stage = 0;
    // `players` inputs per tick, tick after tick.
    std::vector<PlayerInput> inputs;
    std::uint64_t final_hash = 0;
    std::int32_t winner = -1;
};

struct Replay {
    std::string game_version;  // the build that recorded it; empty before format 3
    std::string ruleset;
    std::uint64_t ruleset_hash = 0;
    std::int32_t players = 0;
    std::vector<ReplayRound> rounds;

    [[nodiscard]] int ticks(int round) const {
        return players > 0 ? static_cast<int>(rounds[static_cast<std::size_t>(round)].inputs.size()) / players : 0;
    }
    [[nodiscard]] const PlayerInput* inputs(int round, int tick) const {
        return rounds[static_cast<std::size_t>(round)].inputs.data() +
               static_cast<std::size_t>(tick) * static_cast<std::size_t>(players);
    }
};

// Builds a replay as a match is played: begin once with the ruleset, then
// for each round start it with its seed, record every tick's inputs, and
// finish it with the state it ended in.
class ReplayRecorder {
public:
    void begin(const GameConfig& config);
    // The same with the ruleset's text and hash made beforehand. Making them
    // costs more than the rest of a match reset, so a batch recording many
    // matches of one ruleset makes them once.
    void begin(const GameConfig& config, std::string ruleset, std::uint64_t ruleset_hash);
    void start_round(std::uint64_t seed, std::int32_t stage = 0);
    void record(const PlayerInput* inputs);
    void finish_round(const GameState& state);

    [[nodiscard]] const Replay& replay() const { return replay_; }
    // Hands the replay over rather than copying it, and leaves the recorder
    // empty until the next begin.
    [[nodiscard]] Replay take();
    [[nodiscard]] bool empty() const;

private:
    Replay replay_;
    bool round_open_ = false;
    std::uint64_t ticks_ = 0;  // recorded so far, over every round
};

// Inline keeps the ruleset in the file, so it plays wherever it is copied;
// Shared keeps it once beside the file, for a folder of many.
enum class ReplayRules : std::uint8_t { Inline, Shared };
bool save_replay(const std::string& path, const Replay& replay, std::string& error,
                 ReplayRules rules = ReplayRules::Inline);
bool load_replay(const std::string& path, Replay& replay, std::string& error);
// Where a replay at `path` keeps a shared ruleset: rules/<hash>.toml beside it.
std::string replay_rules_path(const std::string& path, std::uint64_t hash);

// The ruleset a replay was recorded under. Fails if the text no longer parses
// to the recorded hash, which means the build's config layout changed.
bool replay_config(const Replay& replay, GameConfig& config, std::string& error);

// Puts `state` where round `round` stood after `tick` ticks, by simulating
// from the round's start. Ticks past the end stop at the end.
void replay_seek(const Replay& replay, const GameConfig& config, int round, int tick, GameState& state);

// Advances `state` by the replay's tick `tick` of round `round`.
void replay_step(const Replay& replay, const GameConfig& config, int round, int tick, GameState& state);

// Re-simulates every round and checks it ends on the recorded hash. Returns
// false and names the first round that does not.
bool verify_replay(const Replay& replay, std::string& error, int* failed_round = nullptr);

// Whether every input is one a controller could give: each move axis -1, 0,
// or 1, and only the game's buttons. The game plays anything, but a run
// claimed for a board with other inputs came from a modified client.
bool replay_inputs_are_plain(const Replay& replay, std::string& error);

// What a replay shows a run came to, re-simulated: the rules it was played
// under, how long its last round took and every round together (a mission
// retried counts them all), and whether the first seat's side won. This is
// what a score is checked against before a board takes it: a time a replay
// does not reach is not a time.
struct ReplayOutcome {
    std::uint64_t rules = 0;
    int ticks = 0;
    int all_ticks = 0;
    bool cleared = false;
};
// False, and why, when the replay does not verify.
bool replay_outcome(const Replay& replay, ReplayOutcome& outcome, std::string& error);

}  // namespace keyumi
