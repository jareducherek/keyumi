// The observation layout is a contract: every saved checkpoint depends on it.
// These tests pin the size, prove the seat mirror is consistent in both
// directions, and check that the batched simulation agrees with the single
// one tick for tick.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "keyumi/batch_sim.hpp"
#include "keyumi/config_io.hpp"
#include "keyumi/observation.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

constexpr int kPlayersBase = kSelfFeatures;
constexpr int kMonstersBase = kPlayersBase + kPlayerFeatures * kObservedPlayers;
constexpr int kArrowsBase = kMonstersBase + kMonsterFeatures * kObservedMonsters;
constexpr int kPickupsBase = kArrowsBase + kArrowFeatures * kObservedArrows;
constexpr int kRaysBase = kPickupsBase + kPickupFeatures * kObservedPickups;
constexpr int kWorldBase = kRaysBase + kWallRays;
constexpr int kGlobalBase = kWorldBase + kWorldFeatures;

std::vector<float> encode(const GameState& state, const GameConfig& config, int seat) {
    std::vector<float> buffer(static_cast<std::size_t>(kObservationSize));
    encode_observation(state, config, seat, buffer.data());
    return buffer;
}

float at(const std::vector<float>& observation, int index) { return observation[static_cast<std::size_t>(index)]; }

// Drives every seat with scripted play so the state under test is a real
// mid-match position rather than the spawn.
GameState played_state(const GameConfig& config, int ticks, std::uint64_t seed) {
    GameState state;
    game_state_reset(state, config, seed);

    std::vector<ScriptedPolicy> policies;
    for (int seat = 0; seat < config.active_players(); ++seat) {
        policies.emplace_back(seat == 0 ? 0.9 : 0.8);
        policies.back().reset(seed + static_cast<std::uint64_t>(seat) * 7);
    }

    for (int i = 0; i < ticks && !state.finished(); ++i) {
        PlayerInput inputs[kMaxPlayers];
        for (int seat = 0; seat < config.active_players(); ++seat) {
            inputs[seat] = policies[static_cast<std::size_t>(seat)].act(state, config, seat);
        }
        simulate_tick(state, config, inputs);
    }
    return state;
}

void check_identical(const std::vector<float>& first, const std::vector<float>& second, float tolerance) {
    for (int i = 0; i < kObservationSize; ++i) {
        const auto index = static_cast<std::size_t>(i);
        if (std::fabs(first[index] - second[index]) > tolerance) {
            std::printf("      feature %d differs: %.6f vs %.6f\n", i, static_cast<double>(first[index]),
                        static_cast<double>(second[index]));
            CHECK(false);
        }
    }
}

GameConfig four_player_config() {
    GameConfig config;
    test::classic(config);
    config.player_count = 4;
    config.players[1].team = 0;  // seat 2 fights alongside seat 1
    config.players[0].team = 0;
    config.players[2].team = 1;
    config.players[3].team = 1;
    return config;
}

}  // namespace

KEYUMI_TEST(observation_writes_exactly_its_declared_size) {
    const GameConfig config = four_player_config();
    const GameState state = played_state(config, 150, 3);

    // Pad with NaN on both sides. Nothing the encoder produces is NaN, so any
    // untouched slot inside the range or any scribble past the end shows up.
    constexpr std::size_t kGuard = 8;
    std::vector<float> buffer(static_cast<std::size_t>(kObservationSize) + kGuard,
                              std::numeric_limits<float>::quiet_NaN());
    encode_observation(state, config, 0, buffer.data());

    for (int i = 0; i < kObservationSize; ++i) {
        if (std::isnan(buffer[static_cast<std::size_t>(i)])) {
            std::printf("      feature %d was never written\n", i);
            CHECK(false);
        }
    }
    for (std::size_t i = 0; i < kGuard; ++i) {
        CHECK(std::isnan(buffer[static_cast<std::size_t>(kObservationSize) + i]));
    }

    CHECK_EQ(kObservationSize, kGlobalBase + kGlobalFeatures);
    // Pinned, because every saved policy depends on it. Change it on purpose.
    CHECK_EQ(kObservationSize, 493);
}

