// Monsters as data: abilities, locomotion styles, brains, and stage waves.
//
// Each case builds its monsters from config text, the way modes do, so the
// tests exercise the data path as well as the behavior.

#include <cstdint>
#include <cstring>
#include <string>

#include "keyumi/brains.hpp"
#include "keyumi/config_io.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/replay_scan.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

const char* kKit =
    "[ability.claw]\ntype = \"melee\"\nrange_max = 0.8\nreach = 1\narc = 120\ndamage = 15\nstartup = 10\n"
    "active = 4\nrecovery = 6\ncooldown = 60\n[ability.volley]\ntype = \"projectile\"\nrange_min = 0\n"
    "range_max = 20\ncount = 5\nspread = 10\nspeed = 12\ndamage = 8\nstartup = 6\nactive = 0\n"
    "recovery = 6\ncooldown = 90\n[ability.shot]\ntype = \"projectile\"\nrange_min = 2\nrange_max = 14\n"
    "speed = 18\ndamage = 10\nstartup = 12\nactive = 0\nrecovery = 8\ncooldown = 40\n[ability.slam]\n"
    "type = \"slam\"\nrange_max = 1\nreach = 1.5\ndamage = 20\nstartup = 8\nactive = 3\nrecovery = 8\n"
    "cooldown = 90\n[ability.pounce]\ntype = \"lunge\"\nrange_min = 1\nrange_max = 6\nspeed = 18\n"
    "damage = 18\nstartup = 6\nactive = 12\nrecovery = 10\ncooldown = 90\n[ability.call]\n"
    "type = \"summon\"\nsummon = \"bat\"\ncount = 2\nsummon_cap = 3\nrange_max = 20\nstartup = 6\n"
    "active = 0\nrecovery = 4\ncooldown = 30\n[monster.grunt]\nabilities = [\"claw\"]\n[monster.box]\n"
    "hitbox = \"box\"\nradius = 0.1\nhalf_width = 0.8\nhalf_height = 0.4\nabilities = [\"claw\"]\n"
    "[monster.turret]\nlocomotion = \"still\"\nbrain = \"turret\"\nhitbox = \"box\"\nhalf_width = 0.5\n"
    "half_height = 0.5\nabilities = [\"volley\"]\n[monster.sniper]\nbrain = \"sniper\"\n"
    "abilities = [\"shot\"]\n[monster.brute]\nabilities = [\"slam\"]\n[monster.wolf]\nbrain = \"swarm\"\n"
    "move_speed = 6\nabilities = [\"pounce\", \"claw\"]\n[monster.bat]\nlocomotion = \"hover\"\n"
    "brain = \"swarm\"\nradius = 0.3\nhp = 10\nabilities = [\"claw\"]\n[monster.caller]\n"
    "brain = \"support\"\nabilities = [\"call\"]\n[monster.slime]\nlocomotion = \"hop\"\nmove_speed = 8\n"
    "hop_interval = 30\ncontact_damage = 7\n[monster.imp]\nlocomotion = \"hover\"\n"
    "brain = \"skirmisher\"\nflee_health = 0.5\nabilities = [\"shot\", \"claw\"]\n";

struct Arena {
    GameConfig config;
    GameState state;
    PlayerInput inputs[kMaxPlayers];
    int fx_count[32] = {};

    // The level and match settings go before the shared kit, stages after it.
    explicit Arena(const std::string& top = "", const std::string& sections = "") {
        const std::string text = top + kKit + sections;
        test::classic(config);
        config.mode = kModePvm;
        config.pickup_interval = 0;
        config.gravity_arrow = 0;
        config.wrap_x = 0;
        config.round_time = 0;
        const auto result = config_apply_text(text, config);
        for (const std::string& error : result.errors) std::printf("      config: %s\n", error.c_str());
        CHECK(result.ok);
        game_state_reset(state, config, 1);
        // Players parked far apart unless a case moves them.
        place_player(0, -12.0, 0.0);
        place_player(1, 12.0, 7.0);
    }

    void place_player(int seat, double x, double y) {
        state.players[seat].position = Vec2(fx_from_double(x), fx_from_double(y));
        state.players[seat].velocity = Vec2();
    }

    // Puts a monster of `kind` at (x, y) and returns its slot.
    int spawn(const char* kind, double x, double y) {
        const int index = config.find_monster_kind(kind);
        CHECK(index >= 0);
        for (int slot = 0; slot < kMaxMonsters; ++slot) {
            Monster& monster = state.monsters[slot];
            if (monster.active != 0) continue;
            monster = Monster{};
            monster.active = 1;
            monster.kind = static_cast<std::uint8_t>(index);
            monster.hp = config.monster_kinds[index].full_health();
            monster.position = Vec2(fx_from_double(x), fx_from_double(y));
            return slot;
        }
        return -1;
    }

    Monster& monster(int slot) { return state.monsters[slot]; }

    // Steps with the built-in brains.
    void step(int count = 1) {
        for (int i = 0; i < count; ++i) {
            simulate_tick(state, config, inputs);
            count_fx();
        }
    }

    // Steps with every monster told exactly what to do, as a host would.
    void step_with(const MonsterInput& order, int count = 1) {
        for (int i = 0; i < count; ++i) {
            MonsterInput orders[kMaxMonsters];
            for (int slot = 0; slot < kMaxMonsters; ++slot) {
                orders[slot] = order;
                for (int m = 0; m < kBrainMemory; ++m) orders[slot].memory[m] = state.monsters[slot].memory[m];
            }
            simulate_tick(state, config, inputs, orders);
            count_fx();
        }
    }

