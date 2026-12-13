// Game modes: per-seat loadouts, teams, larger lobbies, and PvM stages.
//
// test_simulation covers the mechanics themselves in a plain duel. These
// cases check the settings that turn the same mechanics into different
// games: who carries what, who is on whose side, how many players there are,
// and monsters arriving in stages.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

struct Match {
    GameConfig config;
    GameState state;
    PlayerInput inputs[kMaxPlayers];
    TickEvents totals;
    int fx_count[32] = {};

    Match() {
        test::classic(config);
        config.pickup_interval = 0;
        config.gravity_arrow = 0;
        config.wrap_x = 0;
    }

    void reset(std::uint64_t seed = 1) {
        game_state_reset(state, config, seed);
        for (PlayerInput& input : inputs) input = PlayerInput{};
        totals = TickEvents{};
        for (int& count : fx_count) count = 0;
    }

    void step(int count = 1) {
        for (int i = 0; i < count; ++i) {
            simulate_tick(state, config, inputs);
            for (int p = 0; p < kMaxPlayers; ++p) {
                totals.damage_dealt[p] += state.events.damage_dealt[p];
                totals.damage_taken[p] += state.events.damage_taken[p];
                totals.swings_started[p] += state.events.swings_started[p];
                totals.arrows_fired[p] += state.events.arrows_fired[p];
                totals.sword_hits[p] += state.events.sword_hits[p];
                totals.kills[p] += state.events.kills[p];
            }
            for (int e = 0; e < state.events.fx_count; ++e) ++fx_count[static_cast<int>(state.events.fx[e].kind)];
        }
    }

    template <typename Predicate>
    bool step_until(Predicate predicate, int limit) {
        for (int frame = 0; frame < limit && !predicate(); ++frame) step(1);
        return predicate();
    }

    void place(int seat, double x, double y) {
        state.players[seat].position = Vec2(fx_from_double(x), fx_from_double(y));
        state.players[seat].velocity = Vec2();
    }

    void swing(int seat, angle_t aim) {
        inputs[seat].aim = aim;
        inputs[seat].buttons = kButtonSwing;
        step(1);
        inputs[seat].buttons = 0;
    }

    Arrow& arrow(int owner, double x, double y, double vx) {
        Arrow& shot = state.arrows[0];
        shot = Arrow{};
        shot.active = 1;
        shot.owner = static_cast<std::uint8_t>(owner);
        shot.life = 600;
        shot.damage = 20;
        shot.position = Vec2(fx_from_double(x), fx_from_double(y));
        shot.velocity = Vec2(fx_from_double(vx), 0);
        return shot;
    }

    int seen(FxKind kind) const { return fx_count[static_cast<int>(kind)]; }
};

// A grunt that walks in and claws, and an archer that keeps its distance.
void add_monsters(GameConfig& config) {
    const auto result = config_apply_text(
        "[ability.claw]\ntype = \"melee\"\nrange_max = 0.8\nreach = 1\ndamage = 15\nstartup = 24\nactive = 6\n"
        "recovery = 18\ncooldown = 40\n"
        "[ability.shot]\ntype = \"projectile\"\nrange_min = 2\nrange_max = 12\nspeed = 16\ndamage = 12\n"
        "startup = 24\nactive = 0\nrecovery = 18\ncooldown = 40\n"
        "[monster.grunt]\nhp = 30\nabilities = [\"claw\"]\n"
        "[monster.archer]\nhp = 20\nbrain = \"sniper\"\nabilities = [\"shot\"]\n",
        config);
    if (!result.ok) std::printf("      monsters: %s\n", result.errors.front().c_str());
}

int ability_damage(const GameConfig& config, int kind) { return config.ability_of(config.monster_kinds[kind], 0).damage; }

void pvm(Match& match, int stages) {
    // Monsters arrive at once here; portals have their own case.
    match.config.portal_time = 0;
    match.config.mode = kModePvm;
    add_monsters(match.config);
    match.config.stage_count = stages;
    for (int i = 0; i < stages; ++i) {
        match.config.stages[i] = StageRules{};
        match.config.stages[i].entry_count = 1;
        match.config.stages[i].entries[0] = StageEntry{0, 2, 10, 5};
    }
    match.config.stage_intermission = 30;
    match.config.monster_spawn_count = 1;
    match.config.monster_spawns[0] = Vec2(fx_from_double(10.0), 0);
}

