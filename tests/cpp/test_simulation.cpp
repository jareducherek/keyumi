// The tick's mechanics, read off the page in an open top-down arena: moving,
// dashing, swords and bows, parries, how a round ends, and the events a tick
// reports. The level, arrows, and pickups have their own files beside this
// one; all of them make up the test_simulation binary.

#include "simulation_harness.hpp"

using namespace keyumi;
using test::Harness;

KEYUMI_TEST(reset_places_players_facing_each_other) {
    Harness h;
    CHECK_EQ(h.state.tick, 0u);
    CHECK(!h.state.finished());
    CHECK_EQ(h.state.winner, -1);

    // Player 0 on the left facing right, player 1 mirrored.
    CHECK_EQ(h.player(0).position.x, -h.config.spawn_separation / 2);
    CHECK_EQ(h.player(0).position.y, 0);
    CHECK_EQ(h.player(1).position.x, h.config.spawn_separation / 2);
    CHECK_EQ(h.player(0).aim, 0);
    CHECK_EQ(h.player(1).aim, kAngleHalf);

    for (int i = 0; i < h.config.active_players(); ++i) {
        CHECK_EQ(h.player(i).hp, h.config.player(0).max_hp);
        CHECK_EQ(h.player(i).ammo, h.config.player(0).bow_max_ammo);
        CHECK_EQ(h.player(i).alive, 1);
        CHECK(h.player(i).sword_phase == SwordPhase::Idle);
    }
    CHECK_EQ(h.flying_arrows(), 0);
}

KEYUMI_TEST(idle_match_is_stationary) {
    Harness h;
    const Vec2 start = h.player(0).position;
    h.step(120);

    CHECK(h.player(0).position == start);
    CHECK_EQ(h.player(0).hp, h.config.player(0).max_hp);
    CHECK_EQ(h.state.tick, 120u);
    CHECK(!h.state.finished());
}

KEYUMI_TEST(movement_accelerates_to_top_speed) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.park_opponent();
    h.inputs[0].move_x = 1;

    h.step(60);
    // Velocity is stored per second, so it converges on move_speed itself.
    CHECK_NEAR(h.player(0).velocity.x, h.config.player(0).move_speed, 4);
    CHECK_EQ(h.player(0).velocity.y, 0);
    CHECK(h.player(0).position.x > 0);

    // Releasing the stick brings it back to a stop.
    h.inputs[0].move_x = 0;
    h.step(60);
    CHECK_EQ(h.player(0).velocity.x, 0);
}

KEYUMI_TEST(diagonals_are_not_faster_than_cardinals) {
    Harness straight;
    straight.place(0, 0.0, 0.0);
    straight.park_opponent();
    straight.inputs[0].move_x = 1;
    straight.step(60);
    const fx straight_distance = straight.player(0).position.length();

    Harness diagonal;
    diagonal.place(0, 0.0, 0.0);
    diagonal.park_opponent();
    diagonal.inputs[0].move_x = 1;
    diagonal.inputs[0].move_y = 1;
    diagonal.step(60);
    const fx diagonal_distance = diagonal.player(0).position.length();

    // Within a few thousandths of a unit over a full second of running.
    CHECK_NEAR(diagonal_distance, straight_distance, 300);
}

KEYUMI_TEST(players_stop_at_the_arena_wall) {
    Harness h;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.inputs[0].move_x = 1;
    h.inputs[0].move_y = 1;
    h.step(600);

    CHECK_EQ(h.player(0).position.x, h.config.arena_half_width - h.config.player(0).player_radius);
    CHECK_EQ(h.player(0).position.y, h.config.arena_half_height - h.config.player(0).player_radius);
    // Velocity into the wall is cancelled rather than left to accumulate.
    CHECK_EQ(h.player(0).velocity.x, 0);
    CHECK_EQ(h.player(0).velocity.y, 0);
}

KEYUMI_TEST(players_cannot_occupy_the_same_space) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.place(1, 0.1, 0.0);
    h.step(1);

    const fx separation = (h.player(1).position - h.player(0).position).length();
    const fx minimum = h.config.player(0).player_radius + h.config.player(0).player_radius;
    CHECK(separation >= minimum - 4);
}

KEYUMI_TEST(perfectly_stacked_players_are_separated) {
    Harness h;
    h.place(0, 2.0, 2.0);
    h.place(1, 2.0, 2.0);
    h.step(1);

    const fx separation = (h.player(1).position - h.player(0).position).length();
    CHECK(separation > 0);
}