    void count_fx() {
        for (int e = 0; e < state.events.fx_count; ++e) ++fx_count[static_cast<int>(state.events.fx[e].kind)];
    }

    int seen(FxKind kind) const { return fx_count[static_cast<int>(kind)]; }

    int arrows() const {
        int count = 0;
        for (const Arrow& arrow : state.arrows) count += arrow.active != 0 ? 1 : 0;
        return count;
    }
};

MonsterInput use(int slot_1_based, angle_t aim) {
    MonsterInput input;
    input.ability = static_cast<std::uint8_t>(slot_1_based);
    input.aim = aim;
    return input;
}


}  // namespace

// ---------------------------------------------------------------------------
// Abilities
// ---------------------------------------------------------------------------

KEYUMI_TEST(a_melee_ability_winds_up_then_lands_in_its_arc) {
    Arena a;
    const int grunt = a.spawn("grunt", 0.0, 0.0);
    a.place_player(0, 1.2, 0.0);   // in front
    a.place_player(1, -1.2, 0.0);  // behind
    a.monster(grunt).cooldowns[0] = 0;

    a.step_with(use(1, 0));
    CHECK(a.monster(grunt).phase == MonsterPhase::Startup);
    CHECK_EQ(a.seen(FxKind::MonsterWindup), 1);
    a.step_with(MonsterInput{}, 8);
    CHECK_EQ(a.state.players[0].hp, 100);  // still winding up
    a.step_with(MonsterInput{}, 3);
    CHECK_EQ(a.state.players[0].hp, 85);
    CHECK_EQ(a.state.players[1].hp, 100);  // outside the arc
    a.step_with(MonsterInput{}, 20);
    CHECK_EQ(a.state.players[0].hp, 85);  // once per use
    CHECK(a.monster(grunt).phase == MonsterPhase::Idle);
    CHECK(a.monster(grunt).cooldowns[0] > 0);
}

KEYUMI_TEST(an_ability_waits_out_its_cooldown) {
    Arena a;
    const int grunt = a.spawn("grunt", 0.0, 0.0);
    a.monster(grunt).cooldowns[0] = 5;
    a.step_with(use(1, 0));
    CHECK(a.monster(grunt).phase == MonsterPhase::Idle);
    a.step_with(use(1, 0), 5);
    CHECK(a.monster(grunt).phase == MonsterPhase::Startup);
}

KEYUMI_TEST(a_volley_fans_its_shots_around_the_facing) {
    Arena a;
    const int turret = a.spawn("turret", 0.0, 0.0);
    a.monster(turret).cooldowns[0] = 0;
    a.step_with(use(1, kAngleQuarter), 7);
    CHECK_EQ(a.arrows(), 5);
    // Symmetric about straight up, the middle shot dead on.
    fx leftmost = 0;
    fx rightmost = 0;
    int straight = 0;
    for (const Arrow& arrow : a.state.arrows) {
        if (arrow.active == 0) continue;
        CHECK(arrow.owner == kMonsterIdBase + turret);
        CHECK(arrow.velocity.y > 0);
        leftmost = fx_min(leftmost, arrow.velocity.x);
        rightmost = fx_max(rightmost, arrow.velocity.x);
        straight += fx_abs(arrow.velocity.x) < 64 ? 1 : 0;
    }
    CHECK_EQ(straight, 1);
    CHECK_NEAR(leftmost, -rightmost, 64);
}

KEYUMI_TEST(a_slam_hits_all_around_the_body) {
    Arena a;
    const int brute = a.spawn("brute", 0.0, 0.0);
    a.monster(brute).cooldowns[0] = 0;
    a.place_player(0, 1.6, 0.0);
    a.place_player(1, -1.6, 0.0);
    a.step_with(use(1, 0), 12);
    CHECK_EQ(a.state.players[0].hp, 80);
    CHECK_EQ(a.state.players[1].hp, 80);
}

KEYUMI_TEST(a_lunge_drives_forward_and_hits_what_it_meets) {
    Arena a;
    const int wolf = a.spawn("wolf", -3.0, 0.0);
    a.monster(wolf).cooldowns[0] = 0;
    a.place_player(0, 0.0, 0.0);
    a.step_with(use(1, 0), 20);
    CHECK(a.monster(wolf).position.x > fx_from_double(-2.0));
    CHECK_EQ(a.state.players[0].hp, 82);
}

KEYUMI_TEST(a_summon_calls_allies_up_to_its_cap) {
    Arena a;
    const int caller = a.spawn("caller", 0.0, 0.0);
    a.monster(caller).cooldowns[0] = 0;
    a.step_with(use(1, 0), 8);
    CHECK_EQ(monsters_alive(a.state), 3);
    // A second cast fills to the cap of three and no further.
    a.step_with(use(1, 0), 120);
    CHECK_EQ(monsters_alive(a.state), 4);
    int summoned = 0;
    for (const Monster& monster : a.state.monsters) {
        if (monster.active != 0 && monster.summoner == caller) ++summoned;
    }
    CHECK_EQ(summoned, 3);
}

