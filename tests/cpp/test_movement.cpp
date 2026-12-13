// Movement under player gravity: the jump, the dash, and one-way platforms.
//
// These are the mechanics that decide how a platforming mode feels, so each
// rule gets a case of its own: presses rather than holds, coyote time, the
// input buffer, variable jump height, air jumps and air dashes, momentum out
// of a dash, and landing on or dropping through a platform.

#include <cstdint>

#include "keyumi/game_state.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

constexpr double kFloorY = -9.0;

struct Platformer {
    GameConfig config;
    GameState state;
    PlayerInput inputs[kMaxPlayers];

    // A walled box with gravity on players, no interior walls, and no
    // pickups, so a jump's arc is all there is to measure.
    Platformer() {
        test::classic(config);
        config.gravity_player = fx_from_double(30.0);
        config.wrap_x = 0;
        config.wrap_y = 0;
        config.wall_count = 0;
        config.pickup_interval = 0;
        reset();
    }

    void reset() {
        game_state_reset(state, config, 1);
        for (PlayerInput& input : inputs) input = PlayerInput{};
        // Out of the way in the far corner.
        place(1, 15.0, kFloorY + 0.45);
    }

    PlayerState& player(int seat = 0) { return state.players[seat]; }
    PlayerRules& rules(int seat = 0) { return config.players[seat]; }

    void place(int seat, double x, double y) {
        state.players[seat].position = Vec2(fx_from_double(x), fx_from_double(y));
        state.players[seat].velocity = Vec2();
    }

    // Puts player 0 on the floor and lets it settle into contact.
    void stand(double x = 0.0) {
        place(0, x, kFloorY + 0.45);
        step(2);
    }

    int jumps_seen = 0;
    int air_jumps_seen = 0;
    int landings_seen = 0;
    int dash_jumps_seen = 0;
    int head_jumps_seen = 0;
    int stomps_seen = 0;
    int clashes_seen = 0;

    void step(int count = 1) {
        for (int i = 0; i < count; ++i) {
            simulate_tick(state, config, inputs);
            for (int e = 0; e < state.events.fx_count; ++e) {
                const FxEvent& fx = state.events.fx[e];
                if (fx.seat != 0) continue;
                if (fx.kind == FxKind::Jump) {
                    ++jumps_seen;
                    if (fx.detail != 0) ++air_jumps_seen;
                    if (fx.detail == 4) ++head_jumps_seen;
                }
                if (fx.kind == FxKind::Land) ++landings_seen;
                if (fx.kind == FxKind::DashJump) ++dash_jumps_seen;
                if (fx.kind == FxKind::Stomp) ++stomps_seen;
                if (fx.kind == FxKind::HeadClash) ++clashes_seen;
            }
        }
    }

    // Player 1 standing on the floor at the origin, player 0 dropping onto
    // its head from `height` above the floor. Player 1's shield takes the
    // stomp, so the round plays on after it.
    void over_a_head(double height) {
        config.players[1].start_shield = 1;
        reset();
        place(1, 0.0, kFloorY + 0.45);
        place(0, 0.1, kFloorY + height);
    }

    // Steps until player 0 stomps, at most `frames`; the frames it took.
    int until_stomp(int frames = 60) {
        for (int i = 1; i <= frames; ++i) {
            step(1);
            if (stomps_seen > 0) return i;
        }
        return -1;
    }

    void press(Button button) { inputs[0].buttons = static_cast<std::uint8_t>(inputs[0].buttons | button); }
    void release(Button button) { inputs[0].buttons = static_cast<std::uint8_t>(inputs[0].buttons & ~button); }

    // Highest point reached while running `frames` ticks.
    fx apex(int frames) {
        fx best = player().position.y;
        for (int i = 0; i < frames; ++i) {
            step(1);
            best = fx_max(best, player().position.y);
        }
        return best;
    }
};

}  // namespace

KEYUMI_TEST(standing_on_the_floor_counts_as_grounded) {
    Platformer p;
    p.stand();
    CHECK_EQ(p.player().grounded, 1);
    CHECK_EQ(p.player().on_platform, 0);
}

// Only bodies in the fight are pushed out of walls: a seat not yet in the
// round has no body, and a fallen one is the client's to draw, so neither is
// moved however it overlaps the level.
KEYUMI_TEST(seats_out_of_the_fight_are_not_pushed_out_of_walls) {
    // Three seats, so the round goes on with one of them out of it.
    Platformer p;
    p.config.player_count = 3;
    p.reset();
    p.place(2, -15.0, kFloorY + 0.45);
    p.stand();
    // As the round leaves a rival still to come: neither present nor alive.
    p.player(1).present = 0;
    p.player(1).alive = 0;
    p.place(1, 3.0, kFloorY - 0.2);  // sunk into the floor
    const Vec2 sunk = p.player(1).position;
    p.step(3);
    CHECK(!p.state.finished());
    CHECK(p.player(1).position == sunk);

    // A player in the fight sunk the same way is lifted out.
    Platformer q;
    q.stand();
    q.place(1, 3.0, kFloorY - 0.2);
    q.step(1);
    CHECK(q.player(1).position.y > fx_from_double(kFloorY - 0.2));
}