KEYUMI_TEST(a_reflected_pickup_pair_looks_the_same_from_both_seats) {
    const GameConfig config;
    GameState state;
    game_state_reset(state, config, 1);

    // The right-hand seat sees the world reflected left to right, so a pair
    // placed as each other's reflection, and the same special arrows in both
    // hands, must read identically from either seat.
    state.pickups[0].active = 1;
    state.pickups[0].kind = ArrowKind::Explosive;
    state.pickups[0].life = 300;
    state.pickups[0].velocity = Vec2(0, -fx_from_int(2));
    state.pickups[0].position = Vec2(fx_from_double(-3.0), fx_from_double(5.0));
    state.pickups[1] = state.pickups[0];
    state.pickups[1].position = Vec2(fx_from_double(3.0), fx_from_double(5.0));
    for (PlayerState& player : state.players) {
        player.special_kind = ArrowKind::Ricochet;
        player.special_ammo = 2;
    }

    const std::vector<float> first = encode(state, config, 0);
    const std::vector<float> second = encode(state, config, 1);
    check_identical(first, second, 1e-5f);

    // And the features are actually populated: ricochet held, first chest
    // slot occupied and still falling.
    CHECK_EQ(at(first, 22), 1.0f);
    CHECK_EQ(at(first, kPickupsBase), 1.0f);
    CHECK_EQ(at(first, kPickupsBase + 4), 1.0f);
}

KEYUMI_TEST(arrow_kind_is_one_hot) {
    const GameConfig config;
    GameState state;
    game_state_reset(state, config, 1);
    Arrow& arrow = state.arrows[0];
    arrow.active = 1;
    arrow.life = 60;
    arrow.owner = 1;
    arrow.kind = ArrowKind::Explosive;
    arrow.position = Vec2(fx_from_double(-4.0), 0);
    arrow.velocity = Vec2(fx_from_double(20.0), 0);

    const std::vector<float> observed = encode(state, config, 0);
    CHECK_EQ(at(observed, kArrowsBase), 1.0f);
    CHECK_EQ(at(observed, kArrowsBase + 7), 0.0f);  // not ours
    CHECK_EQ(at(observed, kArrowsBase + 8), 1.0f);  // and it can hurt us
    CHECK_EQ(at(observed, kArrowsBase + kArrowFeatures - 3), 0.0f);
    CHECK_EQ(at(observed, kArrowsBase + kArrowFeatures - 2), 0.0f);
    CHECK_EQ(at(observed, kArrowsBase + kArrowFeatures - 1), 1.0f);
}

KEYUMI_TEST(observations_stay_in_a_sane_range) {
    float worst = 0.0f;
    for (const GameConfig& config : {GameConfig{}, four_player_config()}) {
        for (std::uint64_t seed = 1; seed <= 6; ++seed) {
            for (int ticks : {0, 40, 200, 700}) {
                const GameState state = played_state(config, ticks, seed);
                for (int seat = 0; seat < config.active_players(); ++seat) {
                    for (const float value : encode(state, config, seat)) {
                        CHECK(std::isfinite(value));
                        worst = std::fmax(worst, std::fabs(value));
                    }
                }
            }
        }
    }

    // Unnormalized features would blow past this and quietly destabilize
    // training long before anything looked broken.
    std::printf("      largest absolute feature: %.3f\n", static_cast<double>(worst));
    CHECK(worst < 4.0f);
}

KEYUMI_TEST(both_seats_see_the_same_thing_at_spawn) {
    const GameConfig config;
    GameState state;
    game_state_reset(state, config, 1);

    // The duel spawns reflect into each other and the right-hand seat's view
    // is reflected, so at tick zero the two observations must be identical.
    // This is the whole reason one network can play both sides.
    CHECK(!observation_mirrored(config, 0));
    CHECK(observation_mirrored(config, 1));
    check_identical(encode(state, config, 0), encode(state, config, 1), 1e-5f);
}