// Summons take their whole portal time to come out whichever slots they
// land in: before the summoner's (its slot is high) or after it (slot 0).
KEYUMI_TEST(summons_emerge_after_the_same_portal_time_in_any_slot) {
    for (const bool caller_high : {true, false}) {
        Arena a;
        CHECK(a.config.portal_time > 0);
        int caller = -1;
        if (caller_high) {
            // Fill the low slots so the caller lands above them, then empty
            // them again for its summons.
            for (int filler = 0; filler < 4; ++filler) a.spawn("slime", 30.0, 30.0);
            caller = a.spawn("caller", 0.0, 0.0);
            for (int slot = 0; slot < caller; ++slot) a.monster(slot).active = 0;
        } else {
            caller = a.spawn("caller", 0.0, 0.0);
        }
        a.monster(caller).cooldowns[0] = 0;
        // Step until the cast's summons appear, then look at them on that tick.
        for (int tick = 0; tick < 30 && monsters_alive(a.state) == 1; ++tick) a.step_with(use(1, 0), 1);
        int summoned = 0;
        for (int slot = 0; slot < kMaxMonsters; ++slot) {
            const Monster& monster = a.monster(slot);
            if (monster.active == 0 || slot == caller) continue;
            ++summoned;
            CHECK(caller_high ? slot < caller : slot > caller);
            CHECK_EQ(static_cast<int>(monster.emerging), std::min(a.config.portal_time, 255));
        }
        CHECK_EQ(summoned, 2);
    }
}

KEYUMI_TEST(touching_a_spiky_body_hurts_once_a_second) {
    Arena a;
    a.spawn("slime", 0.0, 0.0);
    a.place_player(0, 0.9, 0.0);
    a.step_with(MonsterInput{}, 1);
    CHECK_EQ(a.state.players[0].hp, 93);
    a.step_with(MonsterInput{}, 30);
    CHECK_EQ(a.state.players[0].hp, 93);
}

// ---------------------------------------------------------------------------
// Locomotion and hitboxes
// ---------------------------------------------------------------------------

KEYUMI_TEST(a_still_monster_never_moves_and_cannot_be_shoved) {
    Arena a;
    const int turret = a.spawn("turret", 0.0, 0.0);
    a.place_player(0, 0.6, 0.0);  // overlapping it
    MonsterInput go;
    go.move = Vec2(kFxOne, 0);
    a.step_with(go, 30);
    CHECK(a.monster(turret).position == Vec2());
    // The player was the one pushed out.
    CHECK(a.state.players[0].position.x >= fx_from_double(0.5 + 0.45) - 64);
}

KEYUMI_TEST(a_hopper_moves_in_bounds_and_rests_between_them) {
    Arena a;
    const int slime = a.spawn("slime", 0.0, 0.0);
    MonsterInput go;
    go.move = Vec2(kFxOne, 0);
    a.step_with(go, 1);
    CHECK(a.monster(slime).velocity.x > fx_from_double(7.0));
    a.step_with(go, 20);
    CHECK(a.monster(slime).velocity.x < fx_from_double(2.0));  // resting
    const fx resting_at = a.monster(slime).position.x;
    a.step_with(go, 10);
    CHECK(a.monster(slime).position.x > resting_at);  // bounded again
}

KEYUMI_TEST(a_box_monster_stops_against_a_wall_at_its_face) {
    Arena a("[[level.walls]]\ncenter = [3, 0]\nhalf = [0.5, 3]\n");
    const int box = a.spawn("box", 0.0, 0.0);
    MonsterInput go;
    go.move = Vec2(kFxOne, 0);
    a.step_with(go, 120);
    // Wall face at x = 2.5; the box reaches 0.8 + 0.1 to its right.
    CHECK_NEAR(a.monster(box).position.x, fx_from_double(2.5 - 0.9), 256);
}

KEYUMI_TEST(a_box_hitbox_is_hit_where_a_circle_would_miss) {
    // An arrow passing 0.8 above the center: inside a box 0.4 tall rounded
    // by 0.1? No. Inside its width 0.8 to the side? Yes.
    Arena a;
    const int box = a.spawn("box", 0.0, 0.0);
    Arrow& arrow = a.state.arrows[0];
    arrow.active = 1;
    arrow.owner = 0;
    arrow.life = 120;
    arrow.damage = 7;
    arrow.position = Vec2(fx_from_double(0.75), fx_from_double(5.0));
    arrow.velocity = Vec2(0, fx_from_double(-30.0));
    a.step_with(MonsterInput{}, 20);
    CHECK_EQ(a.monster(box).hp, 60 - 7);
}

KEYUMI_TEST(a_box_player_stands_on_the_floor_at_its_half_height) {
    GameConfig config;
    test::classic(config);
    config.gravity_player = fx_from_double(30.0);
    config.pickup_interval = 0;
    config.edit_players([](PlayerRules& rules) {
        rules.hitbox = kShapeBox;
        rules.player_radius = fx_from_double(0.05);
        rules.hitbox_half_width = fx_from_double(0.3);
        rules.hitbox_half_height = fx_from_double(0.6);
    });
    GameState state;
    game_state_reset(state, config, 1);
    PlayerInput inputs[kMaxPlayers];
    for (int i = 0; i < 180; ++i) simulate_tick(state, config, inputs);
    CHECK_EQ(state.players[0].grounded, 1);
    CHECK_NEAR(state.players[0].position.y, -config.arena_half_height + fx_from_double(0.65), 2);
}

// ---------------------------------------------------------------------------
// Brains
// ---------------------------------------------------------------------------

