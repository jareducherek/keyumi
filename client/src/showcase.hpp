// A match of bots played behind the menu: campaign missions, one after
// another, so the title screen shows the game rather than an empty arena.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/policy.hpp"
#include "vfx.hpp"

namespace keyumi::client {

class Showcase {
public:
    // The rules files to play through, in order. Empty turns it off.
    void open(std::vector<std::string> rules_paths, std::uint64_t seed);
    // Plays on in real time, sending its effects to `vfx` when given.
    void update(float seconds, Vfx* vfx);

    [[nodiscard]] bool ready() const { return index_ >= 0; }
    [[nodiscard]] const GameState& state() const { return state_; }
    [[nodiscard]] const GameState& previous() const { return previous_; }
    [[nodiscard]] float alpha() const;
    [[nodiscard]] const GameConfig& config() const { return config_; }
    [[nodiscard]] const std::string& path() const { return paths_[static_cast<std::size_t>(index_)]; }

private:
    void start(int index);
    void step(Vfx* vfx);

    std::vector<std::string> paths_;
    int index_ = -1;
    GameConfig config_;
    GameState state_;
    GameState previous_;
    std::vector<ScriptedPolicy> bots_;
    double accumulator_ = 0.0;
    int ticks_ = 0;
    std::uint64_t seed_ = 1;
};

}  // namespace keyumi::client