KEYUMI_TEST(mirrored_play_produces_mirrored_observations) {
    const GameConfig config;

    // Build two states that are left-right reflections of each other, with
    // the seats swapped, and check seat 0 of one sees what seat 1 of the
    // other does.
    GameState original;
    game_state_reset(original, config, 11);
    original.players[0].position = Vec2(fx_from_double(-3.0), fx_from_double(2.0));
    original.players[1].position = Vec2(fx_from_double(4.0), fx_from_double(-1.0));
    original.players[0].velocity = Vec2(fx_from_double(1.5), fx_from_double(-2.0));
    original.players[1].velocity = Vec2(fx_from_double(-0.5), fx_from_double(3.0));
    original.players[0].aim = deg(30.0);
    original.players[1].aim = deg(200.0);
    original.players[0].hp = 70;
    original.players[1].hp = 40;

    GameState swapped = original;
    swapped.players[0] = original.players[1];
    swapped.players[1] = original.players[0];
    for (PlayerState& player : swapped.players) {
        player.position = Vec2(-player.position.x, player.position.y);
        player.velocity = Vec2(-player.velocity.x, player.velocity.y);
        player.aim = static_cast<angle_t>(kAngleHalf - player.aim);
        player.sword_aim = static_cast<angle_t>(kAngleHalf - player.sword_aim);
    }

    check_identical(encode(original, config, 1), encode(swapped, config, 0), 1e-4f);
}

KEYUMI_TEST(the_mirror_keeps_gravity_pointing_down) {
    GameConfig config;
    config.gravity_player = fx_from_double(30.0);
    GameState state;
    game_state_reset(state, config, 1);

    // A reflection flips left and right but never up and down, so "up" in
    // the policy's frame is up in the world for both seats.
    const std::int32_t up[kActionComponents] = {3, 16, 0, 0, 0, 1};
    for (int seat = 0; seat < 2; ++seat) {
        const PlayerInput input = decode_action(up, seat, config);
        CHECK_EQ(input.move_x, 0);
        CHECK_EQ(input.move_y, 1);
        CHECK_EQ(input.aim, kAngleQuarter);
        CHECK(input.pressed(kButtonJump));
    }
}

KEYUMI_TEST(actions_are_mirrored_back_into_world_space) {
    const GameConfig config;

    // Action index 1 is "move along +x" in the policy's own frame.
    const std::int32_t move_right[kActionComponents] = {1, 0, 0, 0, 0, 0};

    const PlayerInput seat0 = decode_action(move_right, 0, config);
    const PlayerInput seat1 = decode_action(move_right, 1, config);

    // Seat 0's frame is the world's; seat 1's is reflected left to right.
    CHECK_EQ(seat0.move_x, 1);
    CHECK_EQ(seat0.move_y, 0);
    CHECK_EQ(seat0.aim, 0);

    CHECK_EQ(seat1.move_x, -1);
    CHECK_EQ(seat1.move_y, 0);
    CHECK_EQ(seat1.aim, kAngleHalf);
}

KEYUMI_TEST(the_mirror_can_be_forced_per_seat) {
    GameConfig config;
    config.players[0].mirror_observation = 1;
    config.players[1].mirror_observation = 0;
    CHECK(observation_mirrored(config, 0));
    CHECK(!observation_mirrored(config, 1));
}

KEYUMI_TEST(every_move_action_is_a_distinct_direction) {
    const GameConfig config;

    bool seen[3][3] = {};
    for (std::int32_t move = 0; move < 9; ++move) {
        const std::int32_t action[kActionComponents] = {move, 0, 0, 0, 0, 0};
        const PlayerInput input = decode_action(action, 0, config);

        CHECK(input.move_x >= -1 && input.move_x <= 1);
        CHECK(input.move_y >= -1 && input.move_y <= 1);

        bool& slot = seen[input.move_x + 1][input.move_y + 1];
        CHECK(!slot);  // nine actions, nine distinct cells
        slot = true;
    }
    // Index 0 is the idle cell.
    CHECK(seen[1][1]);
}