int active_monsters(const GameState& state) { return monsters_alive(state); }

Monster& first_monster(GameState& state) {
    for (Monster& monster : state.monsters) {
        if (monster.active != 0) return monster;
    }
    return state.monsters[0];
}

}  // namespace

// ---------------------------------------------------------------------------
// Loadouts
// ---------------------------------------------------------------------------

KEYUMI_TEST(each_seat_starts_with_its_own_rules) {
    Match m;
    m.config.players[0].max_hp = 150;
    m.config.players[1].bow_max_ammo = 5;
    m.reset();
    CHECK_EQ(m.state.players[0].hp, 150);
    CHECK_EQ(m.state.players[1].hp, 100);
    CHECK_EQ(m.state.players[0].ammo, 3);
    CHECK_EQ(m.state.players[1].ammo, 5);
}

KEYUMI_TEST(a_player_without_a_sword_cannot_swing) {
    Match m;
    m.config.players[0].has_sword = 0;
    m.reset();
    m.place(0, 0.0, 0.0);
    m.place(1, 1.0, 0.0);
    m.swing(0, 0);
    m.step(30);
    CHECK_EQ(m.totals.swings_started[0], 0);
    CHECK_EQ(m.state.players[1].hp, m.config.player(1).max_hp);
}

KEYUMI_TEST(a_player_without_a_bow_cannot_shoot) {
    Match m;
    m.config.players[0].has_bow = 0;
    m.reset();
    m.inputs[0].buttons = kButtonShoot;
    m.step(60);
    CHECK_EQ(m.totals.arrows_fired[0], 0);
}

KEYUMI_TEST(a_player_without_a_dash_cannot_dash) {
    Match m;
    m.config.players[0].has_dash = 0;
    m.reset();
    m.inputs[0].move_x = 1;
    m.inputs[0].buttons = kButtonDash;
    m.step(1);
    CHECK_EQ(m.state.players[0].dash_timer, 0);
    CHECK_EQ(m.seen(FxKind::Dash), 0);
}

KEYUMI_TEST(sword_against_bow_plays_out) {
    // The two asymmetric kits really do fight each other to a result.
    Match m;
    test::top_down_pillars(m.config);  // the pillars
    m.config.gravity_arrow = fx_from_double(6.0);
    m.config.players[0].has_bow = 0;
    m.config.players[0].max_hp = 150;
    m.config.players[1].has_sword = 0;
    int decided = 0;
    std::int32_t swings = 0;
    std::int32_t shots = 0;
    for (std::uint64_t seed = 1; seed <= 6; ++seed) {
        m.reset(seed);
        ScriptedPolicy swordsman(0.9);
        ScriptedPolicy archer(0.9);
        swordsman.reset(seed);
        archer.reset(seed + 99);
        while (!m.state.finished()) {
            m.inputs[0] = swordsman.act(m.state, m.config, 0);
            m.inputs[1] = archer.act(m.state, m.config, 1);
            m.step(1);
        }
        decided += m.state.winner >= 0 ? 1 : 0;
        swings += m.totals.swings_started[0] + m.totals.swings_started[1];
        shots += m.totals.arrows_fired[0] + m.totals.arrows_fired[1];
        CHECK_EQ(m.totals.swings_started[1], 0);
        CHECK_EQ(m.totals.arrows_fired[0], 0);
    }
    std::printf("      %d of 6 decided, %d swings, %d shots\n", decided, swings, shots);
    CHECK(swings > 0);
    CHECK(shots > 0);
}

// ---------------------------------------------------------------------------
// Teams and lobbies
// ---------------------------------------------------------------------------

KEYUMI_TEST(eight_players_spawn_apart_and_all_take_part) {
    Match m;
    m.config.player_count = 8;
    m.reset();
    for (int a = 0; a < 8; ++a) {
        CHECK_EQ(m.state.players[a].present, 1);
        CHECK_EQ(m.state.players[a].alive, 1);
        for (int b = a + 1; b < 8; ++b) {
            const fx gap = shortest_delta(m.state.players[a].position, m.state.players[b].position, m.state.world).length();
            CHECK(gap > fx_from_double(4.0));
        }
    }
    // Everyone faces the middle.
    for (int seat = 0; seat < 8; ++seat) {
        const Vec2 facing = vec_from_angle(m.state.players[seat].aim);
        CHECK(facing.dot(-m.state.players[seat].position) > 0);
    }
}