KEYUMI_TEST(a_scripted_brain_is_a_pure_function_of_the_state) {
    Arena a;
    a.spawn("wolf", 4.0, 0.0);
    a.spawn("sniper", -4.0, 3.0);
    a.place_player(0, 0.0, 0.0);
    a.step(30);

    const GameState before = a.state;
    MonsterInput first[kMaxMonsters];
    MonsterInput second[kMaxMonsters];
    think_monsters(a.state, a.config, first);
    think_monsters(a.state, a.config, second);
    CHECK_EQ(std::memcmp(&before, &a.state, sizeof(GameState)), 0);
    CHECK_EQ(std::memcmp(first, second, sizeof(first)), 0);
}

KEYUMI_TEST(a_host_can_drive_a_monster_with_its_own_inputs) {
    // The same monster, told by the host to walk away from the player it
    // would otherwise chase.
    Arena a;
    const int grunt = a.spawn("grunt", 0.0, 0.0);
    a.place_player(0, 6.0, 0.0);
    MonsterInput away;
    away.move = Vec2(-kFxOne, 0);
    away.aim = kAngleHalf;
    a.step_with(away, 60);
    CHECK(a.monster(grunt).position.x < fx_from_double(-2.0));

    Arena b;
    const int chaser = b.spawn("grunt", 0.0, 0.0);
    b.place_player(0, 6.0, 0.0);
    b.step(60);
    CHECK(b.monster(chaser).position.x > fx_from_double(2.0));
}

KEYUMI_TEST(brain_memory_carries_a_committed_target) {
    Arena a;
    const int grunt = a.spawn("grunt", 0.0, 0.0);
    a.place_player(0, 3.0, 0.0);
    a.place_player(1, -3.5, 0.0);
    a.step(1);
    CHECK_EQ(a.monster(grunt).memory[0], 1);  // seat 0, the nearer
    // Seat 1 steps closer, but the commitment holds for a while.
    a.place_player(1, -2.5, 0.0);
    a.step(5);
    CHECK_EQ(a.monster(grunt).memory[0], 1);
}

KEYUMI_TEST(a_sniper_keeps_its_distance) {
    Arena a;
    const int sniper = a.spawn("sniper", 2.0, 0.0);
    a.place_player(0, 0.0, 0.0);
    a.step(180);
    const fx distance = shortest_delta(a.monster(sniper).position, a.state.players[0].position, a.state.world).length();
    CHECK(distance > fx_from_int(4));
    CHECK(a.seen(FxKind::ArrowFired) > 0);
}

KEYUMI_TEST(a_swarm_surrounds_rather_than_queueing) {
    Arena a;
    for (int i = 0; i < 5; ++i) a.spawn("bat", 10.0, -4.0 + 2.0 * i);
    a.place_player(0, 0.0, 0.0);
    a.place_player(1, 15.0, 8.0);
    // Keep the bats from killing anyone while they arrange themselves.
    for (Monster& monster : a.state.monsters) monster.cooldowns[0] = 10000;
    a.step(150);

    // Bearings around the player spread over well more than a quarter turn.
    std::int32_t low = 0;
    std::int32_t high = 0;
    bool first = true;
    for (const Monster& monster : a.state.monsters) {
        if (monster.active == 0) continue;
        const Vec2 from_player = shortest_delta(a.state.players[0].position, monster.position, a.state.world);
        const std::int32_t bearing = angle_diff(0, angle_from_vec(from_player));
        low = first ? bearing : std::min(low, bearing);
        high = first ? bearing : std::max(high, bearing);
        first = false;
    }
    std::printf("      swarm spans %.0f degrees around its target\n", (high - low) * 360.0 / 65536.0);
    CHECK(high - low > static_cast<std::int32_t>(kAngleQuarter));
}

KEYUMI_TEST(a_hurt_skirmisher_backs_away) {
    Arena a;
    const int imp = a.spawn("imp", 3.0, 0.0);
    a.monster(imp).hp = 10;  // below half
    a.place_player(0, 0.0, 0.0);
    a.step(150);
    const fx distance = shortest_delta(a.monster(imp).position, a.state.players[0].position, a.state.world).length();
    CHECK(distance > fx_from_int(7));
}

KEYUMI_TEST(a_support_brain_calls_for_help) {
    Arena a;
    a.spawn("caller", 6.0, 0.0);
    a.place_player(0, 0.0, 0.0);
    a.step(60);
    CHECK(monsters_alive(a.state) > 1);
}

// ---------------------------------------------------------------------------
// Waves
// ---------------------------------------------------------------------------

KEYUMI_TEST(a_cleared_wave_waits_for_the_last_one_to_die) {
    Arena a("[[level.monster_spawns]]\nat = [10, 0]\n",
            "[[stages]]\n[[stages.waves]]\nspawns = [{ monster = \"grunt\", count = 2, interval = 0 }]\n"
            "[[stages.waves]]\ntrigger = \"cleared\"\nspawns = [{ monster = \"sniper\", count = 1 }]\n");
    a.step(2);
    CHECK_EQ(monsters_alive(a.state), 2);
    a.step(30);
    CHECK_EQ(monsters_alive(a.state), 2);  // the second wave is still waiting
    for (Monster& monster : a.state.monsters) monster.active = 0;
    a.step(2);
    CHECK_EQ(monsters_alive(a.state), 1);
    CHECK_EQ(a.state.monsters[0].kind, a.config.find_monster_kind("sniper"));
}