KEYUMI_TEST(dash_outruns_running_and_then_locks_out) {
    Harness running;
    running.place(0, 0.0, 0.0);
    running.inputs[0].move_x = 1;
    running.step(running.config.player(0).dash_duration);
    const fx run_distance = running.player(0).position.x;

    Harness dashing;
    dashing.place(0, 0.0, 0.0);
    dashing.inputs[0].move_x = 1;
    dashing.inputs[0].buttons = kButtonDash;
    dashing.step(1);
    CHECK(dashing.player(0).dash_timer > 0);
    dashing.inputs[0].buttons = 0;
    dashing.step(dashing.config.player(0).dash_duration - 1);

    CHECK(dashing.player(0).position.x > run_distance);

    // Mashing the button during the lockout does nothing.
    dashing.inputs[0].buttons = kButtonDash;
    dashing.step(1);
    CHECK_EQ(dashing.player(0).dash_timer, 0);
    CHECK(dashing.player(0).dash_lockout > 0);

    // Once the lockout expires it is available again.
    dashing.inputs[0].buttons = 0;
    dashing.step(dashing.config.player(0).dash_cooldown + 1);
    dashing.inputs[0].buttons = kButtonDash;
    dashing.step(1);
    CHECK(dashing.player(0).dash_timer > 0);
}

KEYUMI_TEST(sword_follows_its_frame_data) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.place(1, 8.0, 0.0);  // out of reach, so the swing whiffs
    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;

    CHECK(h.player(0).sword_phase == SwordPhase::Startup);
    CHECK_EQ(h.state.events.swings_started[0], 1);

    // Startup occupies the configured number of frames after the press frame.
    h.step(h.config.player(0).sword_startup - 1);
    CHECK(h.player(0).sword_phase == SwordPhase::Startup);
    h.step(1);
    CHECK(h.player(0).sword_phase == SwordPhase::Active);

    h.step(h.config.player(0).sword_active - 1);
    CHECK(h.player(0).sword_phase == SwordPhase::Active);
    h.step(1);
    CHECK(h.player(0).sword_phase == SwordPhase::Recovery);

    h.step(h.config.player(0).sword_recovery);
    CHECK(h.player(0).sword_phase == SwordPhase::Idle);
    CHECK(h.player(0).sword_lockout > 0);
}

KEYUMI_TEST(sword_damages_once_per_swing) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.place(1, 1.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[1].aim = kAngleHalf;

    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;

    // Nothing lands during startup.
    h.step(h.config.player(0).sword_startup - 1);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);

    // The first active frame connects.
    h.step(1);
    CHECK(h.player(0).sword_phase == SwordPhase::Active);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp - h.config.player(0).sword_damage);
    CHECK_EQ(h.state.events.sword_hits[0], 1);

    // The rest of the active window cannot stack more damage.
    h.step(h.config.player(0).sword_active);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp - h.config.player(0).sword_damage);
}

KEYUMI_TEST(sword_misses_outside_its_arc) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.place(1, 0.0, 1.0);  // directly above
    h.inputs[0].aim = 0;   // swinging to the right
    h.inputs[1].aim = kAngleHalf;

    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;
    h.step(h.config.player(0).sword_total());

    // 90 degrees off-axis with a 100-degree arc means a half-arc of 50.
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
}

KEYUMI_TEST(sword_aim_latches_at_the_start_of_the_swing) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.place(1, 0.0, 1.0);
    h.inputs[0].aim = 0;
    h.inputs[1].aim = kAngleHalf;

    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;

    // Turning to face the target mid-swing must not drag the arc along.
    h.inputs[0].aim = kAngleQuarter;
    h.step(h.config.player(0).sword_total());

    CHECK_EQ(h.player(0).sword_aim, 0);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
}

KEYUMI_TEST(a_press_looses_a_full_arrow_at_once) {
    Harness h;
    h.flat_arena();
    h.fire_bow(0);

    CHECK_EQ(h.flying_arrows(), 1);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo - 1);
    CHECK_EQ(h.totals.arrows_fired[0], 1);
    CHECK_EQ(h.player(0).bow_timer, h.config.player(0).bow_cooldown);

    const Arrow* arrow = h.first_arrow();
    CHECK(arrow != nullptr);
    CHECK_EQ(arrow->damage, h.config.player(0).arrow_damage);
    CHECK_NEAR(arrow->velocity.length(), h.config.player(0).arrow_speed, 64);
}

