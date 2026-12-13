// Seeking through a replay without playing each round again from its start.
//
// A replay holds only inputs, so the state at a tick is found by simulating up
// to it. Rather than from the round's start every time, a seek steps on from
// the nearest state already known: the one playback is showing, when the
// target is ahead of it, or a keyframe, a copy of the state kept every few
// seconds of the round as playback or a seek passes it (a state is about
// 11 KB, so a long round keeps a few hundred KB). The simulation is
// deterministic, so the state a seek arrives at is exactly the one playing
// the round from its start would.

#pragma once

#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/replay.hpp"

namespace keyumi::client {

class ReplaySeeker {
public:
    static constexpr int kDefaultSpacing = 3 * kTickRate;

    explicit ReplaySeeker(int spacing = kDefaultSpacing) : spacing_(spacing > 0 ? spacing : kDefaultSpacing) {}

    // Forgets every keyframe, for another replay.
    void clear();
    // Puts `state` at `tick` of `round`. On the way in, `state` is the one
    // playback shows, at `from_tick` of `from_round`, or anything at all with
    // `from_round` -1.
    void seek(const Replay& replay, const GameConfig& config, int round, int tick, GameState& state, int from_round,
              int from_tick);
    // Playback stepped `state` on to `tick` of `round`; a keyframe is kept if
    // one is due there.
    void stepped(int round, int tick, const GameState& state);

    [[nodiscard]] int spacing() const { return spacing_; }
    // Keyframes kept for the round, the first at its start.
    [[nodiscard]] int keyframes() const { return static_cast<int>(frames_.size()); }

private:
    int spacing_;
    int round_ = -1;
    // frames_[k] is the state at tick k * spacing_ of round_, from the
    // round's start up to the furthest any seek or playback has reached.
    std::vector<GameState> frames_;
};

}  // namespace keyumi::client