KEYUMI_TEST(a_jump_leaves_the_ground) {
    Platformer p;
    p.stand();
    p.press(kButtonJump);
    p.step(1);

    CHECK_EQ(p.jumps_seen, 1);
    CHECK_EQ(p.player().grounded, 0);
    CHECK(p.player().velocity.y > 0);
    CHECK(p.player().position.y > fx_from_double(kFloorY + 0.45));
}

KEYUMI_TEST(holding_jump_goes_higher_than_tapping_it) {
    Platformer held;
    held.stand();
    held.press(kButtonJump);
    const fx held_apex = held.apex(90);

    Platformer tapped;
    tapped.stand();
    tapped.press(kButtonJump);
    tapped.step(1);
    tapped.release(kButtonJump);
    const fx tapped_apex = tapped.apex(90);

    // Letting go while rising cuts the upward speed by jump_cut.
    CHECK(held_apex > tapped_apex + fx_from_double(1.0));
    CHECK(tapped_apex > fx_from_double(kFloorY + 0.45));
}

KEYUMI_TEST(a_held_button_jumps_once) {
    Platformer p;
    p.stand();
    p.press(kButtonJump);
    // Long enough to land and stand for a while. A jump is a press, so
    // holding through the landing must not bounce the player back up, and
    // holding in the air must not spend the air jump.
    p.step(240);
    CHECK_EQ(p.jumps_seen, 1);
    CHECK_EQ(p.player().grounded, 1);
}

KEYUMI_TEST(an_air_jump_works_once_until_landing) {
    Platformer p;
    p.rules().air_jumps = 1;
    p.stand();

    p.press(kButtonJump);
    p.step(1);
    p.release(kButtonJump);
    p.step(10);
    p.press(kButtonJump);
    p.step(1);
    p.release(kButtonJump);
    CHECK_EQ(p.jumps_seen, 2);
    CHECK_EQ(p.air_jumps_seen, 1);

    // The third press in the same airtime does nothing.
    p.step(10);
    p.press(kButtonJump);
    p.step(1);
    p.release(kButtonJump);
    CHECK_EQ(p.jumps_seen, 2);

    // Landing refills it.
    p.step(240);
    CHECK_EQ(p.player().grounded, 1);
    CHECK_EQ(p.player().air_jumps_left, 1);
}

KEYUMI_TEST(jump_does_nothing_without_player_gravity) {
    Platformer p;
    p.config.gravity_player = 0;
    p.reset();
    p.place(0, 0.0, 0.0);
    p.press(kButtonJump);
    p.step(30);

    CHECK_EQ(p.jumps_seen, 0);
    CHECK_EQ(p.player().position.y, 0);
}

KEYUMI_TEST(a_player_without_a_jump_cannot_jump) {
    Platformer p;
    p.rules().has_jump = 0;
    p.stand();
    p.press(kButtonJump);
    p.step(30);
    CHECK_EQ(p.jumps_seen, 0);
    CHECK_EQ(p.player().grounded, 1);
}

KEYUMI_TEST(coyote_time_forgives_a_late_jump_off_a_ledge) {
    const auto jump_after_leaving = [](int late_by) {
        Platformer p;
        p.rules().air_jumps = 0;
        p.config.platform_count = 1;
        p.config.platforms[0] = Platform{Vec2(0, 0), fx_from_double(2.0)};
        p.reset();
        p.place(0, 1.5, 0.45);
        p.step(2);
        CHECK_EQ(p.player().on_platform, 1);

        // Run right until the feet leave the ledge.
        p.inputs[0].move_x = 1;
        for (int i = 0; i < 60 && p.player().grounded != 0; ++i) p.step(1);
        CHECK_EQ(p.player().grounded, 0);
        p.step(late_by);
        p.press(kButtonJump);
        p.step(1);
        return p.jumps_seen;
    };

    // Within the window it is a ground jump; past it there is nothing left.
    CHECK_EQ(jump_after_leaving(2), 1);
    CHECK_EQ(jump_after_leaving(GameConfig{}.players[0].coyote_time + 2), 0);
}

