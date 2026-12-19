// The guarantees rollback netcode and reproducible training both rest on.
//
// If any of these fail, the cause is almost always a new float sneaking into
// the simulation, uninitialized state, or an iteration order that depends on
// something other than the inputs.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>

#include "keyumi/batch_sim.hpp"
#include "keyumi/config_io.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {
#if defined(__SANITIZE_ADDRESS__)
constexpr bool kSanitized = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(undefined_behavior_sanitizer)
constexpr bool kSanitized = true;
#else
constexpr bool kSanitized = false;
#endif
#else
constexpr bool kSanitized = false;
#endif
}  // namespace

namespace {

// A reproducible stream of plausible inputs: random enough to reach odd
// corners of the state space, structured enough that buttons are held across
// several frames the way a real player holds them.
struct InputTape {
    std::vector<PlayerInput> frames;

    static InputTape make(int ticks, std::uint64_t seed) {
        InputTape tape;
        tape.frames.resize(static_cast<std::size_t>(ticks) * kMaxPlayers);

        Rng rng;
        rng.seed(seed);
        PlayerInput held[kMaxPlayers];
        int hold_remaining = 0;

        for (int tick = 0; tick < ticks; ++tick) {
            if (hold_remaining <= 0) {
                hold_remaining = 1 + static_cast<int>(rng.below(8));
                for (auto& input : held) {
                    input.move_x = static_cast<std::int8_t>(static_cast<int>(rng.below(3)) - 1);
                    input.move_y = static_cast<std::int8_t>(static_cast<int>(rng.below(3)) - 1);
                    input.aim = rng.next_angle();
                    input.buttons = static_cast<std::uint8_t>(rng.below(16));
                }
            }
            --hold_remaining;
            for (int seat = 0; seat < kMaxPlayers; ++seat) {
                tape.frames[static_cast<std::size_t>(tick) * kMaxPlayers + static_cast<std::size_t>(seat)] =
                    held[seat];
            }
        }
        return tape;
    }

    [[nodiscard]] const PlayerInput* at(int tick) const {
        return frames.data() + static_cast<std::size_t>(tick) * kMaxPlayers;
    }
};

// Runs `ticks` frames, restarting the match whenever it ends so the run
// always covers the full length rather than stopping at the first knockout.
std::uint64_t run_tape(const GameConfig& config, const InputTape& tape, int ticks, std::uint64_t seed) {
    GameState state;
    game_state_reset(state, config, seed);

    std::uint64_t digest = 0;
    for (int tick = 0; tick < ticks; ++tick) {
        if (state.finished()) game_state_reset(state, config, seed + static_cast<std::uint64_t>(tick));
        simulate_tick(state, config, tape.at(tick));
        // Fold every intermediate state in, so a divergence anywhere shows up
        // rather than only one that survives to the final frame.
        digest = digest * 1099511628211ULL ^ state.hash();
    }
    return digest;
}

}  // namespace

KEYUMI_TEST(identical_inputs_produce_identical_runs) {
    const GameConfig config;
    constexpr int kTicks = 10000;

    for (std::uint64_t seed = 1; seed <= 4; ++seed) {
        const InputTape tape = InputTape::make(kTicks, seed);
        const std::uint64_t first = run_tape(config, tape, kTicks, seed);
        const std::uint64_t second = run_tape(config, tape, kTicks, seed);
        CHECK_EQ(first, second);
    }
}

KEYUMI_TEST(a_different_seed_diverges) {
    const GameConfig config;
    constexpr int kTicks = 2000;
    const InputTape tape = InputTape::make(kTicks, 1);

    // Seeds only affect spawn jitter and the state RNG, but the digest must
    // still notice; if it does not, the hash is ignoring live state.
    const std::uint64_t first = run_tape(config, tape, kTicks, 1);
    const std::uint64_t second = run_tape(config, tape, kTicks, 2);
    CHECK(first != second);
}

