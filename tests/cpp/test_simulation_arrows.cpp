// Arrows in the tick: bouncing, special arrows, arrows meeting in the air,
// spent arrows to pick up again, and catching one with a dash.

#include "simulation_harness.hpp"

using namespace keyumi;
using test::Harness;
using test::saw_fx;

// ---------------------------------------------------------------------------
// Bouncing arrows
// ---------------------------------------------------------------------------

KEYUMI_TEST(arrows_do_not_bounce_by_default) {
    Harness h;
    h.flat_arena();
    CHECK_EQ(h.config.arrow_bounces, 0);
    h.place(0, 0.0, 0.0);
    h.park_opponent();

    h.spawn_arrow(0, 14.0, 4.0, 30.0, 0.0);
    h.step(20);
    CHECK_EQ(h.flying_arrows(), 0);
}

KEYUMI_TEST(a_bouncy_arrow_comes_off_the_wall) {
    Harness h;
    h.config.arrow_bounces = 2;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.park_opponent();

    h.spawn_arrow(0, 14.0, 4.0, 30.0, 0.0);
    h.step(10);

    const Arrow* arrow = h.first_arrow();
    CHECK(arrow != nullptr);
    CHECK_EQ(arrow->bounces, 1);
    CHECK(arrow->velocity.x < 0);                   // heading back
    CHECK_EQ(arrow->position.y, fx_from_double(4.0));  // tangential motion untouched
}

KEYUMI_TEST(a_bouncy_arrow_loses_speed_each_time) {
    Harness h;
    h.config.arrow_bounces = 3;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.park_opponent();

    h.spawn_arrow(0, 14.0, 4.0, 30.0, 0.0);
    const fx launch = h.first_arrow()->velocity.length();
    h.step(10);

    const Arrow* arrow = h.first_arrow();
    CHECK(arrow != nullptr);
    CHECK_NEAR(arrow->velocity.length(), fx_mul(launch, h.config.arrow_bounce_scale), 2048);
}

KEYUMI_TEST(a_bouncy_arrow_dies_once_its_bounces_run_out) {
    Harness h;
    h.config.arrow_bounces = 1;
    h.config.arrow_bounce_scale = kFxOne;  // no damping, so it keeps crossing
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.park_opponent();

    h.spawn_arrow(0, 0.0, 4.0, 60.0, 0.0);
    h.step(120);
    CHECK_EQ(h.flying_arrows(), 0);
}

KEYUMI_TEST(a_bounced_arrow_still_damages) {
    Harness h;
    h.config.arrow_bounces = 2;
    h.flat_arena();
    h.place(0, 0.0, 6.0);
    h.place(1, 8.0, 4.0);

    h.spawn_arrow(0, 14.0, 4.0, 30.0, 0.0);
    h.step(60);

    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp - h.config.player(0).arrow_damage);
}


// ---------------------------------------------------------------------------
// Special arrows
// ---------------------------------------------------------------------------

KEYUMI_TEST(a_release_spends_the_held_special_arrow_first) {
    Harness h;
    h.flat_arena();
    h.player(0).special_kind = ArrowKind::Ricochet;
    h.player(0).special_ammo = 1;
    h.fire_bow(0);

    const Arrow* arrow = h.first_arrow();
    CHECK(arrow != nullptr);
    CHECK(arrow->kind == ArrowKind::Ricochet);
    CHECK_EQ(arrow->bounces, h.config.ricochet_bounces);
    CHECK_EQ(h.player(0).special_ammo, 0);
    CHECK(h.player(0).special_kind == ArrowKind::Normal);
    // It still used an arrow from the quiver.
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo - 1);

    // The next one is plain again.
    h.step(h.config.player(0).bow_cooldown);
    h.fire_bow(0);
    int plain = 0;
    for (const Arrow& other : h.state.arrows) {
        if (other.active != 0 && other.kind == ArrowKind::Normal) ++plain;
    }
    CHECK_EQ(plain, 1);
}

KEYUMI_TEST(an_explosive_arrow_bursts_on_a_direct_hit) {
    Harness h;
    h.flat_arena();
    h.player(0).special_kind = ArrowKind::Explosive;
    h.player(0).special_ammo = 1;
    h.fire_bow(0);
    CHECK(h.first_arrow() != nullptr && h.first_arrow()->kind == ArrowKind::Explosive);

    bool burst = false;
    for (int frame = 0; frame < 120 && !burst; ++frame) {
        h.step(1);
        burst = saw_fx(h, FxKind::Explosion);
    }
    CHECK(burst);

    // Nearly the full burst, measured from the point of contact, and not the
    // arrow's draw damage on top of it.
    const std::int32_t taken = h.config.player(0).max_hp - h.player(1).hp;
    CHECK(taken > h.config.explosion_damage - 5);
    CHECK(taken <= h.config.explosion_damage);
    CHECK_EQ(h.flying_arrows(), 0);
}