KEYUMI_TEST(seats_past_the_player_count_are_absent) {
    Match m;
    m.config.player_count = 3;
    m.reset();
    CHECK_EQ(m.state.players[2].present, 1);
    CHECK_EQ(m.state.players[3].present, 0);
    CHECK_EQ(m.state.players[3].alive, 0);
}

KEYUMI_TEST(listed_spawn_points_are_used) {
    Match m;
    m.config.spawn_count = 2;
    m.config.spawns[0] = Vec2(fx_from_double(-3.0), fx_from_double(4.0));
    m.config.spawns[1] = Vec2(fx_from_double(3.0), fx_from_double(4.0));
    m.reset();
    CHECK(m.state.players[0].position == m.config.spawns[0]);
    CHECK(m.state.players[1].position == m.config.spawns[1]);
}

KEYUMI_TEST(a_free_for_all_draws_its_spawns_and_a_duel_keeps_them) {
    Match m;
    m.config.player_count = 4;
    m.config.spawn_count = 4;
    for (int i = 0; i < 4; ++i) m.config.spawns[i] = Vec2(fx_from_int(-6 + 4 * i), 0);
    int moved = 0;
    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        m.reset(seed);
        bool taken[4] = {};
        for (int seat = 0; seat < 4; ++seat) {
            const int slot = m.state.spawn_slot[seat];
            CHECK(slot >= 0 && slot < 4);
            CHECK(!taken[slot]);
            taken[slot] = true;
            CHECK(m.state.players[seat].position == m.config.spawns[slot]);
        }
        if (m.state.spawn_slot[0] != 0) ++moved;
    }
    CHECK(moved >= 8);

    // Two players, or teams, keep their own sides.
    m.config.player_count = 2;
    m.reset(5);
    CHECK_EQ(m.state.spawn_slot[0], 0);
    CHECK_EQ(m.state.spawn_slot[1], 1);
    m.config.player_count = 4;
    for (int seat = 0; seat < 4; ++seat) m.config.players[seat].team = seat % 2;
    m.reset(5);
    for (int seat = 0; seat < 4; ++seat) CHECK_EQ(m.state.spawn_slot[seat], seat);
}

KEYUMI_TEST(free_for_all_ends_with_one_left_standing) {
    Match m;
    m.config.player_count = 3;
    m.reset();
    m.state.players[1].alive = 0;
    m.step(1);
    CHECK(!m.state.finished());
    m.state.players[2].alive = 0;
    m.step(1);
    CHECK(m.state.finished());
    CHECK_EQ(m.state.winner, 0);
}

KEYUMI_TEST(a_team_wins_when_the_other_team_is_down) {
    Match m;
    m.config.player_count = 4;
    m.config.players[0].team = 0;
    m.config.players[1].team = 1;
    m.config.players[2].team = 0;
    m.config.players[3].team = 1;
    m.reset();
    m.state.players[0].alive = 0;  // team 0 still has seat 2
    m.state.players[1].alive = 0;
    m.step(1);
    CHECK(!m.state.finished());
    m.state.players[3].alive = 0;
    m.step(1);
    CHECK(m.state.finished());
    CHECK_EQ(m.state.winner, 0);
}

KEYUMI_TEST(a_team_timeout_counts_the_whole_team) {
    Match m;
    m.config.player_count = 3;
    m.config.round_time = 5;
    m.config.players[0].team = 0;
    m.config.players[1].team = 1;
    m.config.players[2].team = 1;
    m.reset();
    // Seat 0 has the single healthiest body, but team 1 has more between them.
    m.state.players[1].hp = 60;
    m.state.players[2].hp = 60;
    m.step(5);
    CHECK(m.state.finished());
    CHECK_EQ(m.state.winner, 1);
}

// ---------------------------------------------------------------------------
// Headhunters
// ---------------------------------------------------------------------------

void headhunters(Match& match, int kills) {
    match.config.kills_to_win = kills;
    match.config.respawn_time = 10;
    for (PlayerRules& rules : match.config.players) rules.max_hp = 1;
    match.reset();
}

