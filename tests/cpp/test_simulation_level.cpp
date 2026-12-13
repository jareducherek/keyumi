// The level in the tick: gravity, wrapping edges, and interior walls.

#include "simulation_harness.hpp"

using namespace keyumi;
using test::Harness;
using test::saw_fx;

// ---------------------------------------------------------------------------
// Gravity
// ---------------------------------------------------------------------------

KEYUMI_TEST(arrows_fall_as_they_fly) {
    Harness h;
    h.config.wrap_x = 0;
    h.config.wrap_y = 0;
    h.reset();
    h.place(0, -10.0, 0.0);
    h.park_opponent();
    h.inputs[0].aim = 0;  // dead level
    h.fire_bow(0);

    const fx launch_height = h.first_arrow()->position.y;
    h.step(30);

    const Arrow* arrow = h.first_arrow();
    CHECK(arrow != nullptr);
    CHECK(arrow->position.y < launch_height);
    CHECK(arrow->velocity.y < 0);
    // It also kept going forward; gravity bends the path, it does not stop it.
    CHECK(arrow->position.x > fx_from_double(-10.0));
}

KEYUMI_TEST(a_slower_arrow_falls_further_over_the_same_ground) {
    // Measured by distance travelled, not by time. Every arrow falls at the
    // same rate per second; what makes a slow bow lob and a fast one shoot
    // flat is how long the slower arrow spends covering the same ground.
    const auto drop_over_six_units = [](double speed) {
        Harness h;
        h.config.player(0).arrow_speed = fx_from_double(speed);
        h.config.wrap_x = 0;
        h.config.wrap_y = 0;
        h.reset();
        h.place(0, -14.0, 6.0);
        h.park_opponent();
        h.inputs[0].aim = 0;
        h.fire_bow(0);

        const fx start = h.first_arrow()->position.y;
        h.step_until(
            [&] {
                const Arrow* arrow = h.first_arrow();
                return arrow == nullptr || arrow->position.x > fx_from_double(-8.0);
            },
            400);

        const Arrow* arrow = h.first_arrow();
        CHECK(arrow != nullptr);
        return arrow != nullptr ? start - arrow->position.y : fx{0};
    };

    CHECK(drop_over_six_units(12.0) > drop_over_six_units(26.0));
}

KEYUMI_TEST(players_ignore_gravity_by_default) {
    Harness h;
    CHECK_EQ(h.config.gravity_player, 0);
    h.place(0, 0.0, 5.0);
    h.park_opponent();
    h.step(120);

    CHECK_EQ(h.player(0).position.y, fx_from_double(5.0));
    CHECK_EQ(h.player(0).grounded, 0);
}

KEYUMI_TEST(player_gravity_drops_them_onto_the_floor) {
    Harness h;
    h.config.gravity_player = fx_from_double(30.0);
    h.config.wrap_y = 0;
    h.reset();
    h.place(0, 0.0, 8.0);
    h.park_opponent();
    h.step(180);

    const fx floor = -(h.config.arena_half_height - h.config.player(0).player_radius);
    CHECK_EQ(h.player(0).position.y, floor);
    CHECK_EQ(h.player(0).grounded, 1);
    CHECK_EQ(h.player(0).velocity.y, 0);
}

KEYUMI_TEST(under_gravity_steering_only_moves_you_sideways) {
    Harness h;
    h.config.gravity_player = fx_from_double(30.0);
    h.config.wrap_y = 0;
    h.reset();
    h.place(0, 0.0, 0.0);
    h.park_opponent();

    // Holding up must not let a player fly.
    h.inputs[0].move_y = 1;
    h.step(60);
    CHECK(h.player(0).position.y < 0);

    // Holding sideways still works, and lands them on the floor moving.
    h.inputs[0].move_y = 0;
    h.inputs[0].move_x = 1;
    h.step(60);
    CHECK(h.player(0).position.x > 0);
    CHECK_EQ(h.player(0).grounded, 1);
}