KEYUMI_TEST(a_burst_falls_off_with_distance_and_spares_its_owner_somewhat) {
    Harness h;
    h.flat_arena();
    h.place(0, 1.5, 0.0);   // the owner, further out
    h.place(1, -0.9, 0.0);  // the victim, close

    Arrow& arrow = h.spawn_arrow(0, 0.0, 0.0, 0.0, 0.0);
    arrow.kind = ArrowKind::Explosive;
    arrow.bounces = 0;
    arrow.life = 1;  // goes off on the next tick where it sits
    h.step(1);

    const std::int32_t victim = h.config.player(0).max_hp - h.player(1).hp;
    const std::int32_t owner = h.config.player(0).max_hp - h.player(0).hp;
    CHECK(victim > 0);
    CHECK(owner > 0);
    CHECK(victim > owner);
    CHECK(owner < h.config.explosion_damage / 2);
    // Hurting yourself is never credited as damage dealt.
    CHECK_EQ(h.totals.damage_dealt[0], victim);
    CHECK_EQ(h.totals.damage_taken[0], owner);
}

KEYUMI_TEST(a_burst_out_of_reach_does_nothing) {
    Harness h;
    h.flat_arena();
    h.place(0, -10.0, 0.0);
    h.place(1, 3.0, 0.0);  // edge distance 2.55, beyond the 2.2 radius

    Arrow& arrow = h.spawn_arrow(0, 0.0, 0.0, 0.0, 0.0);
    arrow.kind = ArrowKind::Explosive;
    arrow.life = 1;
    h.step(1);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
}

KEYUMI_TEST(an_explosive_arrow_bursts_against_a_wall) {
    Harness h;
    test::top_down_pillars(h.config);  // the pillars
    h.flat_arena();
    h.place(0, -10.0, 0.0);
    h.place(1, 1.6, 0.0);  // behind the pillar, but inside the burst

    Arrow& arrow = h.spawn_arrow(0, -3.0, 0.0, 30.0, 0.0);
    arrow.kind = ArrowKind::Explosive;
    arrow.bounces = 0;

    CHECK(h.step_until([&] { return h.flying_arrows() == 0; }, 60));
    CHECK(h.player(1).hp < h.config.player(0).max_hp);
}

// ---------------------------------------------------------------------------
// Arrows meeting
// ---------------------------------------------------------------------------

// Two arrows flying at each other along y = 3, clear of both players, from
// quivers that do not refill, so knocked-down arrows stay to be picked up.
void head_on(Harness& h) {
    h.config.edit_players([](PlayerRules& rules) { rules.bow_regen = 0; });
    h.flat_arena();
    h.place(0, -9.0, -5.0);
    h.place(1, 9.0, -5.0);
    Arrow& left = h.spawn_arrow(0, -4.0, 3.0, 30.0, 0.0);
    left.life = 600;
    Arrow& right = h.state.arrows[1];
    right = left;
    right.owner = 1;
    right.position = Vec2(fx_from_double(4.0), fx_from_double(3.0));
    right.velocity = Vec2(fx_from_double(-30.0), 0);
}

KEYUMI_TEST(arrows_that_meet_knock_each_other_down) {
    Harness h;
    head_on(h);
    // Closing at a unit a frame, far faster than they are wide.
    CHECK(h.step_until([&] { return h.state.arrows[0].state != ArrowState::Flying; }, 20));
    CHECK(h.state.arrows[0].state == ArrowState::Loose);
    CHECK(h.state.arrows[1].state == ArrowState::Loose);
    CHECK(fx_abs(h.state.arrows[0].position.x) < fx_from_double(1.0));
    CHECK_EQ(h.player(0).alive, 1);
    CHECK_EQ(h.player(1).alive, 1);
}

KEYUMI_TEST(arrows_pass_each_other_with_clashing_off) {
    Harness h;
    h.config.arrow_clash = 0;
    head_on(h);
    // Past where they would have met, at x = 0 after eight frames.
    h.step(12);
    CHECK(h.state.arrows[0].state == ArrowState::Flying);
    CHECK(h.state.arrows[0].position.x > fx_from_double(1.5));
}

