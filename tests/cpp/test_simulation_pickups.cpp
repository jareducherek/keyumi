// Chests and what they hold, one-hit rules, and shields.

#include "simulation_harness.hpp"

using namespace keyumi;
using test::Harness;
using test::one_hit;
using test::saw_fx;

// ---------------------------------------------------------------------------
// Pickups
// ---------------------------------------------------------------------------

KEYUMI_TEST(pickups_spawn_as_a_mirrored_pair) {
    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        Harness h;
        test::top_down_pillars(h.config);  // the pillars
        h.config.pickup_interval = 5;
        h.reset(seed);
        h.step(5);

        const Pickup& first = h.state.pickups[0];
        const Pickup& second = h.state.pickups[1];
        CHECK_EQ(first.active, 1);
        CHECK_EQ(second.active, 1);
        CHECK(second.position == Vec2(-first.position.x, first.position.y));
        CHECK(first.kind == second.kind);
        CHECK(first.type == second.type);
        CHECK(first.kind != ArrowKind::Normal);
        CHECK(!overlaps_wall(first.position, h.config.pickup_radius, h.state.world));
    }
}

KEYUMI_TEST(chests_hold_arrows_shields_and_special_arrows) {
    int seen[4] = {};
    for (std::uint64_t seed = 1; seed <= 80; ++seed) {
        Harness h;
        h.config.pickup_interval = 5;
        h.reset(seed);
        h.step(5);
        CHECK_EQ(h.state.pickups[0].active, 1);
        ++seen[static_cast<int>(h.state.pickups[0].type)];
    }
    std::printf("      %d special arrows, %d shields, %d quivers, %d wings in 80 pairs\n", seen[0], seen[1], seen[2],
                seen[3]);
    for (const int count : seen) CHECK(count > 2);
}

KEYUMI_TEST(wings_beat_on_every_jump_in_the_air) {
    Harness h;
    h.config = GameConfig{};
    h.config.pickup_interval = 0;
    h.reset();
    h.park_opponent();
    // A chest of wings over the floor, walked into.
    h.place(0, -6.5, -5.0);
    Pickup& chest = h.state.pickups[0];
    chest.active = 1;
    chest.type = PickupType::Wings;
    chest.life = 600;
    chest.position = Vec2(fx_from_double(-6.1), fx_from_double(-5.0));
    h.step(1);
    CHECK_EQ(h.player(0).wings, 1);

    // In open air over the long ledge, a beat every eight frames holds a
    // body up, where without wings it falls to the ledge.
    const auto flight = [&](std::uint8_t wings) {
        h.place(0, -2.5, 5.0);
        h.player(0).wings = wings;
        h.player(0).grounded = 0;
        for (int beat = 0; beat < 10; ++beat) {
            h.inputs[0].buttons = kButtonJump;
            h.step(1);
            h.inputs[0].buttons = 0;
            h.step(7);
        }
        return h.player(0).position.y;
    };
    const fx with = flight(1);
    const fx without = flight(0);
    std::printf("      after ten beats: %.2f with wings, %.2f without\n", fx_to_float(with), fx_to_float(without));
    CHECK(with > fx_from_double(4.0));
    CHECK(with > without + fx_from_int(1));
}

KEYUMI_TEST(a_chest_falls_onto_what_is_below_and_waits) {
    Harness h;
    h.config = GameConfig{};
    h.config.pickup_interval = 0;
    h.reset();
    h.park_opponent();
    h.place(0, -6.5, -5.0);
    Pickup& chest = h.state.pickups[0];
    chest.active = 1;
    chest.type = PickupType::Shield;
    chest.life = 600;
    // Over the middle block of the pillars, whose top is at 2.5.
    chest.position = Vec2(0, fx_from_double(6.0));
    CHECK(h.step_until([&] { return h.state.tick > 10 && chest.velocity == Vec2(); }, 120));
    CHECK_EQ(chest.active, 1);
    CHECK(fx_abs(chest.position.y - fx_from_double(2.5) - h.config.pickup_radius) < fx_from_double(0.05));
    h.step(30);
    CHECK(chest.velocity == Vec2());
}