KEYUMI_TEST(an_early_press_is_buffered_until_landing) {
    const auto press_before_landing = [](int frames_early) {
        // Reset after the change, since the air jump a player starts with
        // would otherwise catch the early press.
        Platformer p;
        p.rules().air_jumps = 0;
        p.reset();
        p.place(0, 0.0, -6.0);
        // Fall, and press the given number of frames before touching down.
        int frames_to_land = 0;
        {
            Platformer probe;
            probe.rules().air_jumps = 0;
            probe.reset();
            probe.place(0, 0.0, -6.0);
            while (probe.player().grounded == 0 && frames_to_land < 300) {
                probe.step(1);
                ++frames_to_land;
            }
        }
        p.step(frames_to_land - frames_early);
        p.press(kButtonJump);
        p.step(frames_early + 2);
        return p.jumps_seen;
    };

    CHECK_EQ(press_before_landing(3), 1);
    CHECK_EQ(press_before_landing(GameConfig{}.players[0].input_buffer + 4), 0);
}

KEYUMI_TEST(falling_is_heavier_than_rising) {
    Platformer p;
    p.place(0, 0.0, 0.0);
    p.player().velocity = Vec2(0, fx_from_double(5.0));
    p.step(1);
    const fx rising_loss = fx_from_double(5.0) - p.player().velocity.y;

    p.place(0, 0.0, 0.0);
    p.player().velocity = Vec2(0, fx_from_double(-5.0));
    p.step(1);
    const fx falling_gain = -p.player().velocity.y - fx_from_double(5.0);

    CHECK(falling_gain > rising_loss);
    CHECK_NEAR(falling_gain, fx_mul(rising_loss, p.rules().fall_gravity_scale), 64);
}

KEYUMI_TEST(steering_is_weaker_in_the_air) {
    Platformer ground;
    ground.stand();
    ground.inputs[0].move_x = 1;
    ground.step(3);

    Platformer air;
    air.place(0, 0.0, 5.0);
    air.inputs[0].move_x = 1;
    air.step(3);

    CHECK(air.player().velocity.x < ground.player().velocity.x);
    CHECK(air.player().velocity.x > 0);
}

KEYUMI_TEST(a_dash_ignores_gravity_while_it_lasts) {
    Platformer p;
    p.place(0, 0.0, 3.0);
    p.inputs[0].move_x = 1;
    p.press(kButtonDash);
    p.step(1);
    p.release(kButtonDash);
    const fx height = p.player().position.y;
    p.step(p.rules().dash_duration - 2);

    CHECK(p.player().dash_timer > 0);
    CHECK_EQ(p.player().position.y, height);
    CHECK_EQ(p.player().velocity.y, 0);
}

KEYUMI_TEST(air_dashes_are_limited_until_landing) {
    Platformer p;
    p.rules().air_dashes = 1;
    p.rules().dash_cooldown = 2;
    p.place(0, 0.0, 6.0);
    p.inputs[0].move_x = 1;

    const auto tap_dash = [&] {
        p.press(kButtonDash);
        p.step(1);
        p.release(kButtonDash);
        return p.player().dash_timer > 0;
    };

    CHECK(tap_dash());
    p.step(p.rules().dash_duration + p.rules().dash_cooldown + 1);
    CHECK_EQ(p.player().grounded, 0);
    // Cooldown is over, but the one air dash is spent.
    CHECK(!tap_dash());

    p.inputs[0].move_x = 0;
    p.step(240);
    CHECK_EQ(p.player().grounded, 1);
    CHECK(tap_dash());
}

KEYUMI_TEST(a_dash_keeps_some_speed_when_it_ends) {
    Platformer p;
    p.config.gravity_player = 0;
    p.reset();
    p.place(0, 0.0, 0.0);
    p.inputs[0].move_x = 1;
    p.press(kButtonDash);
    p.step(1);
    p.release(kButtonDash);
    p.step(p.rules().dash_duration);

    // The dash just ended: faster than running, slower than dashing.
    CHECK_EQ(p.player().dash_timer, 0);
    CHECK(p.player().velocity.x > p.rules().move_speed);
    CHECK(p.player().velocity.x < p.rules().dash_speed);
}

KEYUMI_TEST(a_dash_press_is_buffered_through_the_end_of_a_cooldown) {
    Platformer p;
    p.config.gravity_player = 0;
    p.reset();
    p.place(0, 0.0, 0.0);
    p.inputs[0].move_x = 1;
    p.press(kButtonDash);
    p.step(1);
    p.release(kButtonDash);

    // Press a couple of frames before the lockout lifts.
    while (p.player().dash_lockout > 3) p.step(1);
    p.press(kButtonDash);
    p.step(1);
    p.release(kButtonDash);
    CHECK_EQ(p.player().dash_timer, 0);
    p.step(4);
    CHECK(p.player().dash_timer > 0);
}