KEYUMI_TEST(headhunters_scores_a_kill_and_brings_the_fallen_back) {
    Match m;
    headhunters(m, 2);
    m.place(0, -3.0, 0.0);
    m.place(1, 3.0, 0.0);
    m.arrow(0, 1.0, 0.0, 30.0);
    CHECK(m.step_until([&] { return m.state.players[1].alive == 0; }, 30));
    CHECK_EQ(m.state.scores[0], 1);
    CHECK_EQ(m.state.respawn_timers[1], 10);
    CHECK(!m.state.finished());

    // Back after its timer, away from the foe, and untouchable a moment.
    CHECK(m.step_until([&] { return m.state.players[1].alive != 0; }, 11));
    CHECK_EQ(m.seen(FxKind::Respawn), 1);
    CHECK(m.state.players[1].shield_timer > 0);
    CHECK(!m.state.finished());

    // The second kill takes the round.
    m.step(m.state.players[1].shield_timer + 1);
    m.place(0, -3.0, 0.0);
    m.place(1, 3.0, 0.0);
    m.arrow(0, 1.0, 0.0, 30.0);
    CHECK(m.step_until([&] { return m.state.finished(); }, 30));
    CHECK_EQ(m.state.winner, 0);
    CHECK_EQ(m.state.scores[0], 2);
}

KEYUMI_TEST(headhunters_takes_a_point_for_killing_yourself) {
    Match m;
    headhunters(m, 3);
    m.place(1, 3.0, 0.0);
    Arrow& bomb = m.arrow(1, 3.0, 0.0, 0.0);
    bomb.kind = ArrowKind::Explosive;
    bomb.life = 1;
    CHECK(m.step_until([&] { return m.state.players[1].alive == 0; }, 5));
    CHECK_EQ(m.state.scores[1], -1);
    CHECK_EQ(m.state.scores[0], 0);
}

KEYUMI_TEST(headhunters_on_the_clock_goes_to_the_most_kills) {
    Match m;
    m.config.round_time = 20;
    headhunters(m, 5);
    m.state.scores[1] = 2;
    m.state.scores[0] = 1;
    m.step(20);
    CHECK(m.state.finished());
    CHECK_EQ(m.state.winner, 1);
}

KEYUMI_TEST(headhunters_between_bots_reaches_its_kills) {
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/headhunters.toml", config, result));
    CHECK(result.ok);
    config.player_count = 3;
    int reached = 0;
    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
        GameState state;
        game_state_reset(state, config, seed);
        ScriptedPolicy bots[3] = {ScriptedPolicy(0.85), ScriptedPolicy(0.85), ScriptedPolicy(0.85)};
        for (int i = 0; i < 3; ++i) bots[i].reset(seed * 7 + static_cast<std::uint64_t>(i));
        while (!state.finished()) {
            PlayerInput inputs[kMaxPlayers] = {};
            for (int i = 0; i < 3; ++i) inputs[i] = bots[i].act(state, config, i);
            simulate_tick(state, config, inputs);
        }
        int best = 0;
        for (int i = 0; i < 3; ++i) best = std::max(best, state.scores[i]);
        if (best >= config.kills_to_win) ++reached;
        std::printf("      seed %llu: %d %d %d kills in %.0f s, winner %d\n", static_cast<unsigned long long>(seed),
                    state.scores[0], state.scores[1], state.scores[2], state.tick / 60.0, state.winner);
    }
    CHECK(reached >= 3);
}

KEYUMI_TEST(a_teammates_arrow_passes_through_without_friendly_fire) {
    Match m;
    m.config.player_count = 3;
    m.config.players[0].team = 0;
    m.config.players[1].team = 0;
    m.config.players[2].team = 1;
    m.reset();
    m.place(0, -10.0, 0.0);
    m.place(1, -2.0, 0.0);  // the ally, in the line of fire
    m.place(2, 6.0, 0.0);   // the enemy behind them
    m.arrow(0, -8.0, 0.0, 30.0);
    m.step(40);
    CHECK_EQ(m.state.players[1].hp, 100);
    CHECK_EQ(m.state.players[2].hp, 80);
}

KEYUMI_TEST(friendly_fire_lets_a_teammates_arrow_land) {
    Match m;
    m.config.player_count = 3;
    m.config.friendly_fire = 1;
    m.config.players[0].team = 0;
    m.config.players[1].team = 0;
    m.config.players[2].team = 1;
    m.reset();
    m.place(0, -10.0, 0.0);
    m.place(1, -2.0, 0.0);
    m.place(2, 6.0, 0.0);
    m.arrow(0, -8.0, 0.0, 30.0);
    m.step(40);
    CHECK_EQ(m.state.players[1].hp, 80);
    CHECK_EQ(m.state.players[2].hp, 100);
    // Hurting a teammate is never credited as damage dealt.
    CHECK_EQ(m.totals.damage_dealt[0], 0);
}