KEYUMI_TEST(single_frame_input_changes_propagate) {
    const GameConfig config;
    constexpr int kTicks = 1200;
    constexpr int kTrials = 40;

    // Seat 0 never swings in the baseline. A random tape mashes the button on
    // roughly half of all frames, and a swing plus its cooldown occupies 39,
    // so almost no individual frame is one where a press could start anything
    // and flipping a bit there is correctly a no-op. Starting from a tape
    // that never swings makes every perturbation one that must take effect.
    InputTape baseline = InputTape::make(kTicks, 9);
    for (int tick = 0; tick < kTicks; ++tick) {
        baseline.frames[static_cast<std::size_t>(tick) * kMaxPlayers].buttons &=
            static_cast<std::uint8_t>(~kButtonSwing);
    }
    const std::uint64_t original = run_tape(config, baseline, kTicks, 1);

    for (int trial = 0; trial < kTrials; ++trial) {
        InputTape tape = baseline;
        const int frame = 40 + trial * 25;
        tape.frames[static_cast<std::size_t>(frame) * kMaxPlayers].buttons |= kButtonSwing;

        if (run_tape(config, tape, kTicks, 1) == original) {
            std::printf("      a swing added at frame %d left the run unchanged\n", frame);
            CHECK(false);
        }
    }
}

KEYUMI_TEST(a_snapshot_is_just_a_memcpy) {
    const GameConfig config;
    constexpr int kTicks = 800;
    const InputTape tape = InputTape::make(kTicks, 3);

    GameState live;
    game_state_reset(live, config, 5);
    for (int tick = 0; tick < 400; ++tick) simulate_tick(live, config, tape.at(tick));

    // Byte-for-byte copy, the operation rollback netcode performs every frame.
    GameState snapshot;
    std::memcpy(&snapshot, &live, sizeof(GameState));
    CHECK_EQ(snapshot.hash(), live.hash());

    for (int tick = 400; tick < kTicks; ++tick) {
        simulate_tick(live, config, tape.at(tick));
        simulate_tick(snapshot, config, tape.at(tick));
    }
    CHECK_EQ(snapshot.hash(), live.hash());
}

KEYUMI_TEST(rollback_and_resimulate_reaches_the_same_state) {
    const GameConfig config;
    constexpr int kTicks = 1500;
    const InputTape tape = InputTape::make(kTicks, 17);

    GameState state;
    game_state_reset(state, config, 11);

    // The real rollback loop: every few frames, rewind and replay what was
    // just simulated. The result has to be indistinguishable from never
    // having rewound at all.
    GameState reference;
    game_state_reset(reference, config, 11);
    for (int tick = 0; tick < kTicks; ++tick) simulate_tick(reference, config, tape.at(tick));

    constexpr int kRollbackDepth = 7;
    for (int tick = 0; tick < kTicks; ++tick) {
        simulate_tick(state, config, tape.at(tick));

        if (tick >= kRollbackDepth && tick % 13 == 0) {
            const int rewind_to = tick - kRollbackDepth + 1;

            // Rebuild the earlier state by replaying from the start, then
            // re-advance to where we were.
            GameState rewound;
            game_state_reset(rewound, config, 11);
            for (int replay = 0; replay < rewind_to; ++replay) {
                simulate_tick(rewound, config, tape.at(replay));
            }
            for (int replay = rewind_to; replay <= tick; ++replay) {
                simulate_tick(rewound, config, tape.at(replay));
            }
            CHECK_EQ(rewound.hash(), state.hash());
        }
    }

    CHECK_EQ(state.hash(), reference.hash());
}

KEYUMI_TEST(a_reset_state_has_no_residue) {
    const GameConfig config;
    constexpr int kTicks = 900;
    const InputTape tape = InputTape::make(kTicks, 21);

    // Reset after a busy match must be indistinguishable from a reset on a
    // fresh object, or padding and stale arrow slots would leak between
    // episodes and quietly correlate them.
    GameState used;
    game_state_reset(used, config, 4);
    for (int tick = 0; tick < kTicks; ++tick) {
        if (used.finished()) break;
        simulate_tick(used, config, tape.at(tick));
    }
    game_state_reset(used, config, 77);

    GameState fresh;
    game_state_reset(fresh, config, 77);

    CHECK_EQ(used.hash(), fresh.hash());
    CHECK_EQ(std::memcmp(&used, &fresh, sizeof(GameState)), 0);
}