KEYUMI_TEST(jumping_out_of_a_dash_ends_it_and_keeps_momentum) {
    Platformer p;
    p.stand();
    p.inputs[0].move_x = 1;
    p.press(kButtonDash);
    p.step(1);
    p.release(kButtonDash);
    p.step(p.rules().dash_jump_window + 1);
    CHECK(p.player().dash_timer > 0);

    p.press(kButtonJump);
    p.step(1);
    CHECK_EQ(p.jumps_seen, 1);
    CHECK_EQ(p.dash_jumps_seen, 0);
    CHECK_EQ(p.player().dash_timer, 0);
    CHECK(p.player().velocity.x > p.rules().move_speed);
    CHECK(p.player().velocity.y > 0);
}

namespace {

// Stands, dashes right along the floor, and jumps `delay` frames later.
// Returns the rising speed the jump left off with.
fx jump_out_of_a_ground_dash(Platformer& p, int delay) {
    p.stand();
    p.inputs[0].move_x = 1;
    p.press(kButtonDash);
    p.step(1);
    p.release(kButtonDash);
    p.step(delay - 1);
    p.press(kButtonJump);
    p.step(1);
    return p.player().velocity.y;
}

}  // namespace

KEYUMI_TEST(a_jump_right_after_a_ground_dash_is_a_dash_jump) {
    Platformer late;
    const fx plain_lift = jump_out_of_a_ground_dash(late, late.rules().dash_jump_window + 1);
    CHECK_EQ(late.dash_jumps_seen, 0);

    for (int delay = 1; delay <= Platformer{}.rules().dash_jump_window; ++delay) {
        Platformer p;
        const fx lift = jump_out_of_a_ground_dash(p, delay);
        CHECK_EQ(p.dash_jumps_seen, 1);
        CHECK_EQ(p.player().dash_timer, 0);
        CHECK(lift > plain_lift);
        // Most of the dash's speed carries into the air.
        CHECK(p.player().velocity.x > late.player().velocity.x);
    }
}

KEYUMI_TEST(a_dash_jump_holds_its_line_for_the_rest_of_the_dash) {
    Platformer p;
    jump_out_of_a_ground_dash(p, 1);
    const fx launched = p.player().velocity.x;

    // Pulling back cannot brake the carried speed right away.
    p.inputs[0].move_x = -1;
    p.step(2);
    CHECK_EQ(p.player().velocity.x, launched);
}

KEYUMI_TEST(jump_and_dash_pressed_together_on_the_ground_is_a_dash_jump) {
    Platformer late;
    const fx plain_lift = jump_out_of_a_ground_dash(late, late.rules().dash_jump_window + 1);

    Platformer p;
    p.stand();
    p.inputs[0].move_x = 1;
    p.press(kButtonJump);
    p.press(kButtonDash);
    p.step(1);
    CHECK_EQ(p.dash_jumps_seen, 1);
    CHECK_EQ(p.player().dash_timer, 0);
    CHECK(p.player().velocity.y > plain_lift);
    CHECK(p.player().velocity.x > late.player().velocity.x);
    // The dash went into the jump, not the air.
    CHECK_EQ(p.player().air_dashes_left, p.rules().air_dashes);
    // And it is a jump still: letting go cuts it short.
    p.release(kButtonJump);
    p.step(1);
    CHECK(p.player().velocity.y < plain_lift);
}

KEYUMI_TEST(a_dash_just_after_a_ground_jump_is_a_dash_jump) {
    const int grace = Platformer{}.rules().dash_jump_grace;
    CHECK(grace > 1);
    for (int after = 1; after <= grace; ++after) {
        Platformer p;
        p.stand();
        p.inputs[0].move_x = 1;
        p.press(kButtonJump);
        p.step(after);
        p.press(kButtonDash);
        p.step(1);
        const bool in_time = after < grace;
        CHECK_EQ(p.dash_jumps_seen, in_time ? 1 : 0);
        CHECK_EQ(p.player().dash_timer > 0, !in_time);
        CHECK_EQ(p.player().air_dashes_left, in_time ? p.rules().air_dashes : p.rules().air_dashes - 1);
    }
}

KEYUMI_TEST(a_dash_straight_up_out_of_a_jump_is_a_dash_not_a_dash_jump) {
    Platformer p;
    p.stand();
    p.press(kButtonJump);
    p.step(1);
    p.inputs[0].move_y = 1;
    p.press(kButtonDash);
    p.step(1);
    CHECK_EQ(p.dash_jumps_seen, 0);
    CHECK(p.player().dash_timer > 0);
}

