// Anything that can drive a player.
//
// The client, the evaluator, and the self-play opponent pool all consume
// policies through this interface, so a hand-written bot and a trained network
// are interchangeable everywhere.

#pragma once

#include <cstdint>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/observation.hpp"
#include "keyumi/rng.hpp"

namespace keyumi {

class IPolicy {
public:
    virtual ~IPolicy() = default;

    // Produces the input for `seat` on the current frame.
    virtual PlayerInput act(const GameState& state, const GameConfig& config, int seat) = 0;

    // Called at the start of a match.
    virtual void reset(std::uint64_t seed) { (void)seed; }

    [[nodiscard]] virtual const char* name() const = 0;
};

// Does nothing. Useful as a punching bag when measuring another policy.
class IdlePolicy final : public IPolicy {
public:
    PlayerInput act(const GameState& state, const GameConfig& config, int seat) override;
    [[nodiscard]] const char* name() const override { return "idle"; }
};

// Hand-written opponent: keeps its distance, leads its shots, swings when you
// close, and parries or dodges incoming arrows. Exists both as a practice
// partner in the client and as a fixed yardstick for trained policies, which
// is why it lives in core rather than in the client.
class ScriptedPolicy final : public IPolicy {
public:
    // `skill` in [0, 1] controls aim precision, how many frames the bot takes
    // to respond to an incoming arrow, how often it decides anything at all,
    // and how disciplined it is about only shooting when lined up.
    explicit ScriptedPolicy(double skill = 0.75);

    PlayerInput act(const GameState& state, const GameConfig& config, int seat) override;
    void reset(std::uint64_t seed) override;
    [[nodiscard]] const char* name() const override { return "scripted"; }

private:
    PlayerInput think(const GameState& state, const GameConfig& config, int seat);
    // The parts of think, in the order it runs them, and what they share,
    // which scripted_policy.cpp defines.
    struct Frame;
    void take_aim(const Frame& frame, PlayerInput& input);
    bool respond_to_threat(const Frame& frame, PlayerInput& input);
    void attack(const Frame& frame, PlayerInput& input);
    void position(const Frame& frame, PlayerInput& input);
    void watch_for_stuck(const Frame& frame, bool collecting, const Vec2& to_arrow);

    fx skill_ = 0;
    Rng rng_;
    int strafe_ = 1;
    int strafe_timer_ = 0;
    // Frames the current threat has been visible, which is what the reaction
    // delay is measured against.
    int threat_seen_ = 0;
    // Under gravity, the surface the bot is climbing toward: a ledge, a wall
    // top, or none, kept for a while so it does not dither between two.
    int climb_goal_ = -1;
    int climb_timer_ = 0;
    int air_ticks_ = 0;  // frames off the ground, so a spawn's first fall is not a jump
    // Stuck going the short way round a seam that is walled where it stands:
    // how far it was from what it was going for a moment ago, when it looks
    // again, and how long it goes the long way instead.
    fx sample_distance_ = 0;
    int sample_timer_ = 0;
    int detour_timer_ = 0;
    int detour_dir_ = 0;  // which way round, along x, the detour goes
    // A weak bot thinks only every few frames and does the same thing in
    // between, so it is slow to react and to line up.
    PlayerInput held_input_;
    int hold_timer_ = 0;
};

}  // namespace keyumi
