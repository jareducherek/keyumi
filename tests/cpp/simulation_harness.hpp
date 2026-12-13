// What the simulation's mechanics cases share: a two-player round in the
// top-down test level, stepped a frame at a time, with helpers to place
// players and arrows by hand. The cases are split across test_simulation*.cpp
// by what they are about, and link into the one test_simulation binary.

#pragma once

#include <cstdint>

#include "keyumi/game_state.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

namespace keyumi::test {

struct Harness {
    GameConfig config;
    GameState state;
    PlayerInput inputs[kMaxPlayers];
    // Per-tick events are cleared every frame, so tests that span many ticks
    // need a running sum rather than the last frame's snapshot.
    TickEvents totals;

    // Open arena with no pickups. The mechanics tests place players and
    // arrows by hand and read trajectories off the page, which interior walls
    // and spawning pickups would get in the way of; walls and pickups have
    // their own cases that turn them back on.
    Harness() {
        test::classic(config);
        config.pickup_interval = 0;
        reset();
    }

    void reset(std::uint64_t seed = 1) {
        game_state_reset(state, config, seed);
        totals = TickEvents{};
        for (int i = 0; i < kMaxPlayers; ++i) {
            inputs[i] = PlayerInput{};
            inputs[i].aim = state.players[i].aim;
        }
    }

    void step(int count = 1) {
        for (int i = 0; i < count; ++i) {
            simulate_tick(state, config, inputs);
            for (int p = 0; p < kMaxPlayers; ++p) {
                totals.damage_dealt[p] += state.events.damage_dealt[p];
                totals.damage_taken[p] += state.events.damage_taken[p];
                totals.arrows_fired[p] += state.events.arrows_fired[p];
                totals.arrows_parried[p] += state.events.arrows_parried[p];
                totals.sword_hits[p] += state.events.sword_hits[p];
                totals.arrow_hits[p] += state.events.arrow_hits[p];
                totals.swings_started[p] += state.events.swings_started[p];
                totals.pickups_taken[p] += state.events.pickups_taken[p];
                totals.kills[p] += state.events.kills[p];
            }
        }
    }

    PlayerState& player(int index) { return state.players[index]; }

    void place(int index, double x, double y) {
        state.players[index].position = Vec2(fx_from_double(x), fx_from_double(y));
        state.players[index].velocity = Vec2();
    }

    // Parks the opponent in a far corner so body collision cannot interfere
    // with a test that only cares about player 0's motion.
    void park_opponent() { place(1, -15.0, -8.0); }

    // Solid walls and no gravity. Most combat tests are about arcs, damage,
    // and timers, and want flight paths that are straight lines between
    // coordinates you can read off the page. Gravity and wrapping get their
    // own cases rather than complicating every other one.
    void flat_arena() {
        config.gravity_arrow = 0;
        config.gravity_player = 0;
        config.wrap_x = 0;
        config.wrap_y = 0;
        reset();
    }

    // Presses shoot for one frame, which looses the arrow on that frame.
    void fire_bow(int seat) {
        inputs[seat].buttons |= kButtonShoot;
        step(1);
        inputs[seat].buttons = static_cast<std::uint8_t>(inputs[seat].buttons & ~kButtonShoot);
    }

    // Places an arrow directly, for tests that need an exact trajectory
    // rather than whatever the bow would have produced.
    Arrow& spawn_arrow(int owner, double x, double y, double vx, double vy) {
        Arrow& arrow = state.arrows[0];
        arrow = Arrow{};
        arrow.active = 1;
        arrow.owner = static_cast<std::uint8_t>(owner);
        arrow.life = 600;
        arrow.damage = config.player(0).arrow_damage;
        arrow.bounces = config.arrow_bounces;
        arrow.position = Vec2(fx_from_double(x), fx_from_double(y));
        arrow.velocity = Vec2(fx_from_double(vx), fx_from_double(vy));
        return arrow;
    }

    // Arrows still in the air; a spent one sticks or lies about instead.
    [[nodiscard]] int flying_arrows() const {
        int count = 0;
        for (const Arrow& arrow : state.arrows) count += arrow.flying() ? 1 : 0;
        return count;
    }

    // Steps until `predicate` holds, up to `limit` frames. Tests about what
    // happens on contact should not also have to predict the frame it lands
    // on, which changes whenever a speed is retuned.
    template <typename Predicate>
    bool step_until(Predicate predicate, int limit = 240) {
        for (int frame = 0; frame < limit && !predicate(); ++frame) step(1);
        return predicate();
    }

    [[nodiscard]] const Arrow* first_arrow() const {
        for (const Arrow& arrow : state.arrows) {
            if (arrow.flying()) return &arrow;
        }
        return nullptr;
    }
};

// Whether this tick produced an effect of `kind`.
inline bool saw_fx(const Harness& h, FxKind kind) {
    for (int i = 0; i < h.state.events.fx_count; ++i) {
        if (h.state.events.fx[i].kind == kind) return true;
    }
    return false;
}

// The default player rules' health, which one hit takes all of.
inline void one_hit(Harness& h) {
    h.config.edit_players([](PlayerRules& rules) { rules.max_hp = GameConfig{}.player(0).max_hp; });
    h.reset();
}

}  // namespace keyumi::test