KEYUMI_TEST(a_swing_does_not_parry_a_teammates_arrow) {
    Match m;
    m.config.player_count = 3;
    m.config.players[0].team = 0;
    m.config.players[1].team = 0;
    m.config.players[2].team = 1;
    m.reset();
    m.place(0, -10.0, 0.0);
    m.place(1, 0.0, 0.0);
    m.place(2, 8.0, 0.0);
    m.arrow(0, -3.0, 0.0, 30.0);
    m.swing(1, kAngleHalf);
    m.step(30);
    CHECK_EQ(m.state.events.arrows_parried[1], 0);
    CHECK(m.state.players[2].hp < 100);
}

KEYUMI_TEST(a_cleaving_swing_hits_several_bodies) {
    Match m;
    m.config.player_count = 3;
    m.config.players[0].sword_max_targets = 2;
    m.reset();
    m.place(0, 0.0, 0.0);
    m.place(1, 1.2, 0.5);
    m.place(2, 1.2, -0.5);
    m.swing(0, 0);
    m.step(m.config.player(0).sword_total());
    CHECK_EQ(m.totals.sword_hits[0], 2);
    CHECK(m.state.players[1].hp < 100);
    CHECK(m.state.players[2].hp < 100);
}

KEYUMI_TEST(a_single_target_swing_stops_at_one) {
    Match m;
    m.config.player_count = 3;
    m.reset();
    m.place(0, 0.0, 0.0);
    m.place(1, 1.2, 0.5);
    m.place(2, 1.2, -0.5);
    m.swing(0, 0);
    m.step(m.config.player(0).sword_total());
    CHECK_EQ(m.totals.sword_hits[0], 1);
}

// ---------------------------------------------------------------------------
// PvM
// ---------------------------------------------------------------------------

KEYUMI_TEST(pvm_puts_every_player_on_one_team) {
    Match m;
    pvm(m, 1);
    m.config.player_count = 3;
    for (int seat = 0; seat < 3; ++seat) CHECK_EQ(m.config.team_of_player(seat), 0);
    CHECK_EQ(combatant_team(m.config, kMonsterIdBase), kTeamMonsters);
    CHECK(!can_hurt(m.config, 0, 1));
    CHECK(can_hurt(m.config, 0, kMonsterIdBase + 3));
    CHECK(!can_hurt(m.config, kMonsterIdBase, kMonsterIdBase + 1));
}

KEYUMI_TEST(a_stage_spawns_its_monsters_on_schedule) {
    Match m;
    pvm(m, 1);
    m.reset();
    // The stage starts on the first tick, and a delay counts from there.
    m.step(10);
    CHECK_EQ(active_monsters(m.state), 0);
    m.step(1);
    CHECK_EQ(active_monsters(m.state), 1);
    m.step(5);
    CHECK_EQ(active_monsters(m.state), 2);  // the second 5 later
    m.step(20);
    CHECK_EQ(active_monsters(m.state), 2);  // and no more
    CHECK_EQ(m.seen(FxKind::MonsterSpawned), 2);
    CHECK_EQ(m.seen(FxKind::StageStarted), 1);
}

KEYUMI_TEST(arrows_and_swords_kill_monsters_for_credit) {
    Match m;
    pvm(m, 1);
    m.reset();
    m.step(16);
    Monster& monster = first_monster(m.state);
    const int id = kMonsterIdBase + static_cast<int>(&monster - m.state.monsters);
    monster.position = Vec2(fx_from_double(1.0), 0);
    for (std::int32_t& cooldown : monster.cooldowns) cooldown = 1000;
    m.place(0, 0.0, 0.0);
    m.swing(0, 0);
    m.step(m.config.player(0).sword_total());
    // 50 sword damage against a 30 hp grunt.
    CHECK_EQ(monster.active, 0);
    CHECK_EQ(m.totals.kills[0], 1);
    CHECK_EQ(m.totals.damage_dealt[0], 30);
    (void)id;
}