KEYUMI_TEST(a_bomb_arrow_met_in_the_air_bursts) {
    Harness h;
    head_on(h);
    h.state.arrows[1].kind = ArrowKind::Explosive;
    int bursts = 0;
    for (int frame = 0; frame < 20 && bursts == 0; ++frame) {
        h.step(1);
        for (int e = 0; e < h.state.events.fx_count; ++e) bursts += h.state.events.fx[e].kind == FxKind::Explosion;
    }
    CHECK_EQ(bursts, 1);
    CHECK_EQ(h.state.arrows[1].active, 0);
    CHECK(h.state.arrows[0].state == ArrowState::Loose);
}


// ---------------------------------------------------------------------------
// Arrows to pick up
// ---------------------------------------------------------------------------

namespace {

// The default quiver, which never refills by itself.
void spent_arrows(Harness& h) {
    h.config.edit_players([](PlayerRules& rules) { rules.bow_regen = GameConfig{}.player(0).bow_regen; });
    h.reset();
}

int resting_arrows(const Harness& h) {
    int count = 0;
    for (const Arrow& arrow : h.state.arrows) count += arrow.resting() ? 1 : 0;
    return count;
}

const Arrow* first_resting(const Harness& h) {
    for (const Arrow& arrow : h.state.arrows) {
        if (arrow.resting()) return &arrow;
    }
    return nullptr;
}

}  // namespace

KEYUMI_TEST(by_default_spent_arrows_do_not_come_back) {
    CHECK_EQ(GameConfig{}.player(0).bow_regen, 0);
    Harness h;
    h.flat_arena();
    spent_arrows(h);
    h.place(1, -15.0, -8.0);
    h.inputs[0].aim = kAngleHalf / 2;  // up and away from everyone
    h.fire_bow(0);
    h.step(600);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo - 1);
}

KEYUMI_TEST(an_arrow_sticks_in_the_wall_it_hits_and_is_picked_up_again) {
    Harness h;
    h.flat_arena();
    spent_arrows(h);
    h.place(0, 12.0, 0.0);
    h.place(1, -12.0, -6.0);
    h.inputs[0].aim = 0;  // at the solid right edge
    h.fire_bow(0);
    CHECK(h.step_until([&] { return h.flying_arrows() == 0; }, 60));
    const Arrow* stuck = first_resting(h);
    CHECK(stuck != nullptr);
    if (stuck == nullptr) return;
    CHECK(stuck->state == ArrowState::Stuck);
    CHECK(stuck->position.x > fx_from_double(15.7));
    CHECK(stuck->velocity.x > 0);  // still pointing the way it flew
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo - 1);

    // It stays put, and walking into it puts it back in the quiver.
    const Vec2 where = stuck->position;
    h.step(120);
    CHECK(first_resting(h) != nullptr && first_resting(h)->position == where);
    h.inputs[0].move_x = 1;
    CHECK(h.step_until([&] { return resting_arrows(h) == 0; }, 120));
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo);
}

KEYUMI_TEST(a_full_quiver_leaves_an_arrow_lying) {
    Harness h;
    h.flat_arena();
    spent_arrows(h);
    h.place(0, 0.0, 0.0);
    h.place(1, -12.0, -6.0);
    Arrow& arrow = h.spawn_arrow(0, 0.0, 0.0, 0.0, 0.0);
    arrow.state = ArrowState::Loose;
    h.step(30);
    CHECK_EQ(resting_arrows(h), 1);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo);
    // With room, the same spot gives it up.
    h.player(0).ammo = 1;
    h.step(1);
    CHECK_EQ(resting_arrows(h), 0);
    CHECK_EQ(h.player(0).ammo, 2);
}

KEYUMI_TEST(an_arrow_that_hits_a_body_drops_where_it_stood_and_falls) {
    Harness h;
    h.config.gravity_player = fx_from_double(30.0);
    h.config.wrap_y = 0;
    spent_arrows(h);
    h.place(0, -4.0, -8.55);
    h.place(1, 4.0, -8.55);
    h.step(5);
    // Straight across, fast, so it arrives before it falls far.
    h.spawn_arrow(0, -2.0, -8.3, 40.0, 0.0);
    CHECK(h.step_until([&] { return h.flying_arrows() == 0; }, 30));
    CHECK(h.player(1).hp < h.config.player(1).max_hp);  // hurt, not killed: a mode with health
    const Arrow* dropped = first_resting(h);
    CHECK(dropped != nullptr);
    if (dropped == nullptr) return;
    CHECK(dropped->state == ArrowState::Loose);
    CHECK(fx_abs(dropped->position.x - h.player(1).position.x) < fx_from_double(1.0));
    // It comes to rest on the floor.
    h.step(60);
    CHECK(first_resting(h) != nullptr);
    if (first_resting(h) == nullptr) return;
    CHECK(first_resting(h)->position.y < fx_from_double(-8.7));
    CHECK(first_resting(h)->velocity == Vec2());
}