KEYUMI_TEST(aim_buckets_cover_the_circle) {
    const GameConfig config;

    for (std::int32_t bucket = 0; bucket < static_cast<std::int32_t>(kAimBuckets); ++bucket) {
        const std::int32_t action[kActionComponents] = {0, bucket, 0, 0, 0, 0};
        const PlayerInput input = decode_action(action, 0, config);
        CHECK_EQ(input.aim, angle_from_bucket(static_cast<std::uint32_t>(bucket), kAimBuckets));
    }

    // Out-of-range indices are clamped rather than wrapping into nonsense.
    const std::int32_t high[kActionComponents] = {99, 9999, 1, 1, 1, 1};
    const PlayerInput clamped = decode_action(high, 0, config);
    CHECK_EQ(clamped.aim, angle_from_bucket(kAimBuckets - 1, kAimBuckets));
    CHECK(clamped.pressed(kButtonSwing));
    CHECK(clamped.pressed(kButtonShoot));
    CHECK(clamped.pressed(kButtonDash));
    CHECK(clamped.pressed(kButtonJump));
}

KEYUMI_TEST(buttons_decode_independently) {
    const GameConfig config;

    for (std::int32_t mask = 0; mask < 16; ++mask) {
        const std::int32_t action[kActionComponents] = {0, 0, mask & 1, (mask >> 1) & 1, (mask >> 2) & 1,
                                                        (mask >> 3) & 1};
        const PlayerInput input = decode_action(action, 0, config);
        CHECK_EQ(input.pressed(kButtonSwing), (mask & 1) != 0);
        CHECK_EQ(input.pressed(kButtonShoot), ((mask >> 1) & 1) != 0);
        CHECK_EQ(input.pressed(kButtonDash), ((mask >> 2) & 1) != 0);
        CHECK_EQ(input.pressed(kButtonJump), ((mask >> 3) & 1) != 0);
    }
}

KEYUMI_TEST(actions_round_trip_through_encode) {
    const GameConfig config = four_player_config();

    for (int seat = 0; seat < config.active_players(); ++seat) {
        for (std::int32_t move = 0; move < 9; ++move) {
            for (std::int32_t bucket = 0; bucket < static_cast<std::int32_t>(kAimBuckets); bucket += 7) {
                for (std::int32_t buttons = 0; buttons < 16; ++buttons) {
                    const std::int32_t original[kActionComponents] = {
                        move, bucket, buttons & 1, (buttons >> 1) & 1, (buttons >> 2) & 1, (buttons >> 3) & 1};
                    const PlayerInput input = decode_action(original, seat, config);

                    std::int32_t recovered[kActionComponents] = {};
                    encode_action(input, seat, config, recovered);

                    for (int i = 0; i < kActionComponents; ++i) {
                        CHECK_EQ(recovered[i], original[i]);
                    }
                }
            }
        }
    }
}

KEYUMI_TEST(scripted_input_survives_action_encoding) {
    const GameConfig config;

    // A scripted policy aims on the bucket grid already, so routing it through
    // the discrete action space must not change how it plays.
    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
        GameState direct;
        GameState routed;
        game_state_reset(direct, config, seed);
        game_state_reset(routed, config, seed);

        ScriptedPolicy a(0.9);
        ScriptedPolicy b(0.9);
        ScriptedPolicy c(0.9);
        ScriptedPolicy d(0.9);
        a.reset(seed);
        b.reset(seed + 1);
        c.reset(seed);
        d.reset(seed + 1);
        IPolicy* plain[2] = {&a, &b};
        IPolicy* through[2] = {&c, &d};

        for (int tick = 0; tick < 400 && !direct.finished(); ++tick) {
            PlayerInput plain_inputs[kMaxPlayers];
            PlayerInput routed_inputs[kMaxPlayers];
            for (int seat = 0; seat < 2; ++seat) {
                plain_inputs[seat] = plain[seat]->act(direct, config, seat);

                std::int32_t action[kActionComponents] = {};
                encode_action(through[seat]->act(routed, config, seat), seat, config, action);
                routed_inputs[seat] = decode_action(action, seat, config);
            }
            simulate_tick(direct, config, plain_inputs);
            simulate_tick(routed, config, routed_inputs);
        }

        CHECK_EQ(routed.hash(), direct.hash());
    }
}