KEYUMI_TEST(a_melee_monster_winds_up_and_then_strikes) {
    Match m;
    pvm(m, 1);
    m.config.stages[0].entries[0].count = 1;
    m.config.monster_spawns[0] = Vec2(fx_from_double(-4.0), 0);
    m.reset();
    // Player 0 stands still beside the spawn; player 1 is far away.
    m.place(1, 14.0, 8.0);
    CHECK(m.step_until([&] { return m.seen(FxKind::MonsterWindup) > 0; }, 200));
    CHECK_EQ(m.state.players[0].hp, 100);
    CHECK(m.step_until([&] { return m.state.players[0].hp < 100; }, 60));
    CHECK_EQ(m.state.players[0].hp, 100 - ability_damage(m.config, 0));
    CHECK(m.seen(FxKind::MonsterStrike) >= 1);
}

KEYUMI_TEST(a_ranged_monster_shoots_and_its_arrow_can_be_parried_back) {
    Match m;
    pvm(m, 1);
    m.config.stages[0].entries[0] = StageEntry{1, 1, 0, 0};  // one archer
    m.config.monster_spawns[0] = Vec2(fx_from_double(1.0), 0);
    m.reset();
    m.place(0, -6.0, 0.0);
    m.place(1, -14.0, 8.0);
    m.inputs[0].aim = 0;
    m.inputs[1].aim = 0;
    m.step(1);
    Monster& archer = first_monster(m.state);
    archer.position = Vec2(fx_from_double(1.0), 0);
    for (std::int32_t& cooldown : archer.cooldowns) cooldown = 0;

    CHECK(m.step_until([&] { return m.seen(FxKind::ArrowFired) > 0; }, 200));
    const Arrow* shot = nullptr;
    for (const Arrow& arrow : m.state.arrows) {
        if (arrow.active != 0) shot = &arrow;
    }
    CHECK(shot != nullptr);
    if (shot == nullptr) return;
    CHECK(shot->owner >= kMonsterIdBase);

    // Swing early enough that the blade is live by the time the shot arrives.
    const auto distance = [&] { return shortest_delta(m.state.players[0].position, shot->position, m.state.world).length(); };
    CHECK(m.step_until([&] { return shot->active == 0 || distance() < fx_from_double(3.2); }, 120));
    m.swing(0, 0);
    CHECK(m.step_until([&] { return shot->active == 0 || shot->owner == 0; }, 15));
    CHECK_EQ(static_cast<int>(shot->owner), 0);
    CHECK_EQ(m.state.players[0].hp, 100);
}

KEYUMI_TEST(clearing_a_stage_heals_revives_and_moves_on) {
    Match m;
    pvm(m, 2);
    m.config.player_count = 2;
    m.reset();
    m.state.players[1].alive = 0;
    m.state.players[1].hp = 0;
    m.state.players[0].hp = 40;
    m.step(16);
    for (Monster& monster : m.state.monsters) monster.active = 0;
    m.step(1);

    CHECK_EQ(m.seen(FxKind::StageCleared), 1);
    CHECK_EQ(m.state.stage.index, 1);
    CHECK(m.state.stage.intermission > 0);
    CHECK_EQ(m.state.players[0].hp, 40 + m.config.stage_heal);
    CHECK_EQ(m.state.players[1].alive, 1);
    CHECK_EQ(m.state.players[1].hp, m.config.player(1).max_hp / 2);

    // Nothing arrives during the intermission, then the next stage starts.
    m.step(m.config.stage_intermission - 1);
    CHECK_EQ(active_monsters(m.state), 0);
    CHECK(m.step_until([&] { return active_monsters(m.state) > 0; }, 40));
    CHECK_EQ(m.seen(FxKind::StageStarted), 2);
}

KEYUMI_TEST(clearing_every_stage_wins) {
    Match m;
    pvm(m, 1);
    m.reset();
    m.step(17);
    for (Monster& monster : m.state.monsters) monster.active = 0;
    m.step(1);
    CHECK(m.state.finished());
    CHECK_EQ(m.state.winner, 0);
}

// ---------------------------------------------------------------------------
// Rivals
// ---------------------------------------------------------------------------

void with_rival(Match& match, int stages) {
    pvm(match, stages);
    match.config.player_count = 2;
    match.config.rival_count = 1;
    match.config.rival_delay = 20;
    match.config.rival_shields = 1;
    match.reset();
}

