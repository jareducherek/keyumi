#include "keyumi/rollback.hpp"

#include <algorithm>
#include <limits>

namespace keyumi {
namespace {

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

bool same(const PlayerInput& a, const PlayerInput& b) {
    return a.move_x == b.move_x && a.move_y == b.move_y && a.buttons == b.buttons && a.aim == b.aim;
}

}  // namespace

RollbackSession::RollbackSession(const GameConfig& config, const MatchRules& rules, std::uint64_t seed,
                                 std::uint32_t local_seats, RollbackOptions options)
    : config_(config),
      rules_(rules),
      options_(options),
      local_seats_(local_seats),
      seats_(config.active_players()),
      known_(kInputWindow),
      used_(kInputWindow),
      states_(kStateWindow),
      hashes_(kInputWindow) {
    options_.input_delay = std::clamp(options_.input_delay, 0, 16);
    options_.max_prediction = std::clamp(options_.max_prediction, 0, static_cast<int>(kStateWindow) - 2);
    // A new round only ever starts on a confirmed frame if the pause after a
    // round outlasts any prediction, which keeps per-round host state, like
    // a bot's memory, from being reset on a frame that is later undone.
    rules_.round_over_ticks = std::max(rules_.round_over_ticks, options_.max_prediction + 1);

    match_start(current_, config_, rules_, seed);
    states_[0] = current_;
    first_wrong_ = kNone;
    // Every peer delays its inputs by the same amount, so the first frames
    // are neutral for everyone and known from the start. Seats past the
    // match's player count never have inputs at all.
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        known_until_[seat] = seat < seats_ ? static_cast<std::uint32_t>(options_.input_delay) : kNone;
    }
}

void RollbackSession::add_local_input(int seat, const PlayerInput& input) {
    if (seat < 0 || seat >= seats_ || (local_seats_ & (1u << seat)) == 0) return;
    const std::uint32_t frame = known_until_[seat];
    // Once per frame: an input past the delay window would run ahead.
    if (frame > frame_ + static_cast<std::uint32_t>(options_.input_delay)) return;
    known_[frame % kInputWindow].inputs[seat] = input;
    last_known_[seat] = input;
    known_until_[seat] = frame + 1;
}

void RollbackSession::add_remote_input(int seat, std::uint32_t frame, const PlayerInput& input) {
    if (seat < 0 || seat >= seats_ || (local_seats_ & (1u << seat)) != 0) return;
    if (frame != known_until_[seat]) return;
    if (frame >= confirmed_frame() + kInputWindow - kStateWindow) return;
    known_[frame % kInputWindow].inputs[seat] = input;
    last_known_[seat] = input;
    known_until_[seat] = frame + 1;
    // A frame already simulated on a guess that turned out wrong has to be
    // simulated again, and everything after it.
    if (frame < frame_ && !same(used_[frame % kInputWindow].inputs[seat], input)) {
        first_wrong_ = std::min(first_wrong_, frame);
    }
}

std::uint32_t RollbackSession::confirmed_frame() const {
    std::uint32_t confirmed = kNone;
    for (int seat = 0; seat < seats_; ++seat) confirmed = std::min(confirmed, known_until_[seat]);
    return confirmed;
}

bool RollbackSession::can_advance() const {
    for (int seat = 0; seat < seats_; ++seat) {
        if ((local_seats_ & (1u << seat)) != 0 && known_until_[seat] <= frame_) return false;
    }
    const std::uint32_t confirmed = confirmed_frame();
    return confirmed > frame_ || frame_ - confirmed < static_cast<std::uint32_t>(options_.max_prediction);
}

PlayerInput RollbackSession::predicted(int seat, std::uint32_t frame) const {
    if (frame < known_until_[seat]) return known_[frame % kInputWindow].inputs[seat];
    // Whatever the player was last known to be doing, held.
    return last_known_[seat];
}

void RollbackSession::gather(std::uint32_t frame, PlayerInput* out) const {
    for (int seat = 0; seat < kMaxPlayers; ++seat) out[seat] = seat < seats_ ? predicted(seat, frame) : PlayerInput{};
}

bool RollbackSession::simulate(std::uint32_t frame) {
    PlayerInput inputs[kMaxPlayers];
    gather(frame, inputs);
    std::copy(inputs, inputs + kMaxPlayers, used_[frame % kInputWindow].inputs);
    const bool new_round = match_tick(current_, config_, rules_, inputs);
    states_[(frame + 1) % kStateWindow] = current_;
    return new_round;
}

bool RollbackSession::advance() {
    if (first_wrong_ < frame_) {
        ++rollbacks_;
        current_ = states_[first_wrong_ % kStateWindow];
        for (std::uint32_t frame = first_wrong_; frame < frame_; ++frame) {
            simulate(frame);
            ++frames_resimulated_;
        }
    }
    first_wrong_ = kNone;
    const bool new_round = simulate(frame_);
    ++frame_;
    record_hashes();
    return new_round;
}

void RollbackSession::record_hashes() {
    // The state at the start of a frame is final once every input before it
    // is known and any wrong guesses among them have been corrected, which
    // advance() has just done.
    const std::uint32_t last = std::min(confirmed_frame(), frame_);
    for (; hashed_until_ <= last; ++hashed_until_) {
        hashes_[hashed_until_ % kInputWindow] = match_hash(states_[hashed_until_ % kStateWindow]);
    }
}

PlayerInput RollbackSession::local_input(int seat, std::uint32_t frame) const {
    return known_[frame % kInputWindow].inputs[seat];
}

void RollbackSession::confirmed_inputs(std::uint32_t frame, PlayerInput* out) const {
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        out[seat] = seat < seats_ ? known_[frame % kInputWindow].inputs[seat] : PlayerInput{};
    }
}

const Match* RollbackSession::state_at(std::uint32_t frame) const {
    if (frame > frame_ || frame_ - frame >= kStateWindow) return nullptr;
    return &states_[frame % kStateWindow];
}

bool RollbackSession::confirmed_hash(std::uint32_t frame, std::uint64_t& hash) const {
    if (frame >= hashed_until_ || hashed_until_ - frame > kInputWindow) return false;
    hash = hashes_[frame % kInputWindow];
    return true;
}

}  // namespace keyumi