KEYUMI_TEST(config_changes_are_visible_in_the_outcome) {
    constexpr int kTicks = 600;
    const InputTape tape = InputTape::make(kTicks, 31);

    GameConfig baseline;
    GameConfig tweaked;
    tweaked.players[0].move_speed = baseline.players[0].move_speed + fx_from_double(0.01);

    CHECK(baseline.hash() != tweaked.hash());
    CHECK(run_tape(baseline, tape, kTicks, 1) != run_tape(tweaked, tape, kTicks, 1));
}

KEYUMI_TEST(batched_and_single_runs_agree) {
    const GameConfig config;
    constexpr int kTicks = 500;

    // One match inside a batch must evolve exactly as it would alone.
    BatchSim batch(3, config, 1);
    GameState single = batch.state(1);

    const auto seats = static_cast<std::size_t>(batch.seats());
    std::vector<std::int32_t> actions(3 * seats * kActionComponents, 0);
    Rng rng;
    rng.seed(44);

    for (int tick = 0; tick < kTicks; ++tick) {
        for (auto& value : actions) value = static_cast<std::int32_t>(rng.below(4));

        batch.step(actions.data(), nullptr, nullptr, nullptr, nullptr, nullptr);

        if (single.finished()) break;
        PlayerInput inputs[kMaxPlayers];
        for (int seat = 0; seat < batch.seats(); ++seat) {
            const auto base = (seats + static_cast<std::size_t>(seat)) * kActionComponents;
            inputs[seat] = decode_action(actions.data() + base, seat, config);
        }
        simulate_tick(single, config, inputs);

        if (!single.finished()) CHECK_EQ(batch.state(1).hash(), single.hash());
    }
}

KEYUMI_TEST(walls_pickups_and_bursts_are_deterministic) {
    // Pickups arriving constantly and short arrow lives mean special arrows,
    // explosions, and wall ricochets all happen many times over a run.
    GameConfig config;
    CHECK(config_apply_text("map = \"crossroads\"\n", config, std::string(KEYUMI_SOURCE_DIR) + "/config").ok);
    config.pickup_interval = 20;
    config.pickup_lifetime = 90;
    config.pickup_radius = fx_from_double(1.5);
    config.arrow_lifetime = 50;
    constexpr int kTicks = 6000;

    for (std::uint64_t seed = 1; seed <= 3; ++seed) {
        const InputTape tape = InputTape::make(kTicks, seed + 100);
        CHECK_EQ(run_tape(config, tape, kTicks, seed), run_tape(config, tape, kTicks, seed));
    }

    // The busy run really did exercise the new state, and a snapshot taken in
    // the middle of it continues identically.
    const InputTape tape = InputTape::make(kTicks, 5);
    GameState live;
    game_state_reset(live, config, 9);
    int pickups_taken = 0;
    int bursts = 0;
    for (int tick = 0; tick < 3000; ++tick) {
        if (live.finished()) game_state_reset(live, config, 9 + static_cast<std::uint64_t>(tick));
        simulate_tick(live, config, tape.at(tick));
        pickups_taken += live.events.pickups_taken[0] + live.events.pickups_taken[1];
        for (int i = 0; i < live.events.fx_count; ++i) bursts += live.events.fx[i].kind == FxKind::Explosion;
    }
    GameState snapshot;
    std::memcpy(&snapshot, &live, sizeof(GameState));
    for (int tick = 3000; tick < kTicks; ++tick) {
        if (live.finished()) break;
        simulate_tick(live, config, tape.at(tick));
        simulate_tick(snapshot, config, tape.at(tick));
        pickups_taken += live.events.pickups_taken[0] + live.events.pickups_taken[1];
        for (int i = 0; i < live.events.fx_count; ++i) bursts += live.events.fx[i].kind == FxKind::Explosion;
    }
    std::printf("      %d pickups taken, %d explosions\n", pickups_taken, bursts);
    CHECK(pickups_taken > 0);
    CHECK(bursts > 0);
    CHECK_EQ(snapshot.hash(), live.hash());
}