KEYUMI_TEST(other_players_are_listed_nearest_first_with_allegiance) {
    const GameConfig config = four_player_config();
    GameState state;
    game_state_reset(state, config, 1);
    state.players[0].position = Vec2(0, 0);
    state.players[1].position = Vec2(fx_from_double(5.0), 0);   // ally, middle
    state.players[2].position = Vec2(fx_from_double(2.0), 0);   // enemy, nearest
    state.players[3].position = Vec2(fx_from_double(-9.0), 0);  // enemy, furthest

    const std::vector<float> observed = encode(state, config, 0);
    const auto slot = [&](int index) { return kPlayersBase + index * kPlayerFeatures; };
    // Occupied, allegiance, then the offset in arena-relative units.
    CHECK_EQ(at(observed, slot(0)), 1.0f);
    CHECK_EQ(at(observed, slot(0) + 1), -1.0f);
    CHECK(std::fabs(at(observed, slot(0) + 2) - 2.0f / 16.0f) < 1e-4f);
    CHECK_EQ(at(observed, slot(1) + 1), 1.0f);
    CHECK_EQ(at(observed, slot(2) + 1), -1.0f);
    // Seats beyond the match are empty slots.
    CHECK_EQ(at(observed, slot(3)), 0.0f);
    // One of two enemies and the one ally are standing.
    state.players[3].alive = 0;
    const std::vector<float> after = encode(state, config, 0);
    CHECK(std::fabs(at(after, kGlobalBase + 6) - 0.5f) < 1e-6f);
    CHECK_EQ(at(after, kGlobalBase + 7), 1.0f);
}

KEYUMI_TEST(a_loadout_is_visible_to_everyone) {
    GameConfig config;
    config.players[1].has_sword = 1;
    config.players[1].has_bow = 0;
    config.players[1].has_jump = 0;
    GameState state;
    game_state_reset(state, config, 1);

    const std::vector<float> mine = encode(state, config, 1);
    CHECK_EQ(at(mine, 25), 1.0f);  // sword
    CHECK_EQ(at(mine, 26), 0.0f);  // bow
    CHECK_EQ(at(mine, 27), 1.0f);  // dash
    CHECK_EQ(at(mine, 28), 0.0f);  // jump

    const std::vector<float> theirs = encode(state, config, 0);
    const int loadout = kPlayersBase + kPlayerFeatures - 4;
    CHECK_EQ(at(theirs, loadout + 0), 1.0f);
    CHECK_EQ(at(theirs, loadout + 1), 0.0f);
}

KEYUMI_TEST(monsters_fill_their_own_slots) {
    GameConfig config;
    config.mode = kModePvm;
    CHECK(config_apply_text("[ability.shot]\ntype = \"projectile\"\n[monster.archer]\nabilities = [\"shot\"]\n", config).ok);
    GameState state;
    game_state_reset(state, config, 1);
    Monster& monster = state.monsters[5];
    monster.active = 1;
    monster.kind = 0;
    monster.hp = config.monster_kinds[0].hp / 2;
    monster.phase = MonsterPhase::Startup;
    monster.position = Vec2(fx_from_double(-4.0), fx_from_double(3.0));

    const std::vector<float> observed = encode(state, config, 0);
    CHECK_EQ(at(observed, kMonstersBase), 1.0f);
    CHECK(std::fabs(at(observed, kMonstersBase + 6) - 0.5f) < 1e-6f);  // hp
    CHECK_EQ(at(observed, kMonstersBase + 7), 1.0f);                   // winding up
    CHECK_EQ(at(observed, kMonstersBase + 11), 1.0f);                  // ranged
    CHECK_EQ(at(observed, kMonstersBase + kMonsterFeatures), 0.0f);    // second slot empty
    CHECK_EQ(at(observed, kGlobalBase + 2), 1.0f);                     // pvm
}