KEYUMI_TEST(a_dash_still_lifts_you_against_gravity) {
    Harness h;
    h.config.gravity_player = fx_from_double(30.0);
    h.config.wrap_y = 0;
    h.reset();
    h.place(0, 0.0, -5.0);
    h.park_opponent();

    const fx before = h.player(0).position.y;
    h.inputs[0].move_y = 1;
    h.inputs[0].buttons = kButtonDash;
    h.step(1);
    h.inputs[0].buttons = 0;
    h.step(h.config.player(0).dash_duration - 1);

    // An upward dash leaves the ground as well as a jump does.
    CHECK(h.player(0).position.y > before);
}

KEYUMI_TEST(gravity_never_exceeds_terminal_speed) {
    Harness h;
    h.config.gravity_player = fx_from_double(90.0);
    h.config.terminal_speed = fx_from_double(12.0);
    h.config.wrap_y = 1;  // nothing to land on, so it falls forever
    h.reset();
    h.place(0, 0.0, 0.0);
    h.park_opponent();
    h.step(600);

    CHECK(-h.player(0).velocity.y <= h.config.terminal_speed + 64);
}

// ---------------------------------------------------------------------------
// Wrap-around
// ---------------------------------------------------------------------------

KEYUMI_TEST(players_wrap_across_the_seam) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.park_opponent();
    CHECK(h.config.wrap_x != 0);

    h.inputs[0].move_x = 1;
    h.step(600);

    // Having run far past the right edge, the player is somewhere legal.
    CHECK(h.player(0).position.x >= -h.config.arena_half_width);
    CHECK(h.player(0).position.x < h.config.arena_half_width);
    // And is still moving, rather than having been stopped by a wall.
    CHECK(h.player(0).velocity.x > 0);
}

KEYUMI_TEST(a_non_wrapping_axis_still_walls) {
    Harness h;
    CHECK_EQ(h.config.wrap_y, 0);
    h.place(0, 0.0, 0.0);
    h.park_opponent();

    h.inputs[0].move_y = 1;
    h.step(300);
    CHECK_EQ(h.player(0).position.y, h.config.arena_half_height - h.config.player(0).player_radius);
}

KEYUMI_TEST(distance_across_the_seam_is_the_short_way) {
    GameConfig config;
    test::classic(config);
    const Vec2 left(fx_from_double(-15.5), 0);
    const Vec2 right(fx_from_double(15.5), 0);

    // 1 unit apart through the seam, 31 units apart the long way.
    const Vec2 delta = shortest_delta(left, right, world_from_config(config));
    CHECK_NEAR(delta.length(), fx_from_double(1.0), 64);
    CHECK(delta.x < 0);  // the short way is to the left
}

KEYUMI_TEST(the_sword_reaches_across_the_seam) {
    Harness h;
    h.place(0, 15.8, 0.0);
    h.place(1, -15.8, 0.0);  // 0.4 units away through the seam
    h.inputs[0].aim = 0;     // swinging toward the edge
    h.inputs[1].aim = kAngleHalf;

    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;
    h.step(h.config.player(0).sword_total());

    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp - h.config.player(0).sword_damage);
}

KEYUMI_TEST(an_arrow_hits_through_the_seam) {
    Harness h;
    h.config.gravity_arrow = 0;
    h.reset();
    h.place(0, 10.0, 0.0);
    h.place(1, -14.0, 0.0);

    // Fired right, off the edge, and around onto a target near the left wall.
    h.spawn_arrow(0, 14.0, 0.0, 30.0, 0.0);
    h.step(30);

    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp - h.config.player(0).arrow_damage);
}

KEYUMI_TEST(players_separate_across_the_seam) {
    Harness h;
    h.place(0, 15.9, 0.0);
    h.place(1, -15.9, 0.0);  // overlapping through the seam
    h.step(1);

    const fx separation = shortest_delta(h.player(0).position, h.player(1).position, h.state.world).length();
    CHECK(separation >= h.config.player(0).player_radius * 2 - 64);
}