KEYUMI_TEST(no_dash_jump_when_it_is_turned_off_or_from_the_air) {
    Platformer off;
    off.rules().dash_jump_window = 0;
    off.reset();
    jump_out_of_a_ground_dash(off, 1);
    CHECK_EQ(off.jumps_seen, 1);
    CHECK_EQ(off.dash_jumps_seen, 0);
    // Turned off, pressing both together is a jump and an air dash.
    Platformer both;
    both.rules().dash_jump_window = 0;
    both.reset();
    both.stand();
    both.inputs[0].move_x = 1;
    both.press(kButtonJump);
    both.press(kButtonDash);
    both.step(1);
    CHECK_EQ(both.dash_jumps_seen, 0);
    CHECK(both.player().dash_timer > 0);

    // Dashing out of a jump and jumping again is an air jump, not this.
    Platformer air;
    air.stand();
    air.press(kButtonJump);
    air.step(1);
    air.release(kButtonJump);
    air.step(6);
    air.inputs[0].move_x = 1;
    air.press(kButtonDash);
    air.step(1);
    air.release(kButtonDash);
    air.press(kButtonJump);
    air.step(1);
    CHECK_EQ(air.air_jumps_seen, 1);
    CHECK_EQ(air.dash_jumps_seen, 0);
}

KEYUMI_TEST(a_platform_catches_a_falling_player) {
    Platformer p;
    p.config.platform_count = 1;
    p.config.platforms[0] = Platform{Vec2(0, 0), fx_from_double(3.0)};
    p.reset();
    p.place(0, 0.5, 4.0);
    p.step(120);

    CHECK_EQ(p.player().grounded, 1);
    CHECK_EQ(p.player().on_platform, 1);
    CHECK_EQ(p.player().position.y, p.rules().player_radius);
    CHECK(p.landings_seen >= 1);
}

KEYUMI_TEST(a_platform_lets_you_jump_up_through_it) {
    Platformer p;
    p.config.platform_count = 1;
    p.config.platforms[0] = Platform{Vec2(0, fx_from_double(-7.0)), fx_from_double(3.0)};
    p.reset();
    p.stand();
    p.press(kButtonJump);
    // Rise through, then come down on top.
    p.step(120);
    CHECK_EQ(p.player().on_platform, 1);
    CHECK_EQ(p.player().position.y, fx_from_double(-7.0) + p.rules().player_radius);
}

KEYUMI_TEST(down_and_jump_drops_through_a_platform) {
    Platformer p;
    p.config.platform_count = 1;
    p.config.platforms[0] = Platform{Vec2(0, 0), fx_from_double(3.0)};
    p.reset();
    p.place(0, 0.0, 0.45);
    p.step(2);
    CHECK_EQ(p.player().on_platform, 1);

    p.inputs[0].move_y = -1;
    p.press(kButtonJump);
    p.step(1);
    p.release(kButtonJump);
    p.inputs[0].move_y = 0;
    CHECK_EQ(p.jumps_seen, 0);
    p.step(120);

    // Fell all the way to the floor.
    CHECK_EQ(p.player().on_platform, 0);
    CHECK_EQ(p.player().grounded, 1);
    CHECK(p.player().position.y < fx_from_double(-8.0));
}

KEYUMI_TEST(arrows_fly_through_platforms) {
    Platformer p;
    p.config.gravity_arrow = 0;
    p.config.platform_count = 1;
    p.config.platforms[0] = Platform{Vec2(0, 0), fx_from_double(5.0)};
    p.reset();
    Arrow& arrow = p.state.arrows[0];
    arrow.active = 1;
    arrow.owner = 1;
    arrow.life = 120;
    arrow.damage = 10;
    arrow.position = Vec2(0, fx_from_double(3.0));
    arrow.velocity = Vec2(0, fx_from_double(-30.0));
    p.step(10);
    CHECK_EQ(arrow.active, 1);
    CHECK(arrow.position.y < 0);
}

// ---- The dash as the second jump -------------------------------------------

namespace {

// No air jump, so the air dash is the second jump.
void dash_jumping(Platformer& p) {
    const PlayerRules defaults = GameConfig{}.player(0);
    p.config.edit_players([&](PlayerRules& rules) {
        rules.air_jumps = 0;
        rules.air_dashes = defaults.air_dashes;
        rules.dash_cooldown = defaults.dash_cooldown;
        rules.dash_invulnerable = defaults.dash_invulnerable;
    });
    p.reset();
}

}  // namespace

KEYUMI_TEST(by_default_there_is_one_air_jump_and_one_air_dash) {
    CHECK_EQ(GameConfig{}.player(0).air_jumps, 1);
    CHECK_EQ(GameConfig{}.player(0).air_dashes, 1);
    CHECK(GameConfig{}.player(0).dash_invulnerable > 0);
}