namespace {

// Everything new at once: a full lobby, gravity with platforms to land on and
// drop through, per-seat loadouts, and in PvM a stage of every monster kind.
GameConfig busy_lobby(bool pvm) {
    GameConfig config;
    const auto result = config_apply_text(
        "include = \"monsters.toml\"\n"
        "[match]\nplayer_count = 8\npickup_interval = 60\n"
        "[level.arena]\nhalf_width = 24\nhalf_height = 12\nspawn_separation = 18\nwrap = { y = false }\n"
        "[level.gravity]\nplayer = 30\n"
        "[level]\n"
        "walls = [{ center = [0, -11], half = [1, 1] }]\n"
        "platforms = [{ center = [-8, -6], half_length = 3 }, { center = [8, -6], half_length = 3 },"
        " { center = [0, -2], half_length = 4 }, { center = [-14, 2], half_length = 3, vertical = true }]\n"
        // The level keeps changing under everyone, so every check below also
        // covers a world that a snapshot, a rollback, or a reset has to carry.
        "events = [\n"
        "  { at = 150, every = 300, warn = 60, turn_gravity = 90 },\n"
        "  { at = 220, every = 400, wrap_y = \"toggle\" },\n"
        "  { at = 260, every = 500, wall = 1, to = [4, -10] },\n"
        "  { at = 340, every = 450, platform = 2, to = [6, -3], half_length = 2 },\n"
        "  { at = 900, player_gravity = 0 },\n"
        "  { at = 1300, player_gravity = 30 },\n"
        "]\n"
        "[player.2]\nhas_bow = false\nsword_max_targets = 3\n"
        "[player.3]\nhas_sword = false\n"
        "[player.5]\nteam = 0\n"
        "[[stages]]\n[[stages.waves]]\nspawns = [\n"
        "  { monster = \"grunt\", count = 4, delay = 0, interval = 20 },\n"
        "  { monster = \"archer\", count = 3, delay = 30, interval = 30 },\n"
        "  { monster = \"bat\", count = 5, delay = 10, interval = 10 },\n"
        "  { monster = \"shaman\", count = 1, delay = 0 },\n"
        "  { monster = \"totem\", count = 1, delay = 0 },\n"
        "]\n"
        "[[stages.waves]]\ntrigger = \"remaining\"\nalive = 6\nspawns = [\n"
        "  { monster = \"slime\", count = 4, delay = 0, interval = 10, per_player = 1 },\n"
        "  { monster = \"wolf\", count = 3, delay = 0, interval = 10 },\n"
        "  { monster = \"brute\", count = 1, delay = 0 },\n"
        "  { monster = \"imp\", count = 2, delay = 0, interval = 20 },\n"
        "]\n"
        "[[stages]]\n[[stages.waves]]\nspawns = [{ monster = \"grunt\", count = 6, delay = 0, interval = 10 }]\n",
        config, std::string(KEYUMI_SOURCE_DIR) + "/config");
    if (!result.ok) std::printf("      busy lobby: %s\n", result.errors.front().c_str());
    config.mode = pvm ? kModePvm : kModePvp;
    config.round_time = pvm ? 0 : 3600;
    return config;
}

}  // namespace

