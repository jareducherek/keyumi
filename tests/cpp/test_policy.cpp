// Exercises the game end to end by letting policies play it.
//
// The mechanics tests poke individual systems with hand-built states; these
// check that the whole thing holds together over full matches.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/map.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

struct MatchResult {
    std::int8_t winner = -1;
    std::uint32_t ticks = 0;
    std::int32_t hp[kMaxPlayers] = {};
    std::int32_t damage[kMaxPlayers] = {};
    std::int32_t shots[kMaxPlayers] = {};
    std::int32_t swings[kMaxPlayers] = {};
    std::int32_t parries[kMaxPlayers] = {};
    std::uint64_t final_hash = 0;
};

MatchResult play(IPolicy& first, IPolicy& second, const GameConfig& config, std::uint64_t seed) {
    IPolicy* policies[2] = {&first, &second};

    GameState state;
    game_state_reset(state, config, seed);
    // Each seat gets its own policy seed. Spawns are symmetric and the
    // dynamics are too, so two identical policies sharing an RNG stream play a
    // perfectly mirrored match and kill each other on the same frame.
    for (int seat = 0; seat < 2; ++seat) {
        policies[seat]->reset(seed * 0x9e3779b97f4a7c15ULL + static_cast<std::uint64_t>(seat));
    }

    MatchResult result;
    while (!state.finished()) {
        PlayerInput inputs[kMaxPlayers];
        for (int seat = 0; seat < 2; ++seat) {
            inputs[seat] = policies[seat]->act(state, config, seat);
        }
        simulate_tick(state, config, inputs);

        for (int seat = 0; seat < 2; ++seat) {
            result.damage[seat] += state.events.damage_dealt[seat];
            result.shots[seat] += state.events.arrows_fired[seat];
            result.swings[seat] += state.events.swings_started[seat];
            result.parries[seat] += state.events.arrows_parried[seat];
        }
    }

    result.winner = state.winner;
    result.ticks = state.tick;
    for (int seat = 0; seat < kMaxPlayers; ++seat) result.hp[seat] = state.players[seat].hp;
    result.final_hash = state.hash();
    return result;
}

}  // namespace

KEYUMI_TEST(scripted_bot_beats_a_sitting_duck) {
    const GameConfig config;
    int wins = 0;
    std::int32_t total_shots = 0;
    std::int32_t total_swings = 0;

    for (std::uint64_t seed = 1; seed <= 12; ++seed) {
        ScriptedPolicy bot(1.0);
        IdlePolicy duck;
        const MatchResult result = play(bot, duck, config, seed);
        if (result.winner == 0) ++wins;
        total_shots += result.shots[0];
        total_swings += result.swings[0];
    }

    // An opponent that never moves should lose every time, to an arrow or,
    // with one hit enough, a swing once the bot is on top of it.
    CHECK_EQ(wins, 12);
    CHECK(total_shots + total_swings > 0);
    std::printf("      bot beat idle %d/12, %d arrows loosed, %d swings\n", wins, total_shots, total_swings);
}

KEYUMI_TEST(matches_between_bots_reach_a_conclusion) {
    const GameConfig config;
    int decisive = 0;
    int timeouts = 0;
    std::uint32_t total_ticks = 0;

    for (std::uint64_t seed = 1; seed <= 20; ++seed) {
        ScriptedPolicy first(0.85);
        ScriptedPolicy second(0.85);
        const MatchResult result = play(first, second, config, seed);

        // Either somebody died or the clock ran out; neither can hang.
        CHECK(result.ticks <= static_cast<std::uint32_t>(config.round_time));
        if (result.ticks < static_cast<std::uint32_t>(config.round_time)) {
            ++decisive;
        } else {
            ++timeouts;
        }
        total_ticks += result.ticks;
    }

    std::printf("      %d decided by knockout, %d by timeout, average %u ticks\n", decisive, timeouts,
                total_ticks / 20);
    // Combat should actually resolve most of the time; if nearly everything
    // times out, the damage numbers or the bot have gone wrong.
    CHECK(decisive >= 10);
}