KEYUMI_TEST(wall_rays_see_walls_and_edges) {
    GameConfig config;
    test::classic(config);
    test::top_down_pillars(config);  // central pillar, faces at x = -0.5 and 0.5
    config.wrap_x = 0;
    GameState state;
    game_state_reset(state, config, 1);
    state.players[0].position = Vec2(fx_from_double(-3.0), 0);

    const std::vector<float> observed = encode(state, config, 0);
    // Ray 0 points right, 2.5 units to the pillar.
    CHECK(std::fabs(at(observed, kRaysBase) - 2.5f / kWallRayRange) < 1e-3f);
    // Ray 8 points left, 13 units to the solid edge, past the sensor range.
    CHECK_EQ(at(observed, kRaysBase + 8), 1.0f);
    // Ray 12 points down, 9 units to the floor.
    CHECK(std::fabs(at(observed, kRaysBase + 12) - 9.0f / kWallRayRange) < 1e-3f);
}

KEYUMI_TEST(wall_rays_match_their_exact_definition) {
    // The sensors are computed in bulk in floats; ray_distance is what each
    // one means. Random levels, mixing walls, both kinds of platform, solid
    // and wrapping edges, and origins inside walls, on both sides of the
    // mirror, have to agree to well within what a policy could notice.
    Rng rng;
    rng.seed(7);
    const auto uniform = [&](double low, double high) {
        return fx_from_double(low) + static_cast<fx>(rng.below(static_cast<std::uint32_t>(
                                         fx_from_double(high) - fx_from_double(low))));
    };
    float worst = 0.0f;
    for (int trial = 0; trial < 400; ++trial) {
        GameConfig config;
        config.wrap_x = static_cast<std::int32_t>(rng.below(2));
        config.wrap_y = static_cast<std::int32_t>(rng.below(2));
        config.wall_count = static_cast<std::int32_t>(1 + rng.below(8));
        for (int i = 0; i < config.wall_count; ++i) {
            config.walls[i] = WallBox{Vec2(uniform(-16, 16), uniform(-9, 9)), Vec2(uniform(0.2, 3), uniform(0.2, 3))};
        }
        config.platform_count = static_cast<std::int32_t>(rng.below(6));
        for (int i = 0; i < config.platform_count; ++i) {
            config.platforms[i] = Platform{Vec2(uniform(-16, 16), uniform(-9, 9)), uniform(0.5, 4),
                                           static_cast<std::int32_t>(rng.below(2))};
        }
        GameState state;
        game_state_reset(state, config, 1);
        state.players[0].position = Vec2(uniform(-16, 16), uniform(-9, 9));

        for (const int mirror : {0, 1}) {
            config.players[0].mirror_observation = mirror;
            const std::vector<float> observed = encode(state, config, 0);
            for (int ray = 0; ray < kWallRays; ++ray) {
                const auto local = static_cast<angle_t>(static_cast<std::uint32_t>(ray) * (kAngleSteps / kWallRays));
                const angle_t heading = mirror != 0 ? static_cast<angle_t>(kAngleHalf - local) : local;
                const fx range = fx_from_int(kWallRayRange);
                const float exact =
                    fx_to_float(ray_distance(state.players[0].position, vec_from_angle(heading), range, state.world)) /
                    static_cast<float>(kWallRayRange);
                worst = std::fmax(worst, std::fabs(at(observed, kRaysBase + ray) - exact));
            }
        }
    }
    std::printf("      largest difference from ray_distance: %.2e\n", static_cast<double>(worst));
    CHECK(worst < 1e-4f);
}