KEYUMI_TEST(waves_can_come_on_a_clock_or_when_few_are_left) {
    Arena a("[[level.monster_spawns]]\nat = [10, 0]\n",
            "[[stages]]\n[[stages.waves]]\nspawns = [{ monster = \"grunt\", count = 3, interval = 0 }]\n"
            "[[stages.waves]]\ntrigger = \"after\"\nticks = 100\nspawns = [{ monster = \"bat\", count = 1 }]\n"
            "[[stages.waves]]\ntrigger = \"remaining\"\nalive = 2\nspawns = [{ monster = \"wolf\", count = 1 }]\n");
    a.step(50);
    CHECK_EQ(monsters_alive(a.state), 3);
    a.step(60);
    CHECK_EQ(monsters_alive(a.state), 4);  // the bat came on the clock
    // Two left of everything triggers the wolf.
    int killed = 0;
    for (Monster& monster : a.state.monsters) {
        if (monster.active != 0 && killed < 2) {
            monster.active = 0;
            ++killed;
        }
    }
    a.step(2);
    CHECK_EQ(monsters_alive(a.state), 3);
}

KEYUMI_TEST(spawn_groups_choose_where_a_line_arrives) {
    Arena a("[level]\nmonster_spawns = [{ at = [-10, 5], group = \"west\" }, { at = [-10, -5], group = \"west\" },"
            " { at = [10, 0], group = \"east\" }]\n",
            "[[stages]]\n[[stages.waves]]\nspawns = [{ monster = \"grunt\", count = 6, interval = 0, at = \"west\" },"
            " { monster = \"bat\", count = 2, interval = 0, at = \"east\" }]\n");
    a.step(1);
    for (const Monster& monster : a.state.monsters) {
        if (monster.active == 0) continue;
        const bool bat = monster.kind == a.config.find_monster_kind("bat");
        if (bat) {
            CHECK(monster.position.x > fx_from_int(8));
        } else {
            CHECK(monster.position.x < fx_from_int(-8));
        }
    }
}

KEYUMI_TEST(per_player_counts_and_the_alive_cap) {
    Arena a("[match]\nplayer_count = 3\n[[level.monster_spawns]]\nat = [10, 0]\n",
            "[[stages]]\nmax_alive = 4\n[[stages.waves]]\nspawns = [{ monster = \"grunt\", count = 2, interval = 0, per_player = 2 }]\n");
    // 2 plus 2 for each of two extra players is 6, held to 4 at a time.
    a.step(2);
    CHECK_EQ(monsters_alive(a.state), 4);
    for (int slot = 0; slot < 2; ++slot) a.state.monsters[slot].active = 0;
    a.step(2);
    CHECK_EQ(monsters_alive(a.state), 4);
    CHECK_EQ(a.state.stage.spawned[0], 6);
}



// ---------------------------------------------------------------------------
// One hit
// ---------------------------------------------------------------------------

KEYUMI_TEST(under_one_hit_rules_a_monster_blow_kills) {
    Arena a("[players]\nmax_hp = 1\n");
    const int grunt = a.spawn("grunt", 0.0, 0.0);
    a.place_player(0, 1.2, 0.0);
    a.place_player(1, -1.2, 0.0);
    a.monster(grunt).cooldowns[0] = 0;
    a.step_with(use(1, 0));
    a.step_with(MonsterInput{}, 11);
    CHECK_EQ(a.state.players[0].alive, 0);
    CHECK_EQ(a.state.players[1].alive, 1);  // behind it, outside the arc
}

KEYUMI_TEST(under_one_hit_rules_touching_a_spiky_body_kills) {
    Arena a("[players]\nmax_hp = 1\n");
    a.spawn("slime", 0.0, 0.0);
    a.place_player(0, 0.6, 0.0);
    a.step_with(MonsterInput{}, 2);
    CHECK_EQ(a.state.players[0].alive, 0);
    CHECK_EQ(a.seen(FxKind::Death), 1);
}

KEYUMI_TEST(a_small_monster_dies_to_a_stomp_and_a_big_one_throws_you_off) {
    const std::string falling = "[level]\n[level.gravity]\nplayer = 30\n[level.arena]\nwrap = { y = false }\n";
    for (const bool sturdy : {false, true}) {
        Arena a(falling, sturdy ? "[monster.ogre]\nhp = 100\nstomp = \"bounce\"\n" : "");
        const int slot = a.spawn(sturdy ? "ogre" : "grunt", 0.0, -8.5);
        a.place_player(0, 0.05, -6.0);
        fx highest_rise = 0;
        for (int i = 0; i < 30; ++i) {
            a.step_with(MonsterInput{});
            highest_rise = fx_max(highest_rise, a.state.players[0].velocity.y);
        }
        CHECK(highest_rise > fx_from_double(5.0));  // thrown up off it, either way
        CHECK_EQ(a.monster(slot).active, sturdy ? 1 : 0);
        if (sturdy) CHECK_EQ(a.monster(slot).hp, 100);
        CHECK_EQ(a.state.players[0].alive, 1);
        CHECK_EQ(a.seen(FxKind::Stomp), sturdy ? 0 : 1);
    }
}

KEYUMI_TEST_MAIN("monsters")

KEYUMI_TEST(a_kind_that_counts_hits_takes_one_from_anything) {
    Arena a("", "[monster.boss]\nhits = 3\nhp = 500\n");
    const int boss = a.spawn("boss", 0.0, 0.0);
    CHECK_EQ(a.monster(boss).hp, 3);
    for (int shot = 0; shot < 3; ++shot) {
        Arrow& arrow = a.state.arrows[shot];
        arrow = Arrow{};
        arrow.active = 1;
        arrow.owner = 0;
        arrow.life = 60;
        arrow.damage = 40 + shot * 100;  // however hard
        arrow.position = Vec2(fx_from_double(-3.0), 0);
        arrow.velocity = Vec2(fx_from_double(30.0), 0);
        a.step_with(MonsterInput{}, 10);
        CHECK_EQ(a.monster(boss).hp, 2 - shot);
    }
    CHECK_EQ(a.monster(boss).active, 0);
}