KEYUMI_TEST(bots_use_the_whole_kit) {
    // The whole kit includes a sword, which the shipped ruleset no longer
    // hands out by default.
    GameConfig config;
    config.edit_players([](PlayerRules& rules) { rules.has_sword = 1; });
    std::int32_t shots = 0;
    std::int32_t swings = 0;
    std::int32_t parries = 0;
    std::int32_t damage = 0;

    for (std::uint64_t seed = 1; seed <= 30; ++seed) {
        ScriptedPolicy first(0.9);
        ScriptedPolicy second(0.9);
        const MatchResult result = play(first, second, config, seed);
        for (int seat = 0; seat < 2; ++seat) {
            shots += result.shots[seat];
            swings += result.swings[seat];
            parries += result.parries[seat];
            damage += result.damage[seat];
        }
    }

    std::printf("      across 30 matches: %d shots, %d swings, %d parries, %d damage\n", shots, swings,
                parries, damage);
    CHECK(shots > 0);
    CHECK(swings > 0);
    CHECK(damage > 0);
    // The parry is the mechanic most likely to silently stop working, since
    // it depends on the arc test, the active window, and arrow timing lining
    // up all at once.
    CHECK(parries > 0);
}

KEYUMI_TEST(a_match_replays_identically) {
    const GameConfig config;

    for (std::uint64_t seed = 1; seed <= 5; ++seed) {
        ScriptedPolicy first_a(0.8);
        ScriptedPolicy second_a(0.8);
        const MatchResult original = play(first_a, second_a, config, seed);

        ScriptedPolicy first_b(0.8);
        ScriptedPolicy second_b(0.8);
        const MatchResult replay = play(first_b, second_b, config, seed);

        CHECK_EQ(replay.final_hash, original.final_hash);
        CHECK_EQ(replay.ticks, original.ticks);
        CHECK_EQ(replay.winner, original.winner);
    }
}

KEYUMI_TEST(skill_setting_changes_strength) {
    const GameConfig config;
    int strong_wins = 0;
    int weak_wins = 0;
    int draws = 0;
    std::int32_t strong_damage = 0;
    std::int32_t weak_damage = 0;

    // Played on both seats so a seat advantage cannot be mistaken for skill.
    for (std::uint64_t seed = 1; seed <= 24; ++seed) {
        const bool strong_first = (seed % 2) == 0;
        ScriptedPolicy strong(1.0);
        ScriptedPolicy weak(0.0);

        const MatchResult result = strong_first ? play(strong, weak, config, seed) : play(weak, strong, config, seed);
        const int strong_seat = strong_first ? 0 : 1;

        if (result.winner < 0) {
            ++draws;
        } else if (result.winner == strong_seat) {
            ++strong_wins;
        } else {
            ++weak_wins;
        }
        strong_damage += result.damage[strong_seat];
        weak_damage += result.damage[1 - strong_seat];
    }

    std::printf("      skill 1.0: %d wins, skill 0.0: %d wins, %d draws (damage %d vs %d)\n", strong_wins,
                weak_wins, draws, strong_damage, weak_damage);
    // Not a landslide requirement, just evidence the knob does something.
    CHECK(strong_wins > 12);
}

KEYUMI_TEST(seats_are_symmetric) {
    const GameConfig config;
    int seat0_wins = 0;
    int seat1_wins = 0;

    for (std::uint64_t seed = 1; seed <= 40; ++seed) {
        ScriptedPolicy first(0.85);
        ScriptedPolicy second(0.85);
        const MatchResult result = play(first, second, config, seed);
        if (result.winner == 0) ++seat0_wins;
        if (result.winner == 1) ++seat1_wins;
    }

    std::printf("      seat 0 won %d, seat 1 won %d of 40\n", seat0_wins, seat1_wins);
    // Two copies of one policy should be close to even. A lopsided split here
    // would mean the arena, spawns, or tick order favors a seat, which would
    // quietly poison self-play training.
    const int gap = seat0_wins > seat1_wins ? seat0_wins - seat1_wins : seat1_wins - seat0_wins;
    CHECK(gap <= 16);
}