KEYUMI_TEST(holding_shoot_fires_once) {
    Harness h;
    h.flat_arena();
    h.inputs[0].buttons = kButtonShoot;
    h.step(h.config.player(0).bow_cooldown * 3);
    CHECK_EQ(h.totals.arrows_fired[0], 1);
}

KEYUMI_TEST(bow_respects_its_cooldown_between_shots) {
    Harness h;
    h.flat_arena();
    h.fire_bow(0);
    h.step(h.config.player(0).bow_cooldown - 2);

    // Still cooling down: the press is ignored rather than held over.
    h.fire_bow(0);
    CHECK_EQ(h.totals.arrows_fired[0], 1);

    h.step(1);
    h.fire_bow(0);
    CHECK_EQ(h.totals.arrows_fired[0], 2);
}

KEYUMI_TEST(no_shot_mid_swing) {
    Harness h;
    h.flat_arena();
    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = kButtonShoot;
    h.step(1);

    CHECK_EQ(h.flying_arrows(), 0);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo);
}

KEYUMI_TEST(an_empty_quiver_fires_nothing) {
    Harness h;
    h.flat_arena();
    h.player(0).ammo = 0;
    h.fire_bow(0);
    CHECK_EQ(h.flying_arrows(), 0);
}

KEYUMI_TEST(ammo_regenerates_when_not_full) {
    Harness h;
    h.flat_arena();
    h.fire_bow(0);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo - 1);

    // An arrow in the air still counts against the quiver, so regeneration
    // counts from the frame it breaks.
    h.step(5);
    CHECK_EQ(h.player(0).ammo_timer, 0);
    CHECK(h.step_until([&] { return h.flying_arrows() == 0; }, 600));
    h.step(h.config.player(0).bow_regen - 1);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo - 1);
    h.step(1);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo);

    // A full quiver does not overflow.
    h.step(h.config.player(0).bow_regen * 2);
    CHECK_EQ(h.player(0).ammo, h.config.player(0).bow_max_ammo);
}

KEYUMI_TEST(arrows_travel_and_damage_the_opponent) {
    Harness h;
    h.flat_arena();
    h.fire_bow(0);

    h.step(120);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp - h.config.player(0).arrow_damage);
    CHECK_EQ(h.totals.arrow_hits[0], 1);
    // The arrow is consumed on impact.
    CHECK_EQ(h.flying_arrows(), 0);
}

KEYUMI_TEST(arrows_never_hit_their_owner) {
    Harness h;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.fire_bow(0);

    // Park the arrow on top of the shooter.
    for (Arrow& arrow : h.state.arrows) {
        if (arrow.active != 0) {
            arrow.position = h.player(0).position;
            arrow.velocity = Vec2();
        }
    }
    h.step(5);
    CHECK_EQ(h.player(0).hp, h.config.player(0).max_hp);
}

KEYUMI_TEST(fast_arrows_do_not_tunnel_through_players) {
    Harness h;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.place(1, 0.0, 6.0);

    // An arrow whose single-frame step jumps clean over the target: only a
    // swept test catches this.
    h.spawn_arrow(0, -5.0, 6.0, 600.0, 0.0);  // 10 units per frame

    h.step(1);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp - h.config.player(0).arrow_damage);
}

KEYUMI_TEST(arrows_expire_against_a_solid_wall) {
    Harness h;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.place(1, 0.0, 8.0);
    h.inputs[0].aim = 0;
    h.fire_bow(0);
    CHECK_EQ(h.flying_arrows(), 1);

    // Fired to the right with nobody in the way and no bounces configured.
    h.step(200);
    CHECK_EQ(h.flying_arrows(), 0);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
}

KEYUMI_TEST(a_parry_takes_the_arrow_into_a_quiver_with_room) {
    for (const ArrowKind kind : {ArrowKind::Normal, ArrowKind::Ricochet}) {
        Harness h;
        h.flat_arena();
        h.place(0, 0.0, 0.0);
        h.place(1, 6.0, 0.0);
        h.inputs[0].aim = 0;
        h.inputs[1].aim = kAngleHalf;
        h.player(1).ammo = 1;

        h.spawn_arrow(0, 1.0, 0.0, fx_to_float(h.config.player(0).arrow_speed), 0.0).kind = kind;
        h.inputs[1].buttons = kButtonSwing;
        h.step(1);
        h.inputs[1].buttons = 0;
        CHECK(h.step_until([&] { return h.totals.arrows_parried[1] > 0; }, 60));

        // Out of the air and into the quiver, a special arrow keeping its kind.
        CHECK_EQ(h.flying_arrows(), 0);
        CHECK_EQ(h.player(1).ammo, 2);
        CHECK_EQ(h.player(1).special_ammo, kind == ArrowKind::Normal ? 0 : 1);
        CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
        h.step(120);
        CHECK_EQ(h.player(0).hp, h.config.player(0).max_hp);
    }
}