KEYUMI_TEST(an_air_dash_up_is_a_second_jump_higher_than_the_first) {
    // One jump alone, held to its height.
    Platformer only;
    dash_jumping(only);
    only.stand();
    const fx floor = only.player().position.y;
    only.press(kButtonJump);
    const fx jump_top = only.apex(60) - floor;

    // The same jump, with the jump pressed again at the top (nothing
    // happens) and then a dash straight up.
    Platformer p;
    dash_jumping(p);
    p.stand();
    p.press(kButtonJump);
    p.step(28);
    p.release(kButtonJump);
    p.step(1);
    p.press(kButtonJump);
    p.step(1);
    CHECK_EQ(p.air_jumps_seen, 0);
    p.release(kButtonJump);
    p.inputs[0].move_y = 1;
    p.press(kButtonDash);
    const fx top = p.apex(60) - floor;
    CHECK(p.player().air_dashes_left == 0);
    CHECK(top > jump_top + kFxOne);
}

KEYUMI_TEST(the_air_dash_comes_back_on_landing) {
    Platformer p;
    dash_jumping(p);
    p.stand();
    p.press(kButtonJump);
    p.step(10);
    p.inputs[0].move_y = 1;
    p.press(kButtonDash);
    p.step(1);
    p.release(kButtonDash);
    p.inputs[0].move_y = 0;
    CHECK_EQ(p.player().air_dashes_left, 0);
    // A second press in the same flight does nothing.
    p.step(p.rules().dash_cooldown + p.rules().dash_duration + 2);
    p.press(kButtonDash);
    p.step(1);
    p.release(kButtonDash);
    CHECK_EQ(p.player().dash_timer, 0);
    p.release(kButtonJump);
    for (int i = 0; i < 180 && p.player().grounded == 0; ++i) p.step(1);
    CHECK_EQ(p.player().grounded, 1);
    // Refilled as the next frame's movement starts on the ground.
    p.step(1);
    CHECK_EQ(p.player().air_dashes_left, p.rules().air_dashes);
}

KEYUMI_TEST(a_dash_is_untouchable_for_its_first_frames_only) {
    // An arrow parked on the dasher at each frame of its dash: it passes
    // through for dash_invulnerable frames and lands after.
    const int frames = GameConfig{}.player(0).dash_invulnerable;
    for (int at = 0; at <= frames; ++at) {
        Platformer p;
        dash_jumping(p);
        p.config.players[0].max_hp = 1;
        p.reset();
        p.stand();
        p.inputs[0].move_x = 1;
        p.press(kButtonDash);
        p.step(1);
        p.release(kButtonDash);
        p.step(at);
        Arrow& arrow = p.state.arrows[0];
        arrow = Arrow{};
        arrow.active = 1;
        arrow.owner = 1;
        arrow.life = 60;
        arrow.damage = 10;
        arrow.position = p.player().position + Vec2(0, fx_from_double(0.3));
        arrow.velocity = Vec2(0, fx_from_double(-20.0));
        p.step(1);
        CHECK_EQ(p.player().alive, at + 1 < frames ? 1 : 0);
    }
}

// ---- Stomping ----------------------------------------------------------------

KEYUMI_TEST(coming_down_on_a_head_kills_whatever_the_health_and_bounces_you_up) {
    Platformer p;
    p.place(1, 0.0, kFloorY + 0.45);
    p.place(0, 0.1, kFloorY + 2.0);
    p.step(2);
    CHECK_EQ(p.player(1).hp, 100);  // a mode with health still dies to it
    bool stomped = false;
    for (int i = 0; i < 20 && !stomped; ++i) {
        p.step(1);
        for (int e = 0; e < p.state.events.fx_count; ++e) stomped |= p.state.events.fx[e].kind == FxKind::Stomp;
    }
    CHECK(stomped);
    CHECK_EQ(p.player(1).alive, 0);
    CHECK_EQ(p.state.events.kills[0], 1);
    CHECK(p.player(0).velocity.y > fx_from_double(5.0));
}

KEYUMI_TEST(a_teammate_or_someone_untouchable_is_only_stood_on) {
    Platformer p;
    p.config.players[0].team = 0;
    p.config.players[1].team = 0;
    p.reset();
    p.place(1, 0.0, kFloorY + 0.45);
    p.place(0, 0.1, kFloorY + 2.0);
    p.step(40);
    CHECK_EQ(p.player(1).alive, 1);

    // Untouchable after a shield popped.
    Platformer q;
    q.place(1, 0.0, kFloorY + 0.45);
    q.place(0, 0.1, kFloorY + 2.0);
    q.player(1).shield_timer = 60;
    q.step(40);
    CHECK_EQ(q.player(1).alive, 1);
    CHECK_EQ(q.stomps_seen, 0);
    CHECK_EQ(q.clashes_seen, 0);
}

