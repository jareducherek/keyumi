#include "showcase.hpp"

#include <algorithm>

#include "keyumi/config_io.hpp"
#include "keyumi/simulation.hpp"

namespace keyumi::client {
namespace {

constexpr double kTickSeconds = 1.0 / static_cast<double>(kTickRate);
// Each mission plays at most this long before the next one.
constexpr int kMissionTicks = 50 * kTickRate;
// Ticks played before the first frame is shown, so the menu opens on a fight.
constexpr int kWarmUp = 5 * kTickRate;

}  // namespace

void Showcase::open(std::vector<std::string> rules_paths, std::uint64_t seed) {
    paths_ = std::move(rules_paths);
    seed_ = seed;
    index_ = -1;
    if (!paths_.empty()) start(0);
}

void Showcase::start(int index) {
    const int count = static_cast<int>(paths_.size());
    for (int tries = 0; tries < count; ++tries) {
        const int candidate = (index + tries) % count;
        GameConfig config;
        ConfigParseResult result;
        if (!config_load_file(paths_[static_cast<std::size_t>(candidate)], config, result) || !result.ok) continue;
        index_ = candidate;
        config_ = config;
        ++seed_;
        game_state_reset(state_, config_, seed_);
        bots_.assign(static_cast<std::size_t>(config_.active_players()), ScriptedPolicy(0.85));
        for (std::size_t seat = 0; seat < bots_.size(); ++seat) bots_[seat].reset(seed_ * 31 + seat);
        ticks_ = 0;
        accumulator_ = 0.0;
        for (int tick = 0; tick < kWarmUp && !state_.finished(); ++tick) step(nullptr);
        previous_ = state_;
        return;
    }
    index_ = -1;
}

void Showcase::step(Vfx* vfx) {
    previous_ = state_;
    PlayerInput inputs[kMaxPlayers] = {};
    for (std::size_t seat = 0; seat < bots_.size(); ++seat) {
        inputs[seat] = bots_[seat].act(state_, config_, static_cast<int>(seat));
    }
    simulate_tick(state_, config_, inputs);
    ++ticks_;
    if (vfx != nullptr) {
        for (int index = 0; index < state_.events.fx_count; ++index) vfx->on_event(state_.events.fx[index], config_, &state_);
    }
}

void Showcase::update(float seconds, Vfx* vfx) {
    if (!ready()) return;
    accumulator_ += static_cast<double>(seconds);
    int budget = 4;
    while (accumulator_ >= kTickSeconds && budget-- > 0) {
        accumulator_ -= kTickSeconds;
        step(vfx);
    }
    if (accumulator_ >= kTickSeconds) accumulator_ = 0.0;
    if (state_.finished() || ticks_ >= kMissionTicks) {
        if (vfx != nullptr) vfx->clear();
        start(index_ + 1);
    }
}

float Showcase::alpha() const { return static_cast<float>(std::clamp(accumulator_ / kTickSeconds, 0.0, 1.0)); }

}  // namespace keyumi::client