KEYUMI_TEST(bots_jump_and_land_on_platforms_under_gravity) {
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/platform_duel.toml", config, result));
    CHECK(result.ok);

    int jumps = 0;
    int platform_frames = 0;
    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
        GameState state;
        game_state_reset(state, config, seed);
        ScriptedPolicy first(0.9);
        ScriptedPolicy second(0.9);
        first.reset(seed);
        second.reset(seed + 40);
        while (!state.finished()) {
            PlayerInput inputs[kMaxPlayers];
            inputs[0] = first.act(state, config, 0);
            inputs[1] = second.act(state, config, 1);
            simulate_tick(state, config, inputs);
            for (int i = 0; i < state.events.fx_count; ++i) jumps += state.events.fx[i].kind == FxKind::Jump;
            platform_frames += state.players[0].on_platform + state.players[1].on_platform;
        }
    }
    std::printf("      %d jumps in 4 matches, %d frames stood on a platform\n", jumps, platform_frames);
    CHECK(jumps > 0);

    // A target standing on a ledge overhead: the bot has to climb to it.
    // Unarmed and unable to stomp, since one arrow, swing, or landing on the
    // target's head would end the round before it stood on the ledge.
    GameConfig climbing = config;
    climbing.players[0].has_bow = 0;
    climbing.players[0].has_sword = 0;
    climbing.players[0].stomp_bounce = 0;
    climbing.players[1].stomp_bounce = 0;
    int climbed = 0;
    int air_dashes = 0;
    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
        GameState state;
        game_state_reset(state, climbing, seed);
        // The middle ledge, three tiers up from the floor.
        state.players[1].position = Vec2(0, fx_from_double(2.0) + climbing.player(1).player_radius);
        state.players[0].position = Vec2(fx_from_double(-6.0), fx_from_double(-6.55));
        ScriptedPolicy climber(1.0);
        IdlePolicy target;
        climber.reset(seed);
        for (int tick = 0; tick < 600 && !state.finished(); ++tick) {
            PlayerInput inputs[kMaxPlayers];
            inputs[0] = climber.act(state, climbing, 0);
            inputs[1] = target.act(state, climbing, 1);
            // The target stays put, without even a bow to answer with.
            inputs[1].buttons = 0;
            const bool airborne = state.players[0].grounded == 0;
            simulate_tick(state, climbing, inputs);
            for (int i = 0; i < state.events.fx_count; ++i) {
                air_dashes += airborne && state.events.fx[i].kind == FxKind::Dash && state.events.fx[i].seat == 0;
            }
            if (state.players[0].on_platform != 0) {
                ++climbed;
                break;
            }
        }
    }
    std::printf("      climbed to a ledge in %d of 4 tries, dashing in the air %d times\n", climbed, air_dashes);
    CHECK(climbed >= 3);
    // The ledge is out of reach of one jump, and there is no air jump: the
    // dash up is the second jump.
    CHECK(air_dashes > 0);
}