KEYUMI_TEST(coming_down_on_someone_dashing_throws_both_apart_unhurt) {
    // Past the dash's untouchable frames too: the whole dash is a clash.
    for (const int untouchable : {60, 0}) {
        Platformer p;
        p.config.players[1].dash_invulnerable = untouchable;
        p.config.players[1].dash_duration = 60;
        p.reset();
        p.place(1, 0.0, kFloorY + 0.45);
        p.place(0, 0.1, kFloorY + 2.0);
        p.inputs[1].buttons = kButtonDash;
        p.inputs[1].aim = kAngleQuarter * 3;  // into the floor, staying put
        for (int i = 0; i < 30 && p.clashes_seen == 0; ++i) p.step(1);
        CHECK_EQ(p.clashes_seen, 1);
        CHECK_EQ(p.stomps_seen, 0);
        CHECK_EQ(p.player(0).alive, 1);
        CHECK_EQ(p.player(1).alive, 1);
        CHECK_EQ(p.player(1).dash_timer, 0);  // knocked out of the dash
        CHECK(p.player(0).velocity.y > fx_from_double(5.0));
    }
}

KEYUMI_TEST(a_clash_off_a_dash_still_lets_you_jump_off_the_head) {
    Platformer p;
    p.config.players[1].dash_duration = 60;
    p.reset();
    p.place(1, 0.0, kFloorY + 0.45);
    p.place(0, 0.1, kFloorY + 2.0);
    p.inputs[1].buttons = kButtonDash;
    p.inputs[1].aim = kAngleQuarter * 3;
    for (int i = 0; i < 30 && p.clashes_seen == 0; ++i) p.step(1);
    CHECK_EQ(p.clashes_seen, 1);
    p.press(kButtonJump);
    p.step(1);
    CHECK_EQ(p.head_jumps_seen, 1);
    CHECK(p.player(0).velocity.y > p.rules().jump_speed);
}

KEYUMI_TEST(no_bounce_means_heads_are_only_stood_on) {
    Platformer p;
    p.config.players[0].stomp_bounce = 0;
    p.reset();
    p.place(1, 0.0, kFloorY + 0.45);
    p.place(0, 0.1, kFloorY + 2.0);
    p.step(40);
    CHECK_EQ(p.player(1).alive, 1);
}

KEYUMI_TEST(a_jump_just_after_a_stomp_goes_off_the_head_higher_than_a_jump) {
    // As coyote time forgives a late jump off a ledge: within the window,
    // off the head, faster than a jump, and the air jump kept.
    for (const int late : {1, 3, 5}) {
        Platformer p;
        p.over_a_head(2.0);
        CHECK(p.until_stomp() > 0);
        p.step(late - 1);
        p.press(kButtonJump);
        p.step(1);
        CHECK_EQ(p.head_jumps_seen, 1);
        CHECK(p.player().velocity.y > p.rules().jump_speed);
        CHECK_EQ(p.player().air_jumps_left, p.rules().air_jumps);
    }
    // Past the window it is an ordinary air jump.
    Platformer p;
    p.over_a_head(2.0);
    CHECK(p.until_stomp() > 0);
    p.step(p.rules().stomp_jump_window);
    p.press(kButtonJump);
    p.step(1);
    CHECK_EQ(p.head_jumps_seen, 0);
    CHECK_EQ(p.air_jumps_seen, 1);
    CHECK_EQ(p.player().air_jumps_left, p.rules().air_jumps - 1);
}

KEYUMI_TEST(a_jump_pressed_just_before_a_stomp_waits_to_go_off_the_head) {
    // Falling onto a head, an early press holds off the air jump, which would
    // rise away from the head, and goes off the head when the feet land.
    Platformer dry;
    dry.over_a_head(4.0);
    const int contact = dry.until_stomp();
    CHECK(contact > 4);
    for (const int early : {1, 3}) {
        Platformer p;
        p.over_a_head(4.0);
        p.step(contact - early - 1);
        p.press(kButtonJump);
        p.step(early + 1);
        CHECK_EQ(p.stomps_seen, 1);
        CHECK_EQ(p.head_jumps_seen, 1);
        CHECK_EQ(p.player().air_jumps_left, p.rules().air_jumps);
        CHECK(p.player().velocity.y > p.rules().jump_speed);
    }
    // Turned off, the same press spends the air jump and rises away.
    Platformer off;
    off.rules().stomp_jump_speed = 0;
    off.over_a_head(4.0);
    off.step(contact - 4);
    off.press(kButtonJump);
    off.step(4);
    CHECK_EQ(off.stomps_seen, 0);
    CHECK_EQ(off.player().air_jumps_left, off.rules().air_jumps - 1);
}