KEYUMI_TEST(the_bestiary_dies_to_one_hit_but_its_bosses) {
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/monsters.toml", config, result));
    for (int k = 0; k < config.monster_kind_count; ++k) {
        const MonsterRules& kind = config.monster_kinds[k];
        const std::string name = kind.name;
        const bool boss = name == "brute" || name == "warlord" || name == "totem";
        if (boss) {
            CHECK(kind.hits > 1);
            CHECK(kind.stomp == kStompBounce);
        } else {
            CHECK_EQ(kind.hits, 1);
        }
        // Every attack winds up for a quarter of a second or more.
        for (int slot = 0; slot < kind.ability_count; ++slot) CHECK(config.ability_of(kind, slot).startup >= 16);
    }
    CHECK(config.find_monster_kind("warlord") >= 0);
}

// ---------------------------------------------------------------------------
// Lunges, hit reactions, turning, and climbing
// ---------------------------------------------------------------------------

namespace {

// A side-on room 32 by 18 with a floor at y = -9, gravity 32 on players and
// walking monsters, nothing wrapping, and whatever `extra` adds.
std::string side_on(const std::string& extra = "") {
    return "[level.arena]\nhalf_width = 16\nhalf_height = 9\nwrap = { x = false, y = false }\n"
           "[level.gravity]\nangle = 270\nplayer = 32\narrow = 0\nterminal_speed = 24\n" +
           extra;
}

const char* kLunges =
    "[ability.charge]\ntype = \"lunge\"\nlunge = \"ground\"\nrange_min = 1\nrange_max = 12\nspeed = 16\n"
    "damage = 30\nstartup = 6\nactive = 18\nrecovery = 10\ncooldown = 200\nwall_stun = 40\n"
    "[ability.dash]\ntype = \"lunge\"\nrange_min = 1\nrange_max = 12\nspeed = 16\ndamage = 30\nstartup = 6\n"
    "active = 18\nrecovery = 10\ncooldown = 200\n"
    "[ability.leap]\ntype = \"lunge\"\nlunge = \"leap\"\nrange_min = 1\nrange_max = 12\nspeed = 14\n"
    "damage = 18\nstartup = 6\nactive = 40\nrecovery = 10\ncooldown = 200\n"
    "[monster.charger]\nabilities = [\"charge\"]\n[monster.dasher]\nabilities = [\"dash\"]\n"
    "[monster.leaper]\nabilities = [\"leap\"]\n"
    "[monster.ogre]\nhp = 100\nstagger = 20\nknockback = 5\nabilities = [\"claw\"]\n"
    "[monster.knight]\nhp = 100\nstagger = 20\nknockback = 5\narmor = \"startup\"\nabilities = [\"claw\"]\n"
    "[monster.turner]\nturn_time = 20\nabilities = [\"claw\"]\n";

const fx kFloorY = fx_from_double(-8.5);  // a radius-0.5 body standing on the floor

// Lets the body settle onto the floor without its brain.
void settle(Arena& a, int slot) {
    a.monster(slot).position.y = kFloorY;
    a.step_with(MonsterInput{}, 10);
}

void shoot_at(Arena& a, int slot, std::int32_t damage = 10) {
    Arrow& arrow = a.state.arrows[0];
    arrow = Arrow{};
    arrow.active = 1;
    arrow.owner = 0;
    arrow.life = 60;
    arrow.damage = damage;
    arrow.position = a.monster(slot).position - Vec2(fx_from_double(2.0), 0);
    arrow.velocity = Vec2(fx_from_double(40.0), 0);
}

}  // namespace

KEYUMI_TEST(a_ground_charge_stays_on_the_floor_and_a_straight_one_does_not) {
    for (const char* kind : {"charger", "dasher"}) {
        Arena a(side_on(), kLunges);
        const int slot = a.spawn(kind, -8.0, -8.5);
        settle(a, slot);
        const fx start_x = a.monster(slot).position.x;
        fx highest = a.monster(slot).position.y;
        a.step_with(use(1, kAngleSteps / 8));  // aimed up and to the right
        for (int tick = 0; tick < 24; ++tick) {
            a.step_with(MonsterInput{});
            highest = fx_max(highest, a.monster(slot).position.y);
        }
        CHECK(a.monster(slot).position.x > start_x + fx_from_double(3.0));
        if (std::string(kind) == "charger") {
            CHECK(highest < kFloorY + fx_from_double(0.1));
        } else {
            CHECK(highest > kFloorY + fx_from_double(2.0));
        }
    }
}

KEYUMI_TEST(a_leap_arcs_up_and_ends_where_it_lands) {
    Arena a(side_on(), kLunges);
    const int slot = a.spawn("leaper", -8.0, -8.5);
    settle(a, slot);
    a.step_with(use(1, kAngleSteps / 8));
    fx highest = a.monster(slot).position.y;
    int active_ticks = 0;
    for (int tick = 0; tick < 50; ++tick) {
        a.step_with(MonsterInput{});
        highest = fx_max(highest, a.monster(slot).position.y);
        active_ticks += a.monster(slot).phase == MonsterPhase::Active ? 1 : 0;
    }
    CHECK(highest > kFloorY + fx_from_double(0.8));
    // Down again before its 40 active frames ran out, and back on the floor.
    CHECK(active_ticks < 40);
    CHECK_EQ(a.monster(slot).grounded, 1);
    CHECK(a.monster(slot).position.x > fx_from_double(-5.0));
}