KEYUMI_TEST(a_fallen_player_spills_their_quiver) {
    Harness h;
    h.config.gravity_player = fx_from_double(30.0);
    h.config.wrap_y = 0;
    h.config.edit_players([](PlayerRules& rules) { rules.max_hp = 1; });
    spent_arrows(h);
    h.place(0, -4.0, -8.55);
    h.place(1, 4.0, -8.55);
    h.step(5);
    CHECK_EQ(h.player(1).ammo, 3);
    h.spawn_arrow(0, -2.0, -8.3, 40.0, 0.0);
    CHECK(h.step_until([&] { return h.player(1).alive == 0; }, 30));
    CHECK_EQ(h.player(1).ammo, 0);
    // Their three, and the one that killed them, would be four lying about:
    // the ground holds only three, so one broke as they fell.
    CHECK_EQ(resting_arrows(h), 3);
    for (const Arrow& arrow : h.state.arrows) {
        if (arrow.resting()) CHECK(arrow.state == ArrowState::Loose);
    }
}

KEYUMI_TEST(the_ground_holds_only_three_arrows) {
    // Four arrows stick in the far wall one after another; the fourth
    // landing breaks one already stuck, so three lie there, never more.
    Harness h;
    h.flat_arena();
    spent_arrows(h);
    h.place(0, 12.0, 0.0);
    h.place(1, -12.0, -6.0);
    h.player(0).ammo = 4;
    h.inputs[0].aim = 0;  // at the solid right edge
    for (int shot = 0; shot < 4; ++shot) {
        h.fire_bow(0);
        CHECK(h.step_until([&] { return h.flying_arrows() == 0; }, 60));
        CHECK(resting_arrows(h) <= 3);
        h.step(h.config.player(0).bow_cooldown);
    }
    CHECK_EQ(resting_arrows(h), 3);
}

KEYUMI_TEST(a_refilling_quiver_leaves_nothing_lying_about) {
    // The harness's quivers refill by themselves: arrows break where they
    // would have stuck or dropped, and a fallen player spills nothing.
    Harness h;
    h.config.edit_players([](PlayerRules& rules) { rules.max_hp = 1; });
    h.flat_arena();
    h.place(0, -4.0, 0.0);
    h.place(1, 4.0, 0.0);
    h.inputs[0].aim = kAngleQuarter;  // up, into the ceiling
    h.fire_bow(0);
    CHECK(h.step_until([&] { return h.flying_arrows() == 0; }, 120));
    CHECK_EQ(resting_arrows(h), 0);

    h.inputs[0].aim = 0;  // at player 1, with a full quiver
    h.step(h.config.player(0).bow_cooldown);
    h.fire_bow(0);
    CHECK(h.step_until([&] { return h.player(1).alive == 0; }, 60));
    h.step(30);
    CHECK_EQ(resting_arrows(h), 0);
    CHECK_EQ(h.player(1).ammo, 0);
}

KEYUMI_TEST(with_pickups_off_spent_arrows_break_and_the_quiver_stays_short) {
    // No refill and nothing picked up, as the trials play: an arrow breaks
    // where it would have stuck, and a fallen player spills nothing.
    Harness h;
    h.config.edit_players([](PlayerRules& rules) {
        rules.max_hp = 1;
        rules.arrow_pickup = 0;
    });
    spent_arrows(h);
    h.flat_arena();
    h.place(0, -4.0, 0.0);
    h.place(1, 4.0, 0.0);
    h.inputs[0].aim = kAngleQuarter;  // up, into the ceiling
    h.fire_bow(0);
    CHECK(h.step_until([&] { return h.flying_arrows() == 0; }, 120));
    CHECK_EQ(resting_arrows(h), 0);

    h.inputs[0].aim = 0;  // at player 1
    h.step(h.config.player(0).bow_cooldown);
    h.fire_bow(0);
    CHECK(h.step_until([&] { return h.player(1).alive == 0; }, 60));
    h.step(300);
    CHECK_EQ(resting_arrows(h), 0);
    CHECK_EQ(h.player(1).ammo, 0);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo - 2);
}