KEYUMI_TEST(a_rival_comes_in_on_its_stage_for_the_monsters) {
    Match m;
    with_rival(m, 2);
    CHECK_EQ(m.config.party_size(), 1);
    CHECK(m.config.is_rival(1));
    CHECK_EQ(m.config.team_of_player(1), kTeamMonsters);
    CHECK(!can_hurt(m.config, 1, kMonsterIdBase));
    CHECK(can_hurt(m.config, 1, 0));

    // Its stage is the last: on the first it stays out.
    CHECK_EQ(m.state.players[1].present, 0);
    m.step(40);
    CHECK_EQ(m.state.players[1].present, 0);
    for (Monster& monster : m.state.monsters) monster.active = 0;
    m.step(1);
    CHECK_EQ(m.state.stage.index, 1);

    // The second stage begins, and it arrives a little after, shielded.
    CHECK(m.step_until([&] { return m.state.players[1].alive != 0; }, m.config.stage_intermission + 40));
    CHECK_EQ(m.seen(FxKind::Respawn), 1);
    CHECK_EQ(m.state.players[1].shield, 1);
}

KEYUMI_TEST(a_rival_comes_in_with_its_arrows_and_wings) {
    Match m;
    pvm(m, 1);
    m.config.player_count = 2;
    m.config.rival_count = 1;
    m.config.rival_delay = 5;
    m.config.rival_arrows = static_cast<int>(ArrowKind::Explosive);
    m.config.rival_wings = 1;
    m.reset();
    CHECK(m.step_until([&] { return m.state.players[1].alive != 0; }, 20));
    CHECK(m.state.players[1].special_kind == ArrowKind::Explosive);
    CHECK_EQ(m.state.players[1].special_ammo, m.config.player(1).bow_max_ammo);
    CHECK_EQ(m.state.players[1].wings, 1);
    // The party has neither.
    CHECK_EQ(m.state.players[0].wings, 0);
    CHECK(m.state.players[0].special_kind == ArrowKind::Normal);
}

KEYUMI_TEST(a_stage_is_not_cleared_while_its_rival_stands) {
    Match m;
    with_rival(m, 1);
    CHECK(m.step_until([&] { return m.state.players[1].alive != 0; }, 40));
    m.step(20);
    for (Monster& monster : m.state.monsters) monster.active = 0;
    m.step(5);
    CHECK(!m.state.finished());
    CHECK_EQ(m.seen(FxKind::StageCleared), 0);

    // Down, it stays down, and the stage is won.
    m.state.players[1].alive = 0;
    m.step(1);
    CHECK(m.state.finished());
    CHECK_EQ(m.state.winner, 0);
}

KEYUMI_TEST(a_standing_rival_is_not_a_player_left) {
    Match m;
    with_rival(m, 1);
    CHECK(m.step_until([&] { return m.state.players[1].alive != 0; }, 40));
    m.state.players[0].alive = 0;
    m.step(1);
    CHECK(m.state.finished());
    CHECK_EQ(m.state.winner, kTeamMonsters);
}

KEYUMI_TEST(scripted_bots_fight_a_rival_and_not_its_monsters) {
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/campaign/05_crypt_of_imps.toml", config, result));
    CHECK(result.ok);
    CHECK(config.rivals() > 0);
    int rival_kills = 0;
    int rivals_downed = 0;
    for (std::uint64_t seed = 1; seed <= 3; ++seed) {
        GameState state;
        game_state_reset(state, config, seed);
        std::vector<ScriptedPolicy> bots;
        for (int seat = 0; seat < config.active_players(); ++seat) {
            bots.emplace_back(config.is_rival(seat) ? static_cast<double>(fx_to_float(config.rival_skill)) : 0.9);
            bots.back().reset(seed * 5 + static_cast<std::uint64_t>(seat));
        }
        bool rival_came = false;
        for (int tick = 0; tick < 60 * 600 && !state.finished(); ++tick) {
            PlayerInput inputs[kMaxPlayers] = {};
            for (int seat = 0; seat < config.active_players(); ++seat) inputs[seat] = bots[static_cast<std::size_t>(seat)].act(state, config, seat);
            simulate_tick(state, config, inputs);
            const int rival = config.party_size();
            rival_came = rival_came || state.players[rival].alive != 0;
            for (int e = 0; e < state.events.fx_count; ++e) {
                const FxEvent& fx = state.events.fx[e];
                if (fx.kind != FxKind::Death) continue;
                if (fx.seat == rival) ++rivals_downed;
                if (fx.detail == rival && fx.seat < rival) ++rival_kills;
                // A rival never fells a monster.
                CHECK(!(fx.detail == rival && fx.seat >= kMaxPlayers));
            }
        }
        std::printf("      seed %llu: rival %s, %s\n", static_cast<unsigned long long>(seed), rival_came ? "came" : "never came",
                    state.winner == 0 ? "players won" : (state.winner == kTeamMonsters ? "monsters won" : "unfinished"));
    }
    std::printf("      the rival fell %d times and felled %d players\n", rivals_downed, rival_kills);
    CHECK(rivals_downed > 0);
}