KEYUMI_TEST(landing_on_a_charging_monster_throws_both_apart_unhurt) {
    for (const bool charging : {true, false}) {
        Arena a(side_on("[players]\nmax_hp = 1\n"), kLunges);
        const int slot = a.spawn("charger", -8.0, -8.5);
        settle(a, slot);
        if (charging) {
            a.step_with(use(1, 0));
            for (int i = 0; i < 12 && a.monster(slot).phase != MonsterPhase::Active; ++i) a.step_with(MonsterInput{});
            CHECK(a.monster(slot).phase == MonsterPhase::Active);
        }
        // Dropping onto its head, keeping pace with it.
        Monster& monster = a.monster(slot);
        PlayerState& player = a.state.players[0];
        player.position = monster.position + Vec2(0, fx_from_double(1.0));
        player.velocity = Vec2(monster.velocity.x, fx_from_double(-12.0));
        for (int i = 0; i < 6 && a.seen(FxKind::HeadClash) + a.seen(FxKind::Stomp) == 0; ++i) {
            a.step_with(MonsterInput{});
        }
        CHECK_EQ(a.seen(FxKind::HeadClash), charging ? 1 : 0);
        CHECK_EQ(a.seen(FxKind::Stomp), charging ? 0 : 1);
        CHECK_EQ(a.state.players[0].alive, 1);
        CHECK_EQ(a.monster(slot).active, charging ? 1 : 0);
        CHECK(a.state.players[0].velocity.y > fx_from_double(5.0));
        if (charging) CHECK(a.monster(slot).phase == MonsterPhase::Recovery);
    }
}

KEYUMI_TEST(a_charge_into_a_wall_leaves_the_charger_dazed) {
    Arena a(side_on("[[level.walls]]\ncenter = [0, -6]\nhalf = [0.5, 3]\n"), kLunges);
    const int slot = a.spawn("charger", -4.0, -8.5);
    settle(a, slot);
    a.step_with(use(1, 0));
    a.step_with(MonsterInput{}, 24);
    CHECK_EQ(a.seen(FxKind::MonsterDazed), 1);
    CHECK(a.monster(slot).stun > 20);
    CHECK(a.monster(slot).phase == MonsterPhase::Recovery);
    CHECK(a.monster(slot).position.x < fx_from_double(-0.5));
    // Dazed, it does nothing it is told.
    const Vec2 at = a.monster(slot).position;
    MonsterInput walk;
    walk.move = Vec2(-kFxOne, 0);
    walk.aim = kAngleHalf;
    a.step_with(walk, 10);
    CHECK(fx_abs(a.monster(slot).position.x - at.x) < fx_from_double(0.1));
}

KEYUMI_TEST(a_hit_staggers_a_windup_unless_the_kind_is_armored_through_it) {
    for (const char* kind : {"ogre", "knight"}) {
        Arena a("", kLunges);
        const int slot = a.spawn(kind, 0.0, 0.0);
        a.place_player(0, 1.2, 0.0);
        a.step_with(use(1, 0));
        CHECK(a.monster(slot).phase == MonsterPhase::Startup);
        shoot_at(a, slot);
        a.step_with(MonsterInput{}, 4);
        CHECK_EQ(a.seen(FxKind::MonsterHurt), 1);
        CHECK(a.monster(slot).hp < 100);
        if (std::string(kind) == "ogre") {
            CHECK(a.monster(slot).phase == MonsterPhase::Idle);
            CHECK(a.monster(slot).stun > 0);
            CHECK(a.monster(slot).cooldowns[0] > 0);
            CHECK(a.monster(slot).position.x > fx_from_double(0.05));  // thrown back along the shot
            a.step_with(MonsterInput{}, 20);
            CHECK_EQ(a.state.players[0].hp, 100);  // the claw never came
        } else {
            CHECK(a.monster(slot).phase != MonsterPhase::Idle);
            CHECK_EQ(a.monster(slot).stun, 0);
            a.step_with(MonsterInput{}, 20);
            CHECK(a.state.players[0].hp < 100);
        }
    }
}

KEYUMI_TEST(a_kind_with_a_turn_time_turns_round_before_it_strikes) {
    Arena a("", kLunges);
    const int slot = a.spawn("turner", 0.0, 0.0);
    a.place_player(0, -1.2, 0.0);
    a.step_with(use(1, kAngleHalf));
    CHECK(a.monster(slot).phase == MonsterPhase::Idle);
    CHECK(a.monster(slot).facing != 0);
    CHECK(a.monster(slot).facing != kAngleHalf);
    int waited = 1;
    while (a.monster(slot).phase == MonsterPhase::Idle && waited < 40) {
        a.step_with(use(1, kAngleHalf));
        ++waited;
    }
    // Most of a half turn at 20 frames for a whole one, then the windup.
    CHECK(waited >= 12 && waited <= 20);
    CHECK(a.monster(slot).phase == MonsterPhase::Startup);
}