namespace {

struct Reach {
    const char* map;
    double bot_x, bot_y;
    double target_x, target_y;
    bool flipped;  // gravity pointing up, so ceilings are floors
};

// A swordsman with no bow, against a target that stands still on a ledge:
// the only way to land a hit is to get there. Ticks until the first hit, or
// -1 if it never lands in fifteen seconds.
int ticks_to_reach(const Reach& reach, std::uint64_t seed) {
    GameConfig config;
    std::vector<std::string> errors;
    CHECK(map_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/maps/" + reach.map + ".toml", config, nullptr, errors));
    config.player_count = 2;
    config.pickup_interval = 0;
    config.world_event_count = 0;
    config.players[0].has_bow = 0;
    config.players[0].has_sword = 1;
    if (reach.flipped) config.gravity_angle = kAngleQuarter;
    GameState state;
    game_state_reset(state, config, seed);
    state.players[0].position = Vec2(fx_from_double(reach.bot_x), fx_from_double(reach.bot_y));
    state.players[1].position = Vec2(fx_from_double(reach.target_x), fx_from_double(reach.target_y));
    const std::int32_t start_hp = state.players[1].hp;
    ScriptedPolicy bot(0.9);
    bot.reset(seed);
    for (int tick = 0; tick < 15 * kTickRate && !state.finished(); ++tick) {
        PlayerInput inputs[kMaxPlayers] = {};
        inputs[0] = bot.act(state, config, 0);
        inputs[1].aim = state.players[1].aim;
        simulate_tick(state, config, inputs);
        if (state.players[1].hp < start_hp) return tick;
    }
    return -1;
}

}  // namespace

KEYUMI_TEST(a_bot_climbs_and_drops_to_reach_its_target) {
    const Reach cases[] = {
        {"frost_ledges", -5, -8.3, -6, 6.2, false},   // two ledges up, across
        {"frost_ledges", -5, -8.3, 12, 2.2, false},   // up the far wall
        {"ember_steps", -3, -13.3, -7, 11.2, false},  // the top of the chimney
        {"ember_steps", -3, -13.3, 7, 4.2, false},    // halfway up the other side
        {"ember_steps", -7, 11.2, 3, -13.3, false},   // all the way down
        {"ledges", -9.5, -6.55, 0, 2.45, false},      // the platform duel's middle ledge
        {"avalanche", -4, 8.3, 9, -6.2, true},        // gravity up: climb toward the floor
        {"avalanche", -4, -8.3, 9, 6.2, false},
    };
    int reached = 0;
    int total = 0;
    for (const Reach& reach : cases) {
        int hits = 0;
        int ticks = 0;
        for (std::uint64_t seed = 1; seed <= 3; ++seed) {
            const int took = ticks_to_reach(reach, seed);
            ++total;
            if (took >= 0) {
                ++hits;
                ++reached;
                ticks += took;
            }
        }
        std::printf("      %-13s (%5.1f, %5.1f) to (%5.1f, %5.1f)%s: %d of 3, %.1f s on average\n", reach.map,
                    reach.bot_x, reach.bot_y, reach.target_x, reach.target_y, reach.flipped ? " flipped" : "", hits,
                    hits > 0 ? static_cast<double>(ticks) / hits / kTickRate : 0.0);
    }
    std::printf("      reached %d of %d\n", reached, total);
    CHECK(reached >= total * 5 / 6);
}

KEYUMI_TEST(bots_fight_it_out_in_every_platforming_mode) {
    // Platforming rounds are short and often end in a trade, so one mode's
    // dozen games say little about skill; across all of them it shows.
    int strong_total = 0;
    int weak_total = 0;
    for (const char* mode : {"platform_duel", "gravity_flip", "gravity_shift", "loop_arena", "drawbridge", "pinwheel",
                             "spire"}) {
        GameConfig config;
        ConfigParseResult result;
        CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/" + mode + ".toml", config, result));
        CHECK(config.gravity_player > 0);
        int decided = 0;
        int strong_wins = 0;
        int weak_wins = 0;
        std::int32_t damage = 0;
        for (std::uint64_t seed = 1; seed <= 12; ++seed) {
            ScriptedPolicy first(0.85);
            ScriptedPolicy second(0.85);
            const MatchResult even = play(first, second, config, seed);
            decided += even.ticks < static_cast<std::uint32_t>(config.round_time) ? 1 : 0;
            damage += even.damage[0] + even.damage[1];

            const bool strong_first = seed % 2 == 0;
            ScriptedPolicy strong(1.0);
            ScriptedPolicy weak(0.0);
            const MatchResult uneven = strong_first ? play(strong, weak, config, seed) : play(weak, strong, config, seed);
            const int strong_seat = strong_first ? 0 : 1;
            if (uneven.winner == strong_seat) ++strong_wins;
            if (uneven.winner == 1 - strong_seat) ++weak_wins;
        }
        std::printf("      %-14s %d of 12 decided, %d damage; skill 1.0 won %d, skill 0.0 won %d\n", mode, decided,
                    damage, strong_wins, weak_wins);
        CHECK(decided >= 9);
        CHECK(damage > 0);
        strong_total += strong_wins;
        weak_total += weak_wins;
    }
    CHECK(strong_total > weak_total);
}

KEYUMI_TEST(bots_sometimes_catch_arrows_with_a_dash) {
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/duel.toml", config, result));
    int catches = 0;
    int shots = 0;
    for (std::uint64_t seed = 1; seed <= 30; ++seed) {
        GameState state;
        game_state_reset(state, config, seed);
        ScriptedPolicy first(1.0);
        ScriptedPolicy second(1.0);
        first.reset(seed);
        second.reset(seed + 100);
        while (!state.finished()) {
            PlayerInput inputs[kMaxPlayers] = {};
            inputs[0] = first.act(state, config, 0);
            inputs[1] = second.act(state, config, 1);
            simulate_tick(state, config, inputs);
            shots += state.events.arrows_fired[0] + state.events.arrows_fired[1];
            for (int i = 0; i < state.events.fx_count; ++i) catches += state.events.fx[i].kind == FxKind::ArrowCaught;
        }
    }
    std::printf("      %d arrows caught of %d loosed in 30 duels\n", catches, shots);
    CHECK(catches > 0);
}

KEYUMI_TEST(a_bot_drops_through_the_floor_to_reach_a_room_overhead) {
    // The target is over a solid slab with nothing to climb; the way there
    // is through the gap in the floor and in through the roof.
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_apply_text("[level]\n[level.arena]\nwrap = { x = true, y = true }\n"
                            "[level.tiles]\nrows = \"\"\"\n"
                            "####..####\n#........#\n#..2.....#\n##########\n#........#\n#..1.....#\n####..####\n"
                            "\"\"\"\n",
                            config)
              .ok);
    config.pickup_interval = 0;
    config.players[0].has_bow = 0;
    config.players[0].has_sword = 0;
    config.players[0].stomp_bounce = 0;
    config.players[1].stomp_bounce = 0;
    int reached = 0;
    for (std::uint64_t seed = 1; seed <= 3; ++seed) {
        GameState state;
        game_state_reset(state, config, seed);
        ScriptedPolicy bot(1.0);
        bot.reset(seed);
        for (int tick = 0; tick < 600; ++tick) {
            PlayerInput inputs[kMaxPlayers] = {};
            inputs[0] = bot.act(state, config, 0);
            inputs[1].aim = state.players[1].aim;
            simulate_tick(state, config, inputs);
            // Up in the target's room, standing on the slab.
            if (state.players[0].grounded != 0 && state.players[0].position.y > 0) {
                ++reached;
                break;
            }
        }
    }
    std::printf("      reached the room overhead in %d of 3 tries\n", reached);
    CHECK(reached >= 2);
}