KEYUMI_TEST(a_strong_bot_clears_the_trial_in_time) {
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/trials.toml", config, result));
    CHECK(result.ok);
    CHECK_EQ(config.active_players(), 1);
    int cleared = 0;
    for (std::uint64_t seed = 1; seed <= 5; ++seed) {
        GameState state;
        game_state_reset(state, config, seed);
        ScriptedPolicy bot(1.0);
        bot.reset(seed);
        while (!state.finished()) {
            PlayerInput inputs[kMaxPlayers] = {};
            inputs[0] = bot.act(state, config, 0);
            simulate_tick(state, config, inputs);
        }
        if (state.winner == 0) ++cleared;
        std::printf("      seed %llu: %s in %.1f s\n", static_cast<unsigned long long>(seed),
                    state.winner == 0 ? "cleared" : "out of time", state.tick / 60.0);
    }
    CHECK(cleared >= 3);
}

KEYUMI_TEST(losing_every_player_loses_to_the_monsters) {
    Match m;
    pvm(m, 1);
    m.reset();
    m.state.players[0].alive = 0;
    m.step(1);
    CHECK(!m.state.finished());
    m.state.players[1].alive = 0;
    m.step(1);
    CHECK(m.state.finished());
    CHECK_EQ(m.state.winner, kTeamMonsters);
}

KEYUMI_TEST(scripted_bots_can_clear_a_stage_together) {
    Match m;
    pvm(m, 2);
    m.config.round_time = 0;
    m.config.monster_spawn_count = 0;  // random clear spots
    int wins = 0;
    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
        m.reset(seed);
        ScriptedPolicy first(0.9);
        ScriptedPolicy second(0.9);
        first.reset(seed);
        second.reset(seed + 50);
        for (int tick = 0; tick < 6000 && !m.state.finished(); ++tick) {
            m.inputs[0] = first.act(m.state, m.config, 0);
            m.inputs[1] = second.act(m.state, m.config, 1);
            m.step(1);
        }
        wins += m.state.finished() && m.state.winner == 0 ? 1 : 0;
    }
    std::printf("      bots cleared both stages in %d of 4 runs\n", wins);
    CHECK(wins >= 3);
}

KEYUMI_TEST(monsters_walk_and_land_under_gravity) {
    Match m;
    pvm(m, 1);
    m.config.gravity_player = fx_from_double(30.0);
    m.config.wrap_y = 0;
    m.config.stages[0].entries[0].count = 1;
    // Clear of both players, so it lands on the floor rather than a head.
    m.config.monster_spawns[0] = Vec2(0, fx_from_double(4.0));
    m.reset();
    m.step(120);
    const Monster& grunt = first_monster(m.state);
    CHECK_EQ(grunt.active, 1);
    CHECK_EQ(grunt.grounded, 1);
    CHECK(grunt.position.y < fx_from_double(-8.0));
}

KEYUMI_TEST_MAIN("modes")

KEYUMI_TEST(a_monster_comes_out_of_a_portal_untouchable_until_it_is_through) {
    Match m;
    pvm(m, 1);
    m.config.portal_time = 30;
    m.reset();
    m.step(11);
    CHECK_EQ(active_monsters(m.state), 1);
    Monster& monster = first_monster(m.state);
    CHECK(monster.emerging > 0);
    const Vec2 arrived = monster.position;
    // A swing through it while it is coming out does nothing, and it does
    // not move.
    m.place(0, fx_to_float(monster.position.x) - 1.0f, fx_to_float(monster.position.y));
    m.swing(0, 0);
    m.step(m.config.player(0).sword_total());
    CHECK_EQ(monster.active, 1);
    CHECK(monster.position == arrived);
    // Through, it is a monster like any other.
    m.step(30);
    CHECK_EQ(monster.emerging, 0);
    m.swing(0, 0);
    m.step(m.config.player(0).sword_total());
    CHECK_EQ(monster.active, 0);
}