KEYUMI_TEST(a_parry_with_a_full_quiver_deflects_the_arrow) {
    Harness h;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.place(1, 6.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[1].aim = kAngleHalf;  // player 1 faces the incoming shot
    CHECK_EQ(h.player(1).ammo, h.config.player(1).bow_max_ammo);

    h.spawn_arrow(0, 1.0, 0.0, fx_to_float(h.config.player(0).arrow_speed), 0.0);
    const fx incoming = h.first_arrow()->velocity.length();

    h.inputs[1].buttons = kButtonSwing;
    h.step(1);
    h.inputs[1].buttons = 0;

    // The blade goes live well before the arrow closes to contact range.
    CHECK(h.step_until([&] { return h.totals.arrows_parried[1] > 0; }, 60));
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);

    const Arrow* arrow = h.first_arrow();
    CHECK(arrow != nullptr);
    // Still in play, now travelling back along the swing and belonging to
    // the player who sent it there.
    CHECK_EQ(arrow->owner, 1);
    CHECK(arrow->velocity.x < 0);
    CHECK_NEAR(arrow->velocity.length(), fx_mul(incoming, h.config.player(0).parry_deflect_scale), 2048);
}

KEYUMI_TEST(a_deflected_arrow_can_kill_the_player_who_fired_it) {
    Harness h;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.place(1, 6.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[1].aim = kAngleHalf;

    h.spawn_arrow(0, 1.0, 0.0, fx_to_float(h.config.player(0).arrow_speed), 0.0);

    h.inputs[1].buttons = kButtonSwing;
    h.step(1);
    h.inputs[1].buttons = 0;
    h.step(120);

    // The shooter takes their own arrow, and the parrier is credited for it.
    CHECK_EQ(h.player(0).hp, h.config.player(0).max_hp - h.config.player(0).arrow_damage);
    CHECK_EQ(h.totals.damage_dealt[1], h.config.player(0).arrow_damage);
    CHECK_EQ(h.totals.arrow_hits[1], 1);
}

KEYUMI_TEST(a_deflected_arrow_keeps_its_original_damage) {
    Harness h;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.place(1, 6.0, 0.0);
    h.inputs[1].aim = kAngleHalf;

    // A weak shot, from a monster say, stays weak even when it is sent back.
    const std::int32_t weak = h.config.player(0).arrow_damage / 2;
    Arrow& arrow = h.spawn_arrow(0, 4.0, 0.0, 12.0, 0.0);
    arrow.damage = weak;

    h.inputs[1].buttons = kButtonSwing;
    h.step(1);
    h.inputs[1].buttons = 0;
    h.step(240);

    CHECK_EQ(h.totals.arrows_parried[1], 1);
    CHECK_EQ(h.player(0).hp, h.config.player(0).max_hp - weak);
}

KEYUMI_TEST(a_parrier_cannot_be_hit_by_the_arrow_they_just_returned) {
    Harness h;
    h.config.edit_players([](PlayerRules& rules) { rules.sword_startup = 0; });  // blade live on the frame it is swung
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.place(1, 6.0, 0.0);
    h.inputs[1].aim = kAngleHalf;

    // Close enough that the deflection happens almost on top of the parrier.
    h.spawn_arrow(0, 4.5, 0.0, fx_to_float(h.config.player(0).arrow_speed), 0.0);

    h.inputs[1].buttons = kButtonSwing;
    h.step(1);
    h.inputs[1].buttons = 0;
    h.step(20);

    CHECK_EQ(h.totals.arrows_parried[1], 1);
    // The arrow leaves from right beside the parrier; it must not clip them
    // on the way out.
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
}

KEYUMI_TEST(a_whiffed_swing_does_not_parry) {
    Harness h;
    h.flat_arena();
    h.place(0, 0.0, 0.0);
    h.place(1, 6.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[1].aim = 0;  // facing away from the shot

    h.spawn_arrow(0, 1.0, 0.0, fx_to_float(h.config.player(0).arrow_speed), 0.0);

    h.inputs[1].buttons = kButtonSwing;
    h.step(1);
    h.inputs[1].buttons = 0;
    h.step(30);

    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp - h.config.player(0).arrow_damage);
}

KEYUMI_TEST(round_ends_when_a_player_dies) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.place(1, 1.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[1].aim = kAngleHalf;
    h.player(1).hp = 1;

    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;
    h.step(h.config.player(0).sword_total());

    CHECK(h.state.finished());
    CHECK_EQ(h.state.winner, 0);
    CHECK_EQ(h.player(1).hp, 0);
    CHECK_EQ(h.player(1).alive, 0);

    // A finished match ignores further ticks.
    const std::uint32_t settled = h.state.tick;
    h.step(10);
    CHECK_EQ(h.state.tick, settled);
}

KEYUMI_TEST(timeout_awards_the_health_lead) {
    Harness h;
    h.config.round_time = 10;
    h.reset();
    h.player(1).hp = h.config.player(0).max_hp / 2;

    h.step(10);
    CHECK(h.state.finished());
    CHECK_EQ(h.state.winner, 0);
}

KEYUMI_TEST(timeout_with_equal_health_is_a_draw) {
    Harness h;
    h.config.round_time = 10;
    h.reset();

    h.step(10);
    CHECK(h.state.finished());
    CHECK_EQ(h.state.winner, -1);
}

KEYUMI_TEST(a_dash_can_be_untouchable_all_the_way) {
    Harness h;
    h.config.edit_players([](PlayerRules& rules) { rules.dash_invulnerable = rules.dash_duration; });
    h.reset();
    h.place(0, 0.0, 0.0);
    h.place(1, 1.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[1].aim = kAngleHalf;

    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;

    // Player 1 dashes through the active window.
    h.step(h.config.player(0).sword_startup - 1);
    h.inputs[1].buttons = kButtonDash;
    h.inputs[1].move_y = 1;
    h.step(1);
    h.inputs[1].buttons = 0;
    h.step(1);

    CHECK(h.player(1).dash_timer > 0);
    CHECK_EQ(h.player(1).hp, h.config.player(0).max_hp);
}

KEYUMI_TEST(tick_events_reset_every_frame) {
    Harness h;
    h.flat_arena();
    h.fire_bow(0);
    CHECK_EQ(h.state.events.arrows_fired[0], 1);

    h.step(1);
    CHECK_EQ(h.state.events.arrows_fired[0], 0);
}

KEYUMI_TEST(effect_events_carry_where_things_happened) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.place(1, 1.0, 0.0);
    h.inputs[0].aim = 0;
    h.inputs[1].aim = kAngleHalf;

    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;
    CHECK_EQ(h.state.events.fx_count, 1);
    CHECK(h.state.events.fx[0].kind == FxKind::SwordSwing);
    CHECK_EQ(h.state.events.fx[0].seat, 0);

    bool saw_hit = false;
    for (int frame = 0; frame < h.config.player(0).sword_total() && !saw_hit; ++frame) {
        h.step(1);
        for (int i = 0; i < h.state.events.fx_count; ++i) {
            const FxEvent& fx = h.state.events.fx[i];
            if (fx.kind != FxKind::SwordHit) continue;
            saw_hit = true;
            CHECK(fx.position == h.player(1).position);
            CHECK_EQ(fx.amount, h.config.player(0).sword_damage);
            CHECK_EQ(fx.detail, 1);
        }
    }
    CHECK(saw_hit);

    // Cleared with the rest of the tick's events.
    h.step(1);
    CHECK_EQ(h.state.events.fx_count, 0);
}

KEYUMI_TEST(a_kill_reports_a_death_event) {
    Harness h;
    h.place(0, 0.0, 0.0);
    h.place(1, 1.0, 0.0);
    h.inputs[0].aim = 0;
    h.player(1).hp = 1;

    h.inputs[0].buttons = kButtonSwing;
    h.step(1);
    h.inputs[0].buttons = 0;

    bool saw_death = false;
    for (int frame = 0; frame < h.config.player(0).sword_total() && !h.state.finished(); ++frame) {
        h.step(1);
        for (int i = 0; i < h.state.events.fx_count; ++i) {
            if (h.state.events.fx[i].kind == FxKind::Death) {
                saw_death = true;
                CHECK_EQ(h.state.events.fx[i].seat, 1);
                CHECK_EQ(h.state.events.fx[i].detail, 0);
            }
        }
    }
    CHECK(saw_death);
}

KEYUMI_TEST_MAIN("simulation")