KEYUMI_TEST(the_world_block_follows_gravity_wrapping_and_a_telegraphed_turn) {
    GameConfig config;
    config.gravity_player = fx_from_int(30);
    config.gravity_arrow = fx_from_int(8);
    config.wrap_y = 1;
    config.world_event_count = 1;
    WorldEvent& turn = config.world_events[0];
    turn.at = 100;
    turn.warn = 40;
    turn.action = kWorldTurnGravity;
    turn.angle = kAngleQuarter;  // down turns to the right
    GameState state;
    game_state_reset(state, config, 1);

    std::vector<float> observed = encode(state, config, 0);
    CHECK(std::fabs(at(observed, kWorldBase + 0)) < 1e-4f);         // pulling straight down
    CHECK(std::fabs(at(observed, kWorldBase + 1) + 1.0f) < 1e-4f);
    CHECK(std::fabs(at(observed, kWorldBase + 2) - 0.75f) < 1e-6f);  // 30 of 40
    CHECK(std::fabs(at(observed, kWorldBase + 3) - 0.2f) < 1e-6f);   // 8 of 40
    CHECK_EQ(at(observed, kWorldBase + 4), 1.0f);
    CHECK_EQ(at(observed, kWorldBase + 5), 1.0f);
    CHECK_EQ(at(observed, kWorldBase + 6), 0.0f);  // not yet being warned
    CHECK_EQ(at(observed, kWorldBase + 7), 0.0f);

    // Halfway through the warning, pointing where gravity is about to go,
    // and reflected for a seat that sees the world mirrored.
    state.tick = 80;
    observed = encode(state, config, 0);
    CHECK(std::fabs(at(observed, kWorldBase + 6) - 0.5f) < 1e-6f);
    CHECK(std::fabs(at(observed, kWorldBase + 7) - 1.0f) < 1e-4f);
    CHECK(std::fabs(at(observed, kWorldBase + 8)) < 1e-4f);
    config.players[0].mirror_observation = 1;
    observed = encode(state, config, 0);
    CHECK(std::fabs(at(observed, kWorldBase + 7) + 1.0f) < 1e-4f);
}

KEYUMI_TEST(batch_matches_a_single_simulation) {
    const GameConfig config;
    constexpr int kCount = 8;
    BatchSim batch(kCount, config, 42);
    const auto seats = static_cast<std::size_t>(batch.seats());

    // Mirror the batch with standalone states seeded the same way.
    std::vector<GameState> reference(kCount);
    for (int i = 0; i < kCount; ++i) reference[static_cast<std::size_t>(i)] = batch.state(i);

    std::vector<std::int32_t> actions(static_cast<std::size_t>(kCount) * seats * kActionComponents);
    std::vector<float> observations(static_cast<std::size_t>(kCount) * seats * kObservationSize);
    std::vector<std::int32_t> events(static_cast<std::size_t>(kCount) * seats * kEventChannelCount);
    std::vector<std::uint8_t> dones(kCount);
    std::vector<std::int8_t> winners(kCount);
    std::vector<float> terminal(static_cast<std::size_t>(kCount) * seats * kObservationSize);

    Rng rng;
    rng.seed(99);

    for (int tick = 0; tick < 300; ++tick) {
        for (auto& value : actions) value = 0;
        for (std::size_t env = 0; env < kCount; ++env) {
            for (std::size_t seat = 0; seat < seats; ++seat) {
                const std::size_t base = (env * seats + seat) * kActionComponents;
                actions[base + 0] = static_cast<std::int32_t>(rng.below(9));
                actions[base + 1] = static_cast<std::int32_t>(rng.below(kAimBuckets));
                for (int button = 2; button < kActionComponents; ++button) {
                    actions[base + static_cast<std::size_t>(button)] = static_cast<std::int32_t>(rng.below(2));
                }
            }
        }

        batch.step(actions.data(), observations.data(), events.data(), dones.data(), winners.data(),
                   terminal.data());

        for (int env = 0; env < kCount; ++env) {
            GameState& single = reference[static_cast<std::size_t>(env)];
            if (single.finished()) continue;

            PlayerInput inputs[kMaxPlayers];
            for (std::size_t seat = 0; seat < seats; ++seat) {
                const std::size_t base = (static_cast<std::size_t>(env) * seats + seat) * kActionComponents;
                inputs[seat] = decode_action(actions.data() + base, static_cast<int>(seat), config);
            }
            simulate_tick(single, config, inputs);

            // Once the batch auto-resets an env the two diverge by design, so
            // only compare while the reference is still live.
            if (!single.finished()) {
                CHECK_EQ(batch.state(env).hash(), single.hash());
            }
        }
    }
}