KEYUMI_TEST(a_quiver_chest_spills_arrows_to_pick_up) {
    Harness h;
    h.config = GameConfig{};
    h.config.pickup_interval = 0;
    h.reset();
    h.park_opponent();
    h.place(0, -6.5, -5.0);
    h.player(0).ammo = 0;
    Pickup& chest = h.state.pickups[0];
    chest.active = 1;
    chest.type = PickupType::Quiver;
    chest.life = 600;
    chest.position = Vec2(fx_from_double(-6.1), fx_from_double(-5.0));
    h.step(1);
    CHECK_EQ(chest.active, 0);
    int spilled = 0;
    for (const Arrow& arrow : h.state.arrows) {
        if (arrow.active != 0 && arrow.state == ArrowState::Loose) ++spilled;
    }
    CHECK_EQ(spilled, 3);
    // They fall back around the chest and are picked up from there.
    h.step(90);
    CHECK(h.player(0).ammo > 0);
}

KEYUMI_TEST(walking_onto_a_pickup_grants_its_arrows) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.park_opponent();
    Pickup& pickup = h.state.pickups[0];
    pickup.active = 1;
    pickup.kind = ArrowKind::Explosive;
    pickup.life = 600;
    pickup.position = Vec2(fx_from_double(2.0), 0);

    h.inputs[0].move_x = 1;
    CHECK(h.step_until([&] { return pickup.active == 0; }, 60));
    CHECK(h.player(0).special_kind == ArrowKind::Explosive);
    CHECK_EQ(h.player(0).special_ammo, h.config.pickup_charges);
    CHECK_EQ(h.totals.pickups_taken[0], 1);
}

KEYUMI_TEST(an_uncollected_pickup_expires) {
    Harness h;
    Pickup& pickup = h.state.pickups[0];
    pickup.active = 1;
    pickup.kind = ArrowKind::Ricochet;
    pickup.life = 5;
    pickup.position = Vec2(0, fx_from_double(6.0));
    h.step(4);
    CHECK_EQ(pickup.active, 1);
    h.step(1);
    CHECK_EQ(pickup.active, 0);
}

KEYUMI_TEST(the_nearer_player_takes_a_contested_pickup) {
    Harness h;
    h.place(0, -0.5, 0.0);
    h.place(1, 0.4, 0.0);
    Pickup& pickup = h.state.pickups[0];
    pickup.active = 1;
    pickup.kind = ArrowKind::Ricochet;
    pickup.life = 600;
    pickup.position = Vec2(fx_from_double(0.1), fx_from_double(0.3));
    h.step(1);

    CHECK_EQ(pickup.active, 0);
    CHECK_EQ(h.player(1).special_ammo, h.config.pickup_charges);
    CHECK_EQ(h.player(0).special_ammo, 0);
}

KEYUMI_TEST(the_next_pair_waits_until_the_field_is_empty) {
    Harness h;
    h.config.pickup_interval = 10;
    h.reset();
    h.step(10);
    CHECK_EQ(h.state.pickups[0].active, 1);

    // While a pair is out the clock is stopped, so nothing respawns over it.
    const std::int32_t timer = h.state.pickup_timer;
    h.step(50);
    CHECK_EQ(h.state.pickup_timer, timer);
}

KEYUMI_TEST(arrow_pool_exhaustion_is_survivable) {
    Harness h;
    h.config.player(0).bow_max_ammo = 1000;
    h.config.player(0).bow_cooldown = 0;
    h.config.arrow_lifetime = 100000;
    h.config.gravity_arrow = 0;
    h.reset();
    h.place(0, 0.0, 0.0);
    h.inputs[0].aim = kAngleQuarter;  // straight up, away from the opponent

    // Far more shots than the pool can hold; the simulation must stay sane.
    for (int shot = 0; shot < 200; ++shot) {
        h.fire_bow(0);
        h.step(1);
    }
    CHECK(h.flying_arrows() <= kMaxArrows);
    CHECK(!h.state.finished());
}

// ---------------------------------------------------------------------------
// One hit
// ---------------------------------------------------------------------------

KEYUMI_TEST(by_default_one_hit_ends_a_player) { CHECK_EQ(GameConfig{}.player(0).max_hp, 1); }

