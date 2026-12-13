// Rollback: playing a match before every player's input has arrived.
//
// Each peer simulates every frame as soon as its own inputs for it are in,
// predicting the inputs it has not heard yet as whatever that player was last
// known to be doing. When the real input for a past frame arrives and differs
// from the prediction, the session rewinds to that frame, from a saved
// snapshot, and simulates forward again with what it now knows. Because the
// simulation is deterministic, every peer ends up on the same state for every
// frame whose inputs are all known (a confirmed frame), however late those
// inputs arrived.
//
// Local inputs are delayed by a few frames before they are used, which gives
// remote inputs that long to arrive before anyone has to predict them. A
// session never predicts more than `max_prediction` frames past the last
// confirmed one; past that it stalls until inputs arrive.
//
// The session knows nothing about networks. Feeding it remote inputs, from a
// socket or a fake one, is netplay.hpp's job. All peers must use the same
// ruleset, rules, seed, and input delay.
//
// A session keeps its own copy of the ruleset, so the config it was made from
// can go away or change without the match noticing. Changing the rules of a
// running match is set_config's job.

#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/match.hpp"

namespace keyumi {

struct RollbackOptions {
    std::int32_t input_delay = 2;
    std::int32_t max_prediction = 8;
};

class RollbackSession {
public:
    // `local_seats` is a bitmask of the seats whose inputs come from this
    // peer, players and bots alike; every other seat in the match is remote.
    RollbackSession(const GameConfig& config, const MatchRules& rules, std::uint64_t seed, std::uint32_t local_seats,
                    RollbackOptions options = {});

    // The ruleset the match plays by.
    [[nodiscard]] const GameConfig& config() const { return config_; }
    // Plays every frame simulated from now on, rollbacks included, by
    // `config`: tuning numbers changed live in a local match. Every peer has
    // to make the same change at the same frame, and the seats in play stay
    // as they were.
    void set_config(const GameConfig& config) { config_ = config; }

    // This frame's input for a local seat. It is used `input_delay` frames
    // from now; call once per local seat before each advance().
    void add_local_input(int seat, const PlayerInput& input);

    // A remote seat's input for `frame`. Inputs for a seat must arrive in
    // frame order: anything already known is ignored, and anything past the
    // next one expected is too, until the gap is filled.
    void add_remote_input(int seat, std::uint32_t frame, const PlayerInput& input);

    // True when the next frame can be simulated without predicting further
    // ahead than allowed, and every local seat has its input in.
    [[nodiscard]] bool can_advance() const;

    // Corrects any mispredicted frames, then simulates the next one. Returns
    // true on a frame that set up a new round.
    bool advance();

    // The state after the frames simulated so far, predictions included.
    [[nodiscard]] const Match& current() const { return current_; }
    // Frames simulated, which is also the next frame to be simulated.
    [[nodiscard]] std::uint32_t frame() const { return frame_; }
    // Every frame before this has all of its inputs known.
    [[nodiscard]] std::uint32_t confirmed_frame() const;
    // The next frame a seat's input is missing for.
    [[nodiscard]] std::uint32_t known_until(int seat) const { return known_until_[seat]; }

    // A local seat's input for `frame`, for sending to other peers. Only
    // frames this side has the input for are valid.
    [[nodiscard]] PlayerInput local_input(int seat, std::uint32_t frame) const;
    // All of a confirmed frame's inputs, for recording a replay.
    void confirmed_inputs(std::uint32_t frame, PlayerInput* out) const;

    // The match at the start of `frame`, if the snapshot is still kept: the
    // last few dozen frames. Final for any frame up to confirmed_frame(),
    // which is how a replay is recorded from a session that predicts.
    [[nodiscard]] const Match* state_at(std::uint32_t frame) const;

    // The match hash at the start of a confirmed frame, if it is still kept.
    [[nodiscard]] bool confirmed_hash(std::uint32_t frame, std::uint64_t& hash) const;

    [[nodiscard]] std::uint32_t local_seats() const { return local_seats_; }
    [[nodiscard]] const RollbackOptions& options() const { return options_; }

    // Totals for tuning and tests.
    [[nodiscard]] std::uint64_t rollbacks() const { return rollbacks_; }
    [[nodiscard]] std::uint64_t frames_resimulated() const { return frames_resimulated_; }

private:
    // Inputs are kept for a long window so a late but valid input can still
    // be checked against what was predicted; snapshots only as far back as a
    // rollback can reach.
    static constexpr std::uint32_t kInputWindow = 256;
    static constexpr std::uint32_t kStateWindow = 64;

    struct FrameInputs {
        PlayerInput inputs[kMaxPlayers] = {};
    };

    [[nodiscard]] PlayerInput predicted(int seat, std::uint32_t frame) const;
    void gather(std::uint32_t frame, PlayerInput* out) const;
    bool simulate(std::uint32_t frame);
    void record_hashes();

    GameConfig config_;
    MatchRules rules_;
    RollbackOptions options_;
    std::uint32_t local_seats_ = 0;
    int seats_ = 0;

    Match current_;
    std::uint32_t frame_ = 0;
    std::uint32_t known_until_[kMaxPlayers] = {};
    PlayerInput last_known_[kMaxPlayers] = {};
    // The earliest simulated frame whose prediction proved wrong, or frame_.
    std::uint32_t first_wrong_ = 0;

    std::vector<FrameInputs> known_;  // real inputs, by frame
    std::vector<FrameInputs> used_;   // what each simulated frame was given
    std::vector<Match> states_;       // the state at the start of each frame
    std::vector<std::uint64_t> hashes_;
    std::uint32_t hashed_until_ = 0;

    std::uint64_t rollbacks_ = 0;
    std::uint64_t frames_resimulated_ = 0;
};

}  // namespace keyumi