KEYUMI_TEST(a_quiver_chest_tops_up_a_refilling_quiver) {
    Harness h;
    h.flat_arena();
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
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo);
    CHECK_EQ(resting_arrows(h), 0);
}

KEYUMI_TEST(a_full_pool_makes_room_by_taking_an_arrow_lying_about) {
    Harness h;
    h.flat_arena();
    spent_arrows(h);
    for (Arrow& arrow : h.state.arrows) {
        arrow = Arrow{};
        arrow.active = 1;
        arrow.owner = 1;
        arrow.state = ArrowState::Stuck;
        arrow.position = Vec2(fx_from_double(-15.9), fx_from_double(8.0));
        arrow.velocity = Vec2(-kFxOne, 0);
    }
    h.place(1, -12.0, -6.0);
    h.inputs[0].aim = kAngleHalf / 2;
    h.fire_bow(0);
    CHECK_EQ(h.flying_arrows(), 1);
}

// ---------------------------------------------------------------------------
// Catching
// ---------------------------------------------------------------------------

namespace {

// Player 0 dashes right into an arrow of player 1's coming the other way,
// fired `lead` frames before the dash, and the round runs on for a while.
// One hit kills, and the dash has the default catching and untouchable frames.
void dash_into_an_arrow(Harness& h, int ammo, int lead) {
    const PlayerRules defaults = GameConfig{}.player(0);
    h.config.edit_players([&](PlayerRules& rules) {
        rules.max_hp = 1;
        rules.dash_catch = defaults.dash_catch;
        rules.dash_invulnerable = defaults.dash_invulnerable;
    });
    h.reset();
    h.place(0, 0.0, 0.0);
    h.place(1, 12.0, 0.0);
    h.player(0).ammo = ammo;
    h.spawn_arrow(1, 4.0, 0.0, -30.0, 0.0);
    h.step(lead);
    h.inputs[0].move_x = 1;
    h.inputs[0].buttons = kButtonDash;
    h.step(1);
    h.inputs[0].buttons = 0;
    h.inputs[0].move_x = 0;
}

int caught(const Harness& h) {
    int count = 0;
    for (int i = 0; i < h.state.events.fx_count; ++i) count += h.state.events.fx[i].kind == FxKind::ArrowCaught;
    return count;
}

}  // namespace

KEYUMI_TEST(a_dash_into_an_arrow_catches_it) {
    Harness h;
    h.flat_arena();
    dash_into_an_arrow(h, 1, 2);
    int seen = caught(h);
    for (int i = 0; i < 10 && h.player(0).ammo == 1; ++i) {
        h.step(1);
        seen += caught(h);
    }
    CHECK_EQ(seen, 1);
    CHECK_EQ(h.player(0).alive, 1);
    CHECK_EQ(h.player(0).ammo, 2);
    CHECK_EQ(h.flying_arrows(), 0);
}

KEYUMI_TEST(arrows_in_the_air_fill_a_refilling_quiver_for_catching) {
    // Two in the quiver and one of its own still flying make a full three.
    Harness h;
    h.flat_arena();
    dash_into_an_arrow(h, 2, 2);
    Arrow& own = h.state.arrows[5];
    own = h.state.arrows[0];
    own.owner = 0;
    own.position = Vec2(fx_from_double(-14.0), fx_from_double(-8.0));
    own.velocity = Vec2();
    int seen = caught(h);
    for (int i = 0; i < 10; ++i) {
        h.step(1);
        seen += caught(h);
    }
    CHECK_EQ(seen, 0);
    CHECK_EQ(h.player(0).ammo, 2);
}

KEYUMI_TEST(a_full_quiver_dashes_through_an_arrow_without_catching_it) {
    Harness h;
    h.flat_arena();
    dash_into_an_arrow(h, 3, 2);
    h.step(10);
    CHECK_EQ(h.player(0).alive, 1);
    CHECK_EQ(h.player(0).ammo, 3);
    CHECK_EQ(h.flying_arrows(), 1);  // through and gone on its way
}

KEYUMI_TEST(a_dash_too_early_is_hit_by_the_arrow) {
    // Dashing toward it from far off: by the time they meet, the catching
    // and untouchable frames are spent.
    Harness h;
    h.flat_arena();
    h.config.edit_players([](PlayerRules& rules) { rules.dash_duration = 20; });
    dash_into_an_arrow(h, 1, 0);
    h.place(1, 14.0, 6.0);
    h.state.arrows[0].position = Vec2(fx_from_double(13.0), 0);
    h.step(30);
    CHECK_EQ(h.player(0).alive, 0);
}