KEYUMI_TEST(a_walker_climbs_onto_a_ledge_to_reach_a_target_on_it) {
    // A ledge 1.6 above the floor, which a grunt's jump of 12 clears; the
    // player waits on it, off to the side.
    Arena a(side_on("[[level.platforms]]\ncenter = [4, -7.4]\nhalf_length = 2\n"));
    const int slot = a.spawn("grunt", -6.0, -8.5);
    settle(a, slot);
    a.place_player(0, 4.0, -6.8);
    a.place_player(1, 15.0, -8.0);
    bool climbed = false;
    for (int tick = 0; tick < 6 * kTickRate && !climbed; ++tick) {
        a.place_player(0, 4.0, -6.8);
        a.step();
        climbed = a.monster(slot).grounded != 0 && a.monster(slot).position.y > fx_from_double(-7.4);
    }
    CHECK(climbed);
}

KEYUMI_TEST(a_walker_drops_through_a_ledge_toward_a_target_below) {
    Arena a(side_on("[[level.platforms]]\ncenter = [0, -4]\nhalf_length = 3\n"));
    const int slot = a.spawn("grunt", 0.0, -3.5);
    a.step_with(MonsterInput{}, 10);
    CHECK_EQ(a.monster(slot).grounded, 1);
    CHECK(a.monster(slot).position.y > fx_from_double(-4.0));
    a.place_player(0, 1.0, -8.0);
    a.place_player(1, 15.0, -8.0);
    a.step(2 * kTickRate);
    CHECK(a.monster(slot).position.y < fx_from_double(-8.0));
}

KEYUMI_TEST(a_climbing_brain_is_still_a_pure_function_of_the_state) {
    Arena a(side_on("[[level.platforms]]\ncenter = [4, -7.4]\nhalf_length = 2\n"), kLunges);
    a.spawn("grunt", -6.0, -8.5);
    a.spawn("leaper", 6.0, -8.5);
    a.spawn("charger", -2.0, -8.5);
    a.place_player(0, 4.0, -6.8);
    a.step(45);
    const GameState before = a.state;
    MonsterInput first[kMaxMonsters];
    MonsterInput second[kMaxMonsters];
    think_monsters(a.state, a.config, first);
    think_monsters(a.state, a.config, second);
    CHECK_EQ(std::memcmp(&before, &a.state, sizeof(GameState)), 0);
    CHECK_EQ(std::memcmp(first, second, sizeof(first)), 0);
}

// ---------------------------------------------------------------------------
// The moment scanner
// ---------------------------------------------------------------------------

namespace {

int count_moments(const MomentScanner& scanner, MomentKind kind, int seat = -2) {
    int count = 0;
    for (const Moment& moment : scanner.moments()) {
        count += moment.kind == kind && (seat == -2 || moment.seat == seat) ? 1 : 0;
    }
    return count;
}

}  // namespace

KEYUMI_TEST(the_scanner_sees_a_strike_that_just_misses_and_a_monster_going_nowhere) {
    Arena a;
    const int grunt = a.spawn("grunt", 0.0, 0.0);
    const fx player_reach = shape_bounding_radius(a.config.player(0).body());
    const double gap = 0.25;
    // Just past the claw's reach, in front of it.
    a.place_player(0, 0.5 + 1.0 + fx_to_float(player_reach) + gap, 0.0);
    MomentScanner scanner(a.config);
    scanner.start_round(a.state, 0);

    a.step_with(use(1, 0));
    scanner.observe(a.state);
    for (int tick = 0; tick < 40; ++tick) {
        a.step_with(MonsterInput{});
        scanner.observe(a.state);
    }
    CHECK_EQ(a.state.players[0].hp, 100);
    CHECK_EQ(count_moments(scanner, MomentKind::Whiff), 1);
    CHECK_EQ(count_moments(scanner, MomentKind::NearMiss, 0), 1);
    CHECK_EQ(scanner.kinds()[a.monster(grunt).kind].strikes, 1);
    CHECK_EQ(scanner.kinds()[a.monster(grunt).kind].strikes_landed, 0);

    // Now out of reach of anyone and told to stand still: stuck, once.
    a.place_player(0, -8.0, 0.0);
    for (int tick = 0; tick < 3 * kTickRate; ++tick) {
        a.step_with(MonsterInput{});
        scanner.observe(a.state);
    }
    scanner.finish_round();
    CHECK_EQ(count_moments(scanner, MomentKind::Stuck), 1);
    CHECK(scanner.kinds()[a.monster(grunt).kind].stuck_ticks >= 2 * kTickRate);

    // Moments come in tick order.
    for (std::size_t i = 1; i < scanner.moments().size(); ++i) {
        CHECK(scanner.moments()[i - 1].tick <= scanner.moments()[i].tick);
    }
}

KEYUMI_TEST(the_scanner_counts_a_strike_that_lands) {
    Arena a;
    const int grunt = a.spawn("grunt", 0.0, 0.0);
    a.place_player(0, 1.2, 0.0);
    MomentScanner scanner(a.config);
    scanner.start_round(a.state, 0);
    a.step_with(use(1, 0));
    scanner.observe(a.state);
    for (int tick = 0; tick < 40; ++tick) {
        a.step_with(MonsterInput{});
        scanner.observe(a.state);
    }
    CHECK_EQ(count_moments(scanner, MomentKind::Hit, 0), 1);
    CHECK_EQ(count_moments(scanner, MomentKind::Whiff), 0);
    CHECK_EQ(count_moments(scanner, MomentKind::NearMiss), 0);
    CHECK_EQ(scanner.kinds()[a.monster(grunt).kind].strikes_landed, 1);
}