KEYUMI_TEST(a_busy_lobby_replays_and_rolls_back_identically) {
    for (const bool pvm : {false, true}) {
        const GameConfig config = busy_lobby(pvm);
        constexpr int kTicks = 3000;
        const InputTape tape = InputTape::make(kTicks, pvm ? 61 : 60);

        CHECK_EQ(run_tape(config, tape, kTicks, 3), run_tape(config, tape, kTicks, 3));

        // Snapshot mid-run and continue both copies.
        GameState live;
        game_state_reset(live, config, 8);
        int monsters_seen = 0;
        int jumps = 0;
        for (int tick = 0; tick < 1500; ++tick) {
            if (live.finished()) game_state_reset(live, config, 8 + static_cast<std::uint64_t>(tick));
            simulate_tick(live, config, tape.at(tick));
            monsters_seen = std::max(monsters_seen, monsters_alive(live));
            for (int i = 0; i < live.events.fx_count; ++i) jumps += live.events.fx[i].kind == FxKind::Jump;
        }
        std::printf("      %s: up to %d monsters at once, %d jumps\n", pvm ? "pvm" : "pvp", monsters_seen, jumps);
        CHECK(jumps > 0);
        if (pvm) CHECK(monsters_seen > 0);

        GameState snapshot;
        std::memcpy(&snapshot, &live, sizeof(GameState));
        for (int tick = 1500; tick < kTicks && !live.finished(); ++tick) {
            simulate_tick(live, config, tape.at(tick));
            simulate_tick(snapshot, config, tape.at(tick));
        }
        CHECK_EQ(snapshot.hash(), live.hash());
        CHECK_EQ(std::memcmp(&snapshot, &live, sizeof(GameState)), 0);

        // A reset after all that is byte-identical to a fresh one.
        GameState fresh;
        game_state_reset(fresh, config, 77);
        game_state_reset(live, config, 77);
        CHECK_EQ(std::memcmp(&fresh, &live, sizeof(GameState)), 0);
    }
}

KEYUMI_TEST(the_worker_pool_runs_every_index_exactly_once) {
    WorkerPool pool(4);
    for (const std::size_t count : {std::size_t{1}, std::size_t{7}, std::size_t{64}, std::size_t{1001}}) {
        for (int repeat = 0; repeat < 50; ++repeat) {
            std::vector<int> visits(count, 0);
            pool.parallel_for(count, 8, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i) ++visits[i];
            });
            CHECK(std::all_of(visits.begin(), visits.end(), [](int v) { return v == 1; }));
        }
    }
}

KEYUMI_TEST(a_range_that_throws_leaves_the_pool_ready_for_the_next_call) {
    // Thrown on the calling thread, which drains alongside the workers, and
    // then on a worker. The other threads hold their ranges until it has
    // thrown, so they are still in the job when it does, and the call may
    // only throw once they are out: until then they are using the caller's
    // locals. Either way the next call runs every index exactly once.
    WorkerPool pool(4);
    const std::thread::id caller = std::this_thread::get_id();
    for (const bool on_caller : {true, false}) {
        for (int repeat = 0; repeat < 20; ++repeat) {
            std::atomic<bool> threw{false};
            bool caught = false;
            try {
                pool.parallel_for(256, 1, [&](std::size_t, std::size_t) {
                    if ((std::this_thread::get_id() == caller) == on_caller) {
                        threw = true;
                        throw std::runtime_error("this range failed");
                    }
                    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    while (!threw && std::chrono::steady_clock::now() < give_up) std::this_thread::yield();
                });
            } catch (const std::runtime_error&) {
                caught = true;
            }
            CHECK(caught);

            std::vector<int> visits(1001, 0);
            pool.parallel_for(visits.size(), 8, [&](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i) ++visits[i];
            });
            CHECK(std::all_of(visits.begin(), visits.end(), [](int v) { return v == 1; }));
        }
    }
}