KEYUMI_TEST(batch_buffers_follow_the_player_count) {
    GameConfig config = four_player_config();
    BatchSim batch(2, config, 3);
    CHECK_EQ(batch.seats(), 4);

    // Every seat of every match gets an observation, and nothing past them.
    std::vector<float> observations(static_cast<std::size_t>(2 * 4) * kObservationSize + 1, -7.0f);
    batch.observe(observations.data());
    for (int slot = 0; slot < 2 * 4; ++slot) {
        CHECK(observations[static_cast<std::size_t>(slot) * kObservationSize] != -7.0f);
    }
    CHECK_EQ(observations.back(), -7.0f);
}

KEYUMI_TEST(finished_matches_restart_themselves) {
    GameConfig config;
    config.round_time = 30;  // force frequent terminations
    BatchSim batch(4, config, 7);
    const auto seats = static_cast<std::size_t>(batch.seats());

    std::vector<std::int32_t> actions(4 * seats * kActionComponents, 0);
    std::vector<float> observations(4 * seats * kObservationSize);
    std::vector<float> terminal(4 * seats * kObservationSize, -999.0f);
    std::vector<std::uint8_t> dones(4);
    std::vector<std::int8_t> winners(4);

    int terminations = 0;
    for (int tick = 0; tick < 100; ++tick) {
        batch.step(actions.data(), observations.data(), nullptr, dones.data(), winners.data(), terminal.data());
        for (int env = 0; env < 4; ++env) {
            if (dones[static_cast<std::size_t>(env)] == 0) continue;
            ++terminations;
            // Freshly reset, so the match is live again with a zeroed clock.
            CHECK_EQ(batch.state(env).tick, 0u);
            CHECK(!batch.state(env).finished());
            // The terminal observation was captured before the reset.
            CHECK(terminal[static_cast<std::size_t>(env) * seats * kObservationSize] != -999.0f);
        }
    }

    CHECK(terminations >= 8);
    CHECK_EQ(batch.episodes_completed(), static_cast<std::uint64_t>(terminations));
}

KEYUMI_TEST(batch_is_reproducible_from_its_seed) {
    const GameConfig config;
    constexpr int kCount = 6;

    const auto run = [&](std::uint64_t seed) {
        BatchSim batch(kCount, config, seed);
        std::vector<std::int32_t> actions(static_cast<std::size_t>(kCount * batch.seats()) * kActionComponents);
        Rng rng;
        rng.seed(5);
        for (int tick = 0; tick < 200; ++tick) {
            for (auto& value : actions) value = static_cast<std::int32_t>(rng.below(2));
            batch.step(actions.data(), nullptr, nullptr, nullptr, nullptr, nullptr);
        }
        std::uint64_t digest = 0;
        for (int env = 0; env < kCount; ++env) digest ^= batch.state(env).hash();
        return digest;
    };

    CHECK_EQ(run(123), run(123));
    CHECK(run(123) != run(124));
}

KEYUMI_TEST(batch_envs_are_independent) {
    const GameConfig config;
    BatchSim batch(4, config, 5);

    // Distinct seeds mean the matches should not be identical copies, even
    // though they all start from the same spawn layout.
    bool all_equal = true;
    const std::uint64_t first = batch.state(0).rng.state;
    for (int env = 1; env < 4; ++env) {
        if (batch.state(env).rng.state != first) all_equal = false;
    }
    CHECK(!all_equal);
}

KEYUMI_TEST_MAIN("observation")
