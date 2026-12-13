#include "replay_seek.hpp"

#include <algorithm>

namespace keyumi::client {

void ReplaySeeker::clear() {
    round_ = -1;
    frames_.clear();
}

void ReplaySeeker::stepped(int round, int tick, const GameState& state) {
    if (round != round_ || tick % spacing_ != 0 || tick / spacing_ != static_cast<int>(frames_.size())) return;
    frames_.push_back(state);
}

void ReplaySeeker::seek(const Replay& replay, const GameConfig& config, int round, int tick, GameState& state,
                        int from_round, int from_tick) {
    if (round != round_) {
        round_ = round;
        frames_.clear();
    }
    tick = std::clamp(tick, 0, replay.ticks(round));
    // The latest known state at or before the target: the round's start, a
    // keyframe, or where playback already is.
    int at = 0;
    if (frames_.empty()) {
        replay_seek(replay, config, round, 0, state);
        frames_.push_back(state);
    } else {
        const int frame = std::min(tick / spacing_, static_cast<int>(frames_.size()) - 1);
        at = frame * spacing_;
        const bool ahead = from_round == round && from_tick >= at && from_tick <= tick;
        if (ahead) {
            at = from_tick;
        } else {
            state = frames_[static_cast<std::size_t>(frame)];
        }
    }
    while (at < tick) {
        replay_step(replay, config, round, at, state);
        ++at;
        stepped(round, at, state);
    }
}

}  // namespace keyumi::client