KEYUMI_TEST(the_thread_count_does_not_change_a_batch) {
    for (const bool pvm : {false, true}) {
        GameConfig config = busy_lobby(pvm);
        // A short clock ends rounds constantly, so resets land on every tick
        // and in every order the threads could finish in.
        config.round_time = 240;
        constexpr int kEnvs = 37;
        constexpr int kTicks = 900;

        struct Run {
            BatchSim sim;
            std::vector<float> observations, terminal;
            std::vector<std::int32_t> events;
            std::vector<std::uint8_t> dones;
            std::vector<std::int8_t> winners;

            Run(const GameConfig& config, int threads) : sim(kEnvs, config, 11, threads) {
                const auto rows = static_cast<std::size_t>(kEnvs) * static_cast<std::size_t>(sim.seats());
                observations.assign(rows * kObservationSize, 0.0f);
                terminal.assign(rows * kObservationSize, 0.0f);
                events.assign(rows * kEventChannelCount, 0);
                dones.assign(kEnvs, 0);
                winners.assign(kEnvs, 0);
            }
            void step(const std::vector<std::int32_t>& actions) {
                sim.step(actions.data(), observations.data(), events.data(), dones.data(), winners.data(),
                         terminal.data());
            }
        };

        Run serial(config, 1);
        Run threaded(config, 4);
        CHECK_EQ(threaded.sim.threads(), 4);

        std::vector<std::int32_t> actions(
            static_cast<std::size_t>(kEnvs) * static_cast<std::size_t>(serial.sim.seats()) * kActionComponents);
        Rng rng;
        rng.seed(3);
        bool identical = true;
        for (int tick = 0; tick < kTicks; ++tick) {
            for (auto& value : actions) value = static_cast<std::int32_t>(rng.below(4));
            serial.step(actions);
            threaded.step(actions);
            identical = identical && serial.observations == threaded.observations &&
                        serial.terminal == threaded.terminal && serial.events == threaded.events &&
                        serial.dones == threaded.dones && serial.winners == threaded.winners;
        }
        CHECK(identical);
        CHECK(serial.sim.episodes_completed() > static_cast<std::uint64_t>(kEnvs));
        CHECK_EQ(threaded.sim.episodes_completed(), serial.sim.episodes_completed());
        for (int env = 0; env < kEnvs; ++env) CHECK_EQ(threaded.sim.state(env).hash(), serial.sim.state(env).hash());
    }
}

KEYUMI_TEST(throughput_is_fast_enough_to_train_on) {
    const GameConfig config;
    constexpr int kEnvs = 256;
    constexpr int kTicks = 400;

    BatchSim batch(kEnvs, config, 1);
    const auto seats = static_cast<std::size_t>(batch.seats());
    std::vector<std::int32_t> actions(static_cast<std::size_t>(kEnvs) * seats * kActionComponents, 0);
    std::vector<float> observations(static_cast<std::size_t>(kEnvs) * seats * kObservationSize);
    std::vector<std::int32_t> events(static_cast<std::size_t>(kEnvs) * seats * kEventChannelCount);
    std::vector<std::uint8_t> dones(kEnvs);
    std::vector<std::int8_t> winners(kEnvs);
    std::vector<float> terminal(static_cast<std::size_t>(kEnvs) * seats * kObservationSize);

    Rng rng;
    rng.seed(7);
    for (auto& value : actions) value = static_cast<std::int32_t>(rng.below(4));

    // The best of three, so another program busy on the machine for a moment
    // does not read as a slower tick.
    double elapsed = 1e30;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto started = std::chrono::steady_clock::now();
        for (int tick = 0; tick < kTicks; ++tick) {
            batch.step(actions.data(), observations.data(), events.data(), dones.data(), winners.data(),
                       terminal.data());
        }
        elapsed = std::min(elapsed,
                           std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    }

    const double steps = static_cast<double>(kEnvs) * kTicks;
    const double per_second = steps / elapsed;
    std::printf("      %.0f match-steps/sec on one thread (%d envs, observations included)\n", per_second,
                kEnvs);

    // A floor rather than a target: this exists to catch an accidental
    // allocation or an O(n^2) creeping into the tick, not to police the
    // machine it runs on. A sanitizer build runs several times slower by
    // design, and KEYUMI_NO_PERF_FLOOR=1 skips it on a machine known to be busy.
    if (!kSanitized && std::getenv("KEYUMI_NO_PERF_FLOOR") == nullptr) CHECK(per_second > 100000.0);

    // Reported, not checked: what the batch reaches across this machine's cores.
    batch.set_threads(WorkerPool::default_threads());
    const auto threaded_start = std::chrono::steady_clock::now();
    for (int tick = 0; tick < kTicks; ++tick) {
        batch.step(actions.data(), observations.data(), events.data(), dones.data(), winners.data(),
                   terminal.data());
    }
    const auto threaded = std::chrono::duration<double>(std::chrono::steady_clock::now() - threaded_start).count();
    std::printf("      %.0f match-steps/sec on %d threads\n", steps / threaded, batch.threads());
}

KEYUMI_TEST_MAIN("determinism")