KEYUMI_TEST(under_one_hit_rules_the_weakest_arrow_kills_and_ends_the_round) {
    Harness h;
    h.flat_arena();
    one_hit(h);
    h.fire_bow(0);
    CHECK(h.step_until([&] { return h.player(1).alive == 0; }));
    CHECK_EQ(h.totals.kills[0], 1);
    CHECK(h.state.finished());
    CHECK_EQ(h.state.winner, 0);
}

KEYUMI_TEST(under_one_hit_rules_a_swing_kills) {
    Harness h;
    one_hit(h);
    h.place(0, 0.0, 0.0);
    h.place(1, 1.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;
    CHECK(h.step_until([&] { return h.player(1).alive == 0; }, h.config.player(0).sword_startup + 2));
    CHECK(h.state.finished());
}

KEYUMI_TEST(under_one_hit_rules_a_burst_kills) {
    Harness h;
    h.flat_arena();
    one_hit(h);
    h.player(0).special_kind = ArrowKind::Explosive;
    h.player(0).special_ammo = 1;
    h.fire_bow(0);
    CHECK(h.step_until([&] { return h.player(1).alive == 0; }));
    CHECK(saw_fx(h, FxKind::Explosion) || h.totals.kills[0] == 1);
}


// ---------------------------------------------------------------------------
// Shields
// ---------------------------------------------------------------------------

KEYUMI_TEST(a_shield_takes_one_hit_then_pops_and_leaves_its_bearer_untouchable_a_moment) {
    Harness h;
    h.flat_arena();
    h.config.edit_players([](PlayerRules& rules) {
        rules.max_hp = 1;
        rules.start_shield = 1;
    });
    h.reset();
    CHECK_EQ(h.player(1).shield, 1);
    h.place(0, -4.0, 0.0);
    h.place(1, 4.0, 0.0);
    h.spawn_arrow(0, 0.0, 0.0, 40.0, 0.0);
    bool popped = false;
    for (int i = 0; i < 30 && !popped; ++i) {
        h.step(1);
        popped = saw_fx(h, FxKind::ShieldBroke);
    }
    CHECK(popped);
    CHECK_EQ(h.player(1).alive, 1);
    CHECK_EQ(h.player(1).shield, 0);
    CHECK_EQ(h.player(1).shield_timer, h.config.player(1).shield_invulnerable);

    // A second arrow straight after passes harmlessly.
    h.spawn_arrow(0, 0.0, 0.0, 40.0, 0.0);
    h.step(10);
    CHECK_EQ(h.player(1).alive, 1);
    // Once the moment is over, the next one kills.
    h.step(h.config.player(1).shield_invulnerable);
    h.spawn_arrow(0, 0.0, 0.0, 40.0, 0.0);
    CHECK(h.step_until([&] { return h.player(1).alive == 0; }, 30));
}

KEYUMI_TEST(a_shield_takes_a_swing_too) {
    Harness h;
    h.config.edit_players([](PlayerRules& rules) {
        rules.max_hp = 1;
        rules.start_shield = 1;
    });
    h.reset();
    h.place(0, 0.0, 0.0);
    h.place(1, 1.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;
    h.step(h.config.player(0).sword_startup + h.config.player(0).sword_active);
    CHECK_EQ(h.player(1).alive, 1);
    CHECK_EQ(h.player(1).shield, 0);
}

KEYUMI_TEST(a_shield_pickup_gives_a_shield_to_whoever_holds_none) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.park_opponent();
    Pickup& pickup = h.state.pickups[0];
    pickup.active = 1;
    pickup.type = PickupType::Shield;
    pickup.life = 100;
    pickup.position = Vec2(fx_from_double(0.2), 0);
    h.step(1);
    CHECK_EQ(pickup.active, 0);
    CHECK_EQ(h.player(0).shield, 1);
    CHECK_EQ(h.player(0).special_ammo, 0);

    // Holding one already, another is left where it lies.
    Pickup& second = h.state.pickups[1];
    second = pickup;
    second.active = 1;
    h.step(1);
    CHECK_EQ(second.active, 1);
    CHECK_EQ(h.player(0).shield, 1);
}