KEYUMI_TEST(bots_use_the_whole_side_on_kit) {
    // Across duels on the standard arena and up the spire: stomps, wall
    // jumps, catches, and spent arrows picked up again all happen.
    int stomps = 0;
    int wall_jumps = 0;
    int catches = 0;
    int collected = 0;
    for (const char* mode : {"duel", "spire", "platform_duel"}) {
        GameConfig config;
        ConfigParseResult result;
        CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/" + mode + ".toml", config, result));
        for (std::uint64_t seed = 1; seed <= 20; ++seed) {
            GameState state;
            game_state_reset(state, config, seed);
            ScriptedPolicy first(0.9);
            ScriptedPolicy second(0.9);
            first.reset(seed);
            second.reset(seed + 50);
            while (!state.finished()) {
                PlayerInput inputs[kMaxPlayers] = {};
                inputs[0] = first.act(state, config, 0);
                inputs[1] = second.act(state, config, 1);
                simulate_tick(state, config, inputs);
                for (int i = 0; i < state.events.fx_count; ++i) {
                    const FxEvent& fx = state.events.fx[i];
                    stomps += fx.kind == FxKind::Stomp;
                    wall_jumps += fx.kind == FxKind::Jump && fx.detail == 2;
                    catches += fx.kind == FxKind::ArrowCaught;
                    collected += fx.kind == FxKind::ArrowCollected;
                }
            }
        }
    }
    std::printf("      in 60 matches: %d stomps, %d wall jumps, %d catches, %d arrows picked up\n", stomps, wall_jumps,
                catches, collected);
    CHECK(stomps > 0);
    CHECK(wall_jumps > 0);
    CHECK(catches > 0);
    CHECK(collected > 0);
}