// ---------------------------------------------------------------------------
// Interior walls
// ---------------------------------------------------------------------------

KEYUMI_TEST(the_default_level_is_symmetric_left_right) {
    // The observation mirror reflects a right-side seat's world left to
    // right, and pickups spawn mirrored left to right, so a wall without a
    // partner would hand one seat a different map. Shipped maps claim their symmetries and test_maps holds
    // them to it; this is the level a ruleset plays on without one.
    const GameConfig config;
    const World world = world_from_config(config);
    const auto walls = arena_walls(world);
    CHECK(!walls.empty());
    for (const WallBox& box : walls) {
        bool reflected = false;
        for (const WallBox& other : walls) {
            if (other.half == box.half && other.center == Vec2(-box.center.x, box.center.y)) reflected = true;
        }
        CHECK(reflected);
    }
}

KEYUMI_TEST(spawns_are_clear_of_the_default_level) {
    const GameConfig config;
    GameState state;
    game_state_reset(state, config, 1);
    for (int seat = 0; seat < config.active_players(); ++seat) {
        CHECK(!overlaps_wall(state.players[seat].position, config.player(seat).player_radius, state.world));
    }
}

KEYUMI_TEST(players_cannot_walk_through_a_wall) {
    Harness h;
    test::top_down_pillars(h.config);  // central pillar, half-width 0.5
    h.reset();
    h.place(0, -3.0, 0.0);
    h.park_opponent();
    h.inputs[0].move_x = 1;
    h.step(120);

    const fx face = -(fx_from_double(0.5) + h.config.player(0).player_radius);
    CHECK(h.player(0).position.x <= face + 8);
    CHECK(h.player(0).position.x >= face - fx_from_double(0.05));
    CHECK(!overlaps_wall(h.player(0).position, h.config.player(0).player_radius - 64, h.state.world));
}

KEYUMI_TEST(an_arrow_stops_at_an_interior_wall) {
    Harness h;
    test::top_down_pillars(h.config);  // the pillars
    h.flat_arena();
    h.place(0, -6.0, 0.0);
    h.place(1, 5.0, 0.0);  // behind the central pillar

    h.spawn_arrow(0, -4.0, 0.0, 30.0, 0.0);
    CHECK(h.step_until([&] { return h.flying_arrows() == 0; }, 60));
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
}

KEYUMI_TEST(a_ricochet_arrow_comes_off_an_interior_wall) {
    Harness h;
    test::top_down_pillars(h.config);  // the pillars
    h.flat_arena();
    h.place(0, -10.0, 6.0);
    h.place(1, 10.0, -6.0);

    Arrow& arrow = h.spawn_arrow(0, -4.0, 0.0, 30.0, 0.0);
    arrow.kind = ArrowKind::Ricochet;
    arrow.bounces = h.config.ricochet_bounces;

    bool bounced = false;
    for (int frame = 0; frame < 30 && !bounced; ++frame) {
        h.step(1);
        bounced = saw_fx(h, FxKind::WallBounce);
    }
    CHECK(bounced);

    const Arrow* after = h.first_arrow();
    CHECK(after != nullptr);
    CHECK(after->velocity.x < 0);
    CHECK_EQ(after->bounces, h.config.ricochet_bounces - 1);
    // Left clear of the pillar's face rather than inside it.
    CHECK(!overlaps_wall(after->position, h.config.arrow_radius, h.state.world));
}

KEYUMI_TEST(a_player_behind_a_wall_is_safe_even_from_a_fast_arrow) {
    Harness h;
    test::top_down_pillars(h.config);  // the pillars
    h.flat_arena();
    h.place(0, -10.0, 0.0);
    h.place(1, 1.2, 0.0);  // just past the pillar's far face

    h.spawn_arrow(0, -1.5, 0.0, 300.0, 0.0);  // 5 units in one frame
    h.step(1);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
}