KEYUMI_TEST(a_stomp_gives_the_dash_back_and_ends_a_dash_into_the_head) {
    for (const int refill : {1, 0}) {
        Platformer p;
        p.rules().stomp_dash = refill;
        p.over_a_head(3.0);
        p.inputs[0].aim = kAngleQuarter * 3;  // straight down, onto it
        p.press(kButtonDash);
        CHECK(p.until_stomp(20) > 0);
        CHECK_EQ(p.player().dash_timer, 0);
        CHECK(p.player().velocity.y > 0);
        CHECK_EQ(p.player().air_dashes_left, refill ? p.rules().air_dashes : 0);
        CHECK_EQ(p.player().dash_lockout == 0, refill == 1);
    }
}

// ---- Walls, falling, and the top of a jump --------------------------------------

KEYUMI_TEST(pushing_into_a_wall_slides_down_it_slowly) {
    // Against the solid left edge, in the air.
    Platformer sliding;
    sliding.place(0, -15.55, 6.0);
    sliding.inputs[0].move_x = -1;
    sliding.step(40);
    CHECK_EQ(sliding.player().wall_side, -1);
    CHECK(-sliding.player().velocity.y <= sliding.rules().wall_slide_speed);

    Platformer falling;
    falling.place(0, -15.55, 6.0);
    falling.step(40);
    CHECK(-falling.player().velocity.y > sliding.rules().wall_slide_speed * 2);
}

KEYUMI_TEST(a_jump_against_a_wall_goes_up_and_away_from_it) {
    Platformer p;
    p.place(0, -15.55, 6.0);
    p.inputs[0].move_x = -1;
    p.step(10);
    CHECK_EQ(p.player().grounded, 0);
    p.press(kButtonJump);
    p.step(1);
    CHECK(p.player().velocity.y > fx_from_double(10.0));
    CHECK(p.player().velocity.x > fx_from_double(5.0));
    // Still pushing toward the wall, the push away holds for the lockout.
    p.step(p.rules().wall_jump_lockout - 2);
    CHECK(p.player().velocity.x > fx_from_double(5.0));
    CHECK(p.player().position.x > fx_from_double(-15.0));
}

KEYUMI_TEST(a_wall_jump_gives_the_air_dash_back) {
    for (const int refill : {1, 0}) {
        Platformer p;
        p.rules().wall_jump_dash = refill;
        p.rules().dash_cooldown = 0;
        p.reset();
        p.place(0, -15.55, 6.0);
        p.inputs[0].move_x = -1;
        p.step(10);
        p.player().air_dashes_left = 0;  // spent on the way to the wall
        p.press(kButtonJump);
        p.step(1);
        CHECK(p.player().velocity.x > fx_from_double(5.0));
        CHECK_EQ(p.player().air_dashes_left, refill ? p.rules().air_dashes : 0);
    }
}

KEYUMI_TEST(no_wall_jump_when_it_is_turned_off_or_there_is_no_wall) {
    Platformer off;
    off.rules().wall_jump_speed = 0;
    off.rules().air_jumps = 0;
    off.reset();
    off.place(0, -15.55, 6.0);
    off.inputs[0].move_x = -1;
    off.step(10);
    off.press(kButtonJump);
    off.step(1);
    CHECK(off.player().velocity.y < 0);

    Platformer open;
    open.place(0, 0.0, 6.0);
    open.step(10);
    CHECK_EQ(open.player().wall_side, 0);
}

KEYUMI_TEST(holding_down_while_falling_falls_faster) {
    Platformer plain;
    plain.place(0, 0.0, 8.0);
    plain.step(20);

    Platformer fast;
    fast.place(0, 0.0, 8.0);
    fast.inputs[0].move_y = -1;
    fast.step(20);
    CHECK(fast.player().velocity.y < plain.player().velocity.y);
    CHECK(fast.player().position.y < plain.player().position.y);
    // And past the usual cap, given the room.
    Platformer far;
    far.config.terminal_speed = fx_from_double(10.0);
    far.reset();
    far.place(0, 0.0, 8.0);
    far.inputs[0].move_y = -1;
    far.step(14);
    CHECK(-far.player().velocity.y > fx_from_double(10.0));
}

KEYUMI_TEST(a_held_jump_hangs_at_the_top) {
    const auto hang_frames = [](fx scale) {
        Platformer p;
        p.rules().apex_gravity_scale = scale;
        p.stand();
        p.press(kButtonJump);
        int frames = 0;
        for (int i = 0; i < 90; ++i) {
            p.step(1);
            if (p.player().grounded == 0 && fx_abs(p.player().velocity.y) < p.rules().apex_speed) ++frames;
        }
        return frames;
    };
    CHECK(hang_frames(fx_from_double(0.5)) > hang_frames(kFxOne));
}

KEYUMI_TEST_MAIN("movement")