KEYUMI_TEST(bot_matches_in_every_mode_finish_with_kills) {
    int modes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(std::string(KEYUMI_SOURCE_DIR) + "/config/modes")) {
        if (entry.path().extension() != ".toml") continue;
        ++modes;
        GameConfig config;
        ConfigParseResult result;
        CHECK(config_load_file(entry.path().string(), config, result));
        int kills = 0;
        int finished = 0;
        for (std::uint64_t seed = 1; seed <= 4; ++seed) {
            GameState state;
            game_state_reset(state, config, seed);
            std::vector<ScriptedPolicy> bots(static_cast<std::size_t>(config.active_players()), ScriptedPolicy(0.85));
            for (int seat = 0; seat < config.active_players(); ++seat) bots[static_cast<std::size_t>(seat)].reset(seed * 7 + static_cast<std::uint64_t>(seat));
            for (int tick = 0; tick < 3 * 60 * kTickRate && !state.finished(); ++tick) {
                PlayerInput inputs[kMaxPlayers] = {};
                for (int seat = 0; seat < config.active_players(); ++seat) {
                    inputs[seat] = bots[static_cast<std::size_t>(seat)].act(state, config, seat);
                }
                simulate_tick(state, config, inputs);
                for (int seat = 0; seat < config.active_players(); ++seat) kills += state.events.kills[seat];
            }
            finished += state.finished() ? 1 : 0;
        }
        std::printf("      %-14s %d of 4 finished, %d kills\n", entry.path().stem().c_str(), finished, kills);
        CHECK(kills > 0);
        // A mode with no clock (the sandbox) is endless on purpose; kills are its test.
        if (!config.pvm() && config.round_time > 0) CHECK(finished >= 3);
    }
    CHECK(modes >= 10);
}

KEYUMI_TEST(a_free_for_all_of_bots_reaches_a_conclusion) {
    GameConfig config;
    ConfigParseResult result;
    CHECK(config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/ffa4.toml", config, result));
    CHECK(result.ok);

    int decided = 0;
    int winners[kMaxPlayers] = {};
    for (std::uint64_t seed = 1; seed <= 8; ++seed) {
        GameState state;
        game_state_reset(state, config, seed);
        ScriptedPolicy bots[4] = {ScriptedPolicy(0.85), ScriptedPolicy(0.85), ScriptedPolicy(0.85), ScriptedPolicy(0.85)};
        for (int seat = 0; seat < 4; ++seat) bots[seat].reset(seed * 13 + static_cast<std::uint64_t>(seat));
        while (!state.finished()) {
            PlayerInput inputs[kMaxPlayers];
            for (int seat = 0; seat < 4; ++seat) inputs[seat] = bots[seat].act(state, config, seat);
            simulate_tick(state, config, inputs);
        }
        if (state.winner >= 0) {
            ++decided;
            ++winners[state.winner];
        }
    }
    std::printf("      %d of 8 decided: %d %d %d %d\n", decided, winners[0], winners[1], winners[2], winners[3]);
    CHECK(decided >= 6);
}

KEYUMI_TEST(a_bot_respects_its_loadout) {
    GameConfig config;
    config.players[0].has_bow = 0;
    config.players[1].has_sword = 0;
    std::int32_t swords_from_archer = 0;
    std::int32_t arrows_from_swordsman = 0;
    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
        ScriptedPolicy first(0.9);
        ScriptedPolicy second(0.9);
        const MatchResult result = play(first, second, config, seed);
        arrows_from_swordsman += result.shots[0];
        swords_from_archer += result.swings[1];
    }
    CHECK_EQ(arrows_from_swordsman, 0);
    CHECK_EQ(swords_from_archer, 0);
}

KEYUMI_TEST_MAIN("policy")
