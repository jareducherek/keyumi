// Replays: a recorded match must play back to exactly the state it ended in,
// from nothing but the file, and a file that has been tampered with or no
// longer matches the build must say so.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "keyumi/batch_sim.hpp"
#include "keyumi/brains.hpp"
#include "keyumi/config_io.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/replay.hpp"
#include "keyumi/replay_scan.hpp"
#include "keyumi/version.hpp"
#include "keyumi/rng.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

const std::string kConfigDir = std::string(KEYUMI_SOURCE_DIR) + "/config";

GameConfig load_mode(const std::string& name) {
    GameConfig config;
    ConfigParseResult result;
    if (!config_load_file(kConfigDir + "/modes/" + name + ".toml", config, result)) {
        std::printf("      %s: %s\n", name.c_str(), result.errors.empty() ? "?" : result.errors.front().c_str());
    }
    return config;
}

struct Recording {
    Replay replay;
    // The state hash after every tick of every round, as the host saw it.
    std::vector<std::vector<std::uint64_t>> hashes;
};

// Plays `rounds` rounds with bots in every seat the way the client hosts a
// match: think for the monsters, record the players, then tick.
Recording record_match(const GameConfig& config, int rounds, int max_ticks, std::uint64_t seed) {
    Recording out;
    ReplayRecorder recorder;
    recorder.begin(config);
    ScriptedPolicy bots[kMaxPlayers] = {ScriptedPolicy(0.8), ScriptedPolicy(0.8), ScriptedPolicy(0.8), ScriptedPolicy(0.8),
                                        ScriptedPolicy(0.8), ScriptedPolicy(0.8), ScriptedPolicy(0.8), ScriptedPolicy(0.8)};

    GameState state;
    for (int round = 0; round < rounds; ++round) {
        const std::uint64_t round_seed = seed + static_cast<std::uint64_t>(round);
        game_state_reset(state, config, round_seed);
        for (int seat = 0; seat < config.active_players(); ++seat) {
            bots[seat].reset(round_seed * 31 + static_cast<std::uint64_t>(seat));
        }
        recorder.start_round(round_seed);
        out.hashes.emplace_back();
        for (int tick = 0; tick < max_ticks && !state.finished(); ++tick) {
            PlayerInput inputs[kMaxPlayers];
            for (int seat = 0; seat < config.active_players(); ++seat) inputs[seat] = bots[seat].act(state, config, seat);
            MonsterInput monster_inputs[kMaxMonsters];
            think_monsters(state, config, monster_inputs);
            recorder.record(inputs);
            simulate_tick(state, config, inputs, monster_inputs);
            out.hashes.back().push_back(state.hash());
        }
        recorder.finish_round(state);
    }
    out.replay = recorder.replay();
    return out;
}

// Held, then changed: random play that still holds buttons the way a hand
// does, so draws finish and dashes chain.
PlayerInput noisy(Rng& rng, const PlayerInput& previous) {
    if (rng.below(5) != 0) return previous;
    PlayerInput input;
    input.move_x = static_cast<std::int8_t>(static_cast<int>(rng.below(3)) - 1);
    input.move_y = static_cast<std::int8_t>(static_cast<int>(rng.below(3)) - 1);
    input.buttons = static_cast<std::uint8_t>(rng.below(32));
    input.aim = static_cast<angle_t>(rng.below(65536));
    return input;
}

// Like record_match, but each seat is a bot or a random hand, picked by the
// seed, so play goes where neither alone would take it.
Replay record_mixed(const GameConfig& config, int rounds, int max_ticks, std::uint64_t seed) {
    ReplayRecorder recorder;
    recorder.begin(config);
    std::vector<ScriptedPolicy> bots(kMaxPlayers, ScriptedPolicy(0.7));
    Rng rng;
    rng.seed(seed * 2654435761u + 1);
    bool random_seat[kMaxPlayers];
    for (bool& random : random_seat) random = rng.below(2) == 0;
    GameState state;
    for (int round = 0; round < rounds; ++round) {
        const std::uint64_t round_seed = seed * 100 + static_cast<std::uint64_t>(round);
        game_state_reset(state, config, round_seed);
        for (int seat = 0; seat < kMaxPlayers; ++seat) bots[static_cast<std::size_t>(seat)].reset(round_seed + static_cast<std::uint64_t>(seat));
        recorder.start_round(round_seed);
        PlayerInput last[kMaxPlayers] = {};
        for (int tick = 0; tick < max_ticks && !state.finished(); ++tick) {
            PlayerInput inputs[kMaxPlayers];
            for (int seat = 0; seat < config.active_players(); ++seat) {
                inputs[seat] = random_seat[seat] ? noisy(rng, last[seat])
                                                 : bots[static_cast<std::size_t>(seat)].act(state, config, seat);
                last[seat] = inputs[seat];
            }
            recorder.record(inputs);
            simulate_tick(state, config, inputs);
        }
        recorder.finish_round(state);
    }
    return recorder.replay();
}

std::string scratch_path(const char* name) {
    return (std::filesystem::current_path() / name).string();
}

}  // namespace

KEYUMI_TEST(a_recorded_pvm_match_plays_back_from_the_file) {
    const GameConfig config = load_mode("coop_stages");
    const Recording recording = record_match(config, 2, 2400, 5);
    CHECK(recording.replay.ticks(0) > 600);

    const std::string path = scratch_path("test_replay_pvm.kreplay");
    std::string error;
    CHECK(save_replay(path, recording.replay, error));
    Replay loaded;
    CHECK(load_replay(path, loaded, error));
    std::filesystem::remove(path);

    CHECK_EQ(loaded.players, recording.replay.players);
    CHECK_EQ(loaded.rounds.size(), recording.replay.rounds.size());
    CHECK(verify_replay(loaded, error));
    if (!error.empty()) std::printf("      %s\n", error.c_str());

    // Seeking lands on the very state the host had at that tick.
    GameConfig played;
    CHECK(replay_config(loaded, played, error));
    GameState state;
    for (int round = 0; round < 2; ++round) {
        for (const int tick : {1, 137, loaded.ticks(round) / 2, loaded.ticks(round)}) {
            replay_seek(loaded, played, round, tick, state);
            CHECK_EQ(state.hash(), recording.hashes[static_cast<std::size_t>(round)][static_cast<std::size_t>(tick - 1)]);
        }
    }
}

KEYUMI_TEST(a_full_pvp_lobby_verifies) {
    GameConfig config = load_mode("duel");
    config.player_count = 4;
    const Recording recording = record_match(config, 3, 1800, 11);
    std::string error;
    CHECK(verify_replay(recording.replay, error));
    if (!error.empty()) std::printf("      %s\n", error.c_str());
}

KEYUMI_TEST(one_changed_input_is_caught) {
    const GameConfig config = load_mode("coop_stages");
    Recording recording = record_match(config, 2, 1200, 3);
    Replay& replay = recording.replay;

    // A shot pressed out of nowhere in the first round, and the first
    // seat's stick turned the other way from then on for a second, so it
    // shows whatever that seat was doing.
    const int tick = replay.ticks(0) / 3;
    for (int t = tick; t < std::min(tick + 60, replay.ticks(0)); ++t) {
        PlayerInput& input = replay.rounds[0].inputs[static_cast<std::size_t>(t * replay.players)];
        if (t == tick) input.buttons ^= kButtonShoot;
        input.aim = static_cast<angle_t>(input.aim + 9000);
        input.move_x = static_cast<std::int8_t>(input.move_x == 0 ? 1 : -input.move_x);
    }

    std::string error;
    int failed_round = -2;
    CHECK(!verify_replay(replay, error, &failed_round));
    CHECK_EQ(failed_round, 0);
    CHECK(!error.empty());
}

KEYUMI_TEST(a_ruleset_that_reads_back_differently_is_refused) {
    const GameConfig config = load_mode("duel");
    Recording recording = record_match(config, 1, 200, 1);
    Replay& replay = recording.replay;
    const auto at = replay.ruleset.find("move_speed = ");
    CHECK(at != std::string::npos);
    replay.ruleset.insert(at + 13, "1");

    GameConfig played;
    std::string error;
    CHECK(!replay_config(replay, played, error));
    int failed_round = 0;
    CHECK(!verify_replay(replay, error, &failed_round));
    CHECK_EQ(failed_round, -1);
}

KEYUMI_TEST(a_replay_says_which_build_recorded_it) {
    const GameConfig config = load_mode("duel");
    const Recording recording = record_match(config, 3, 120, 1);
    CHECK_EQ(recording.replay.game_version, std::string(kGameVersion));
    const std::string path = scratch_path("test_replay_version.kreplay");
    std::string error;
    CHECK(save_replay(path, recording.replay, error));
    Replay loaded;
    CHECK(load_replay(path, loaded, error));
    CHECK_EQ(loaded.game_version, std::string(kGameVersion));
    CHECK(verify_replay(loaded, error));
    std::filesystem::remove(path);
}

KEYUMI_TEST(damaged_files_are_rejected) {
    const GameConfig config = load_mode("duel");
    const Recording recording = record_match(config, 1, 300, 2);
    const std::string path = scratch_path("test_replay_damaged.kreplay");
    std::string error;
    CHECK(save_replay(path, recording.replay, error));

    const auto size = std::filesystem::file_size(path);
    std::filesystem::resize_file(path, size - 7);
    Replay loaded;
    CHECK(!load_replay(path, loaded, error));
    CHECK(error.find("truncated") != std::string::npos);

    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << "not a replay at all";
    }
    CHECK(!load_replay(path, loaded, error));
    CHECK(!load_replay(scratch_path("no_such_replay.kreplay"), loaded, error));
    std::filesystem::remove(path);
}

KEYUMI_TEST(every_shipped_mode_survives_the_trip_through_text) {
    // A replay carries its ruleset as text, so whatever a mode file sets,
    // writing it out and reading it back has to give the identical config.
    int modes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(kConfigDir + "/modes")) {
        if (entry.path().extension() != ".toml") continue;
        const GameConfig config = load_mode(entry.path().stem().string());
        GameConfig again;
        const ConfigParseResult result = config_apply_text(config_to_text(config), again);
        CHECK(result.ok);
        if (again.hash() != config.hash()) {
            std::printf("      %s reads back differently\n", entry.path().filename().string().c_str());
            CHECK(false);
        }
        ++modes;
    }
    CHECK(modes >= 5);
}

KEYUMI_TEST(every_shipped_mode_replays_random_play_from_the_file) {
    // Bots and random hands in every seat of every mode, recorded, written,
    // read back, and played again to the same states. KEYUMI_STRESS=N plays
    // N seeds a mode with longer rounds instead of the quick default.
    const char* stress = std::getenv("KEYUMI_STRESS");
    const int seeds = stress != nullptr ? std::max(1, std::atoi(stress)) : 2;
    const int max_ticks = stress != nullptr ? 3600 : 1200;
    const std::string path = scratch_path("test_replay_stress.kreplay");
    int replays = 0;
    for (const auto& entry : std::filesystem::directory_iterator(kConfigDir + "/modes")) {
        if (entry.path().extension() != ".toml") continue;
        const std::string mode = entry.path().stem().string();
        const GameConfig config = load_mode(mode);
        for (int seed = 1; seed <= seeds; ++seed) {
            const Replay replay = record_mixed(config, 2, max_ticks, static_cast<std::uint64_t>(seed));
            std::string error;
            Replay loaded;
            const bool ok = save_replay(path, replay, error) && load_replay(path, loaded, error) && verify_replay(loaded, error);
            if (!ok) std::printf("      %s, seed %d: %s\n", mode.c_str(), seed, error.c_str());
            CHECK(ok);
            ++replays;
        }
    }
    std::filesystem::remove(path);
    std::printf("      %d replays verified\n", replays);
    CHECK(replays >= 10);
}

KEYUMI_TEST(awkward_fixed_point_values_survive_the_trip_through_text) {
    // Values no one would type, at the edges of what text with a fixed
    // number of decimal places can carry.
    Rng rng;
    rng.seed(99);
    for (int trial = 0; trial < 200; ++trial) {
        GameConfig config;
        config.players[0].move_speed = static_cast<fx>(rng.below(40 << 16)) + 1;
        config.players[1].dash_speed = static_cast<fx>(rng.below(80 << 16));
        config.players[2].arrow_speed = static_cast<fx>(rng.below(60 << 16)) + 3;
        config.gravity_player = static_cast<fx>(rng.below(50 << 16));
        config.players[3].sword_arc = static_cast<angle_t>(rng.below(1 << 16));
        GameConfig again;
        CHECK(config_apply_text(config_to_text(config), again).ok);
        if (again.hash() != config.hash()) {
            std::printf("      trial %d reads back differently\n", trial);
            CHECK(false);
            break;
        }
    }
}

KEYUMI_TEST(a_shared_ruleset_makes_a_trial_replay_small_and_is_needed_to_play) {
    const GameConfig config = load_mode("trials");
    const Recording recording = record_match(config, 1, 3600, 5);
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "keyumi_shared_replays";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    const std::string path = (directory / "trial.kreplay").string();
    std::string error;
    CHECK(save_replay(path, recording.replay, error, ReplayRules::Shared));
    // The ruleset once beside it, and the replay itself a few kilobytes.
    CHECK(std::filesystem::exists(replay_rules_path(path, recording.replay.ruleset_hash)));
    CHECK(std::filesystem::file_size(path) < 4096u);

    Replay loaded;
    CHECK(load_replay(path, loaded, error));
    CHECK(loaded.ruleset == recording.replay.ruleset);
    CHECK(loaded.rounds.front().inputs.size() == recording.replay.rounds.front().inputs.size());
    CHECK(verify_replay(loaded, error));

    // A second replay of the same rules writes no second copy of them.
    const std::string again = (directory / "again.kreplay").string();
    CHECK(save_replay(again, recording.replay, error, ReplayRules::Shared));
    CHECK_EQ(std::distance(std::filesystem::directory_iterator(directory / "rules"), std::filesystem::directory_iterator{}),
             1);

    // Without its ruleset it does not play, and says why.
    std::filesystem::remove_all(directory / "rules");
    CHECK(!load_replay(path, loaded, error));
    CHECK(error.find("missing") != std::string::npos);
    std::filesystem::remove_all(directory);
}

KEYUMI_TEST(a_damaged_shared_ruleset_is_written_again) {
    const GameConfig config = load_mode("trials");
    const Recording recording = record_match(config, 1, 600, 5);
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "keyumi_damaged_rules";
    std::filesystem::remove_all(directory);
    const std::string path = (directory / "first.kreplay").string();
    std::string error;
    CHECK(save_replay(path, recording.replay, error, ReplayRules::Shared));

    // Cut short, as a crash while it was written once could leave it: the
    // next replay of the same rules puts it right, and the first plays again.
    const std::string rules = replay_rules_path(path, recording.replay.ruleset_hash);
    std::filesystem::resize_file(rules, std::filesystem::file_size(rules) / 2);
    CHECK(save_replay((directory / "second.kreplay").string(), recording.replay, error, ReplayRules::Shared));
    Replay loaded;
    CHECK(load_replay(path, loaded, error));
    CHECK(loaded.ruleset == recording.replay.ruleset);
    CHECK(verify_replay(loaded, error));
    // And nothing written on the way is left beside either.
    CHECK_EQ(std::distance(std::filesystem::directory_iterator(directory / "rules"), std::filesystem::directory_iterator{}),
             1);
    CHECK_EQ(std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator{}), 3);
    std::filesystem::remove_all(directory);
}

KEYUMI_TEST(a_replay_shows_what_its_run_came_to) {
    const GameConfig config = load_mode("trials");
    const Recording recording = record_match(config, 1, 3600, 5);
    ReplayOutcome outcome;
    std::string error;
    CHECK(replay_outcome(recording.replay, outcome, error));
    CHECK_EQ(outcome.rules, config.hash());
    CHECK_EQ(outcome.ticks, recording.replay.ticks(0));
    CHECK_EQ(outcome.all_ticks, outcome.ticks);
    // The bot breaks all eight in the minute, on this seed.
    CHECK(outcome.cleared);

    // A replay whose inputs were changed is no proof of anything.
    Replay changed = recording.replay;
    std::vector<PlayerInput>& inputs = changed.rounds[0].inputs;
    for (std::size_t index = inputs.size() / 2; index < inputs.size(); ++index) inputs[index] = PlayerInput{};
    CHECK(!replay_outcome(changed, outcome, error));
}

KEYUMI_TEST(a_format_4_replay_still_plays) {
    // Written by hand as format 4 wrote it: the ruleset inline, inputs raw.
    const GameConfig config = load_mode("duel");
    const Recording recording = record_match(config, 1, 400, 9);
    const Replay& replay = recording.replay;
    std::string bytes = "KRPL";
    const auto put = [&](std::uint64_t value, int size) {
        for (int i = 0; i < size; ++i) bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
    };
    put(4, 4);
    put(replay.game_version.size(), 4);
    bytes += replay.game_version;
    put(replay.ruleset_hash, 8);
    put(static_cast<std::uint64_t>(replay.players), 4);
    put(replay.ruleset.size(), 4);
    bytes += replay.ruleset;
    put(replay.rounds.size(), 4);
    for (const ReplayRound& round : replay.rounds) {
        put(round.seed, 8);
        put(static_cast<std::uint32_t>(round.stage), 4);
        put(round.inputs.size() / static_cast<std::size_t>(replay.players), 4);
        put(round.final_hash, 8);
        put(static_cast<std::uint32_t>(round.winner), 4);
        for (const PlayerInput& input : round.inputs) {
            put(static_cast<std::uint8_t>(input.move_x), 1);
            put(static_cast<std::uint8_t>(input.move_y), 1);
            put(input.buttons, 1);
            put(input.aim, 2);
        }
    }
    const std::string path = scratch_path("test_replay_format4.kreplay");
    std::ofstream(path, std::ios::binary) << bytes;
    Replay loaded;
    std::string error;
    CHECK(load_replay(path, loaded, error));
    CHECK(verify_replay(loaded, error));
    std::filesystem::remove(path);
}

KEYUMI_TEST(a_replay_that_asks_for_too_much_is_refused) {
    // Written by hand as format 5 writes it, one player, the ruleset inline:
    // each round the same input throughout, in runs of at most `longest`.
    const auto file = [](std::uint32_t claimed_rounds, const std::vector<std::uint32_t>& rounds,
                         std::uint64_t longest = 1000) {
        std::string bytes = "KRPL";
        const auto put = [&](std::uint64_t value, int size) {
            for (int i = 0; i < size; ++i) bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xFF));
        };
        put(5, 4);
        put(0, 4);       // no game version
        put(0x1234, 8);  // ruleset hash
        put(1, 4);       // players
        put(0, 1);       // the ruleset inline
        put(0, 4);       // and empty
        put(claimed_rounds, 4);
        for (const std::uint32_t ticks : rounds) {
            put(1, 8);
            put(0, 4);
            put(ticks, 4);
            put(0, 8);
            put(0, 4);
            for (std::uint64_t left = ticks; left > 0;) {
                const std::uint64_t run = std::min(left, longest);
                for (std::uint64_t rest = run;; rest >>= 7) {
                    bytes.push_back(static_cast<char>((rest & 0x7F) | (rest >= 0x80 ? 0x80 : 0)));
                    if (rest < 0x80) break;
                }
                put(0, 5);
                left -= run;
            }
        }
        const std::string path = scratch_path("test_replay_crafted.kreplay");
        std::ofstream(path, std::ios::binary | std::ios::trunc) << bytes;
        return path;
    };
    Replay loaded;
    std::string error;
    const auto refused = [&](const std::string& path, const std::string& words) {
        const bool loads = load_replay(path, loaded, error);
        std::printf("      %s\n", loads ? "loaded" : error.c_str());
        return !loads && error.find(words) != std::string::npos;
    };

    // Hand-written the same way, a short one loads.
    CHECK(load_replay(file(2, {600, 600}), loaded, error));
    CHECK_EQ(loaded.ticks(1), 600);

    // An hour each, three hours over all, is as long as a replay goes...
    const std::uint32_t hour = 60 * 60 * kTickRate;
    CHECK(load_replay(file(3, {hour, 2 * hour, hour}), loaded, error));
    // ...and a round past two hours, or a match past four, is refused.
    CHECK(refused(file(1, {2 * hour + 1}), "round 1 runs longer than a replay may"));
    CHECK(refused(file(3, {2 * hour, 2 * hour, 1}), "round 3 runs longer than a replay may"));
    CHECK(refused(file(1, {0xFFFFFFFFu}, 0xFFFFFFFFu), "round 1 runs longer than a replay may"));
    // So are more rounds than any match has, and bytes past the last round.
    CHECK(refused(file(1'000'000'000, {600}), "more than any match"));
    const std::string padded = file(1, {600});
    std::ofstream(padded, std::ios::binary | std::ios::app) << "extra";
    CHECK(refused(padded, "5 bytes past its last round"));
    std::filesystem::remove(padded);
}

KEYUMI_TEST(a_replays_ruleset_names_no_files_and_seats_its_players) {
    const GameConfig config = load_mode("duel");
    const Recording recording = record_match(config, 1, 60, 3);
    GameConfig played;
    std::string error;
    CHECK(replay_config(recording.replay, played, error));

    // A replay may have come from anyone: its ruleset cannot reach for files.
    Replay reaching = recording.replay;
    reaching.ruleset = "include = \"" + kConfigDir + "/modes/duel.toml\"\n";
    CHECK(!replay_config(reaching, played, error));
    CHECK(error.find("cannot include files") != std::string::npos);

    // And the inputs it carries are for exactly the seats its ruleset plays.
    Replay crowded = recording.replay;
    crowded.players = 3;
    CHECK(!replay_config(crowded, played, error));
    CHECK(error.find("inputs for 3 players, but its ruleset seats 2") != std::string::npos);
}

KEYUMI_TEST_MAIN("replay")

KEYUMI_TEST(a_retry_round_starting_on_a_later_stage_verifies) {
    // A mission's retry starts on the stage everyone fell on; the replay
    // keeps that, through a file, and plays the round back the same.
    const GameConfig config = load_mode("coop_stages");
    ReplayRecorder recorder;
    recorder.begin(config);
    GameState state;
    game_state_reset(state, config, 11);
    state.stage.index = 2;
    recorder.start_round(11, 2);
    ScriptedPolicy bots[2] = {ScriptedPolicy(0.8), ScriptedPolicy(0.8)};
    for (int tick = 0; tick < 400 && !state.finished(); ++tick) {
        PlayerInput inputs[kMaxPlayers] = {};
        for (int seat = 0; seat < 2; ++seat) inputs[seat] = bots[seat].act(state, config, seat);
        MonsterInput monster_inputs[kMaxMonsters];
        think_monsters(state, config, monster_inputs);
        recorder.record(inputs);
        simulate_tick(state, config, inputs, monster_inputs);
    }
    recorder.finish_round(state);
    CHECK(state.stage.index >= 2);  // it played the third stage, not the first

    const std::string path = (std::filesystem::temp_directory_path() / "keyumi_retry.kreplay").string();
    std::string error;
    CHECK(save_replay(path, recorder.replay(), error));
    Replay loaded;
    CHECK(load_replay(path, loaded, error));
    CHECK_EQ(loaded.rounds.size(), 1u);
    if (loaded.rounds.empty()) return;
    CHECK_EQ(loaded.rounds[0].stage, 2);
    CHECK(verify_replay(loaded, error));
}

KEYUMI_TEST(scanning_a_replay_finds_what_watching_it_live_did) {
    const GameConfig config = load_mode("coop_stages");
    ReplayRecorder recorder;
    recorder.begin(config);
    MomentScanner live(config);
    int deaths = 0;
    int kills = 0;
    GameState state;
    for (int round = 0; round < 2; ++round) {
        const std::uint64_t seed = 21 + static_cast<std::uint64_t>(round);
        game_state_reset(state, config, seed);
        recorder.start_round(seed);
        live.start_round(state, round);
        ScriptedPolicy bots[2] = {ScriptedPolicy(0.8), ScriptedPolicy(0.8)};
        for (int tick = 0; tick < 2400 && !state.finished(); ++tick) {
            PlayerInput inputs[kMaxPlayers] = {};
            for (int seat = 0; seat < 2; ++seat) inputs[seat] = bots[seat].act(state, config, seat);
            recorder.record(inputs);
            simulate_tick(state, config, inputs);
            live.observe(state);
            for (int e = 0; e < state.events.fx_count; ++e) {
                const FxEvent& fx = state.events.fx[e];
                if (fx.kind != FxKind::Death) continue;
                (fx.seat < kMaxPlayers ? deaths : kills) += 1;
            }
        }
        recorder.finish_round(state);
    }
    live.finish_round();

    std::vector<Moment> moments;
    std::vector<KindStats> kinds;
    std::string error;
    CHECK(scan_replay(recorder.replay(), moments, kinds, error));
    CHECK_EQ(moments.size(), live.moments().size());
    for (std::size_t i = 0; i < moments.size() && i < live.moments().size(); ++i) {
        CHECK(moments[i].kind == live.moments()[i].kind);
        CHECK_EQ(moments[i].tick, live.moments()[i].tick);
        CHECK_EQ(moments[i].round, live.moments()[i].round);
    }
    int death_moments = 0;
    int kill_moments = 0;
    for (const Moment& moment : moments) {
        death_moments += moment.kind == MomentKind::Death ? 1 : 0;
        kill_moments += moment.kind == MomentKind::Kill ? 1 : 0;
    }
    CHECK_EQ(death_moments, deaths);
    CHECK_EQ(kill_moments, kills);
    CHECK(kills > 0);
}

// A horde round with every monster slot empty but the first, and the
// scanner watching it from there.
struct SlotScan {
    GameConfig config = load_mode("horde");
    GameState state;
    MomentScanner scanner{config};

    SlotScan() {
        game_state_reset(state, config, 1);
        for (Monster& monster : state.monsters) monster = Monster{};
        state.monsters[0].active = 1;
        state.monsters[0].kind = 0;
        state.monsters[0].hp = 1;
        state.events = TickEvents{};
        scanner.start_round(state, 0);
        scanner.observe(state);
    }

    void add(FxKind kind, int seat, int detail) {
        FxEvent& fx = state.events.fx[state.events.fx_count++];
        fx.kind = kind;
        fx.seat = static_cast<std::uint8_t>(seat);
        fx.detail = static_cast<std::uint8_t>(detail);
    }

    // Slot 0's monster falls to player 0 and one of kind 1 comes in where it
    // stood, in the same tick.
    void replace_first_monster() {
        state.events = TickEvents{};
        add(FxKind::Death, kMonsterIdBase, 0);
        add(FxKind::MonsterSpawned, kMonsterIdBase, 1);
        state.monsters[0].kind = 1;
        state.monsters[0].hp = 1;
        scanner.observe(state);
        state.events = TickEvents{};
    }
};

KEYUMI_TEST(a_kill_in_a_slot_filled_again_that_tick_counts_for_the_kind_that_fell) {
    SlotScan scan;
    CHECK(scan.config.monster_kind_count >= 2);
    scan.replace_first_monster();

    const std::vector<KindStats>& kinds = scan.scanner.kinds();
    CHECK_EQ(kinds[0].spawned, 1);
    CHECK_EQ(kinds[0].killed, 1);
    CHECK_EQ(kinds[1].spawned, 1);
    CHECK_EQ(kinds[1].killed, 0);
    int kills = 0;
    for (const Moment& moment : scan.scanner.moments()) {
        if (moment.kind != MomentKind::Kill) continue;
        ++kills;
        CHECK_EQ(moment.monster_kind, 0);
        CHECK_EQ(moment.seat, 0);
    }
    CHECK_EQ(kills, 1);
}

KEYUMI_TEST(a_near_miss_counts_for_the_kind_that_loosed_it_after_its_slot_is_taken) {
    // Slot 0's monster looses an arrow that comes close to player 0, then
    // falls and is replaced while the arrow is still in the air.
    SlotScan scan;
    const PlayerState& player = scan.state.players[0];
    const fx gap = shape_bounding_radius(scan.config.player(0).body()) + scan.config.arrow_radius + kFxOne / 4;
    Arrow& arrow = scan.state.arrows[0];
    arrow = Arrow{};
    arrow.active = 1;
    arrow.state = ArrowState::Flying;
    arrow.owner = static_cast<std::uint8_t>(kMonsterIdBase);
    arrow.position = player.position + Vec2(gap, 0);
    arrow.velocity = Vec2(fx_from_int(10), 0);
    scan.scanner.observe(scan.state);

    scan.replace_first_monster();
    arrow.active = 0;
    scan.scanner.observe(scan.state);

    int near_misses = 0;
    for (const Moment& moment : scan.scanner.moments()) {
        if (moment.kind != MomentKind::NearMiss) continue;
        ++near_misses;
        CHECK_EQ(moment.monster_kind, 0);
        CHECK_EQ(moment.seat, 0);
    }
    CHECK_EQ(near_misses, 1);
}

KEYUMI_TEST(a_round_too_long_to_load_is_left_out_of_the_recording) {
    // Hours in the sandbox make a round longer than a replay may hold; the
    // recorder leaves that round out, so the file still loads with the rest.
    const GameConfig config = load_mode("duel");
    ReplayRecorder recorder;
    recorder.begin(config);
    GameState state;
    game_state_reset(state, config, 5);
    recorder.start_round(5);
    recorder.finish_round(state);
    const std::uint64_t two_hours = 2ull * 60 * 60 * kTickRate;
    recorder.start_round(6);
    const PlayerInput idle[kMaxPlayers] = {};
    for (std::uint64_t tick = 0; tick <= two_hours; ++tick) recorder.record(idle);
    recorder.finish_round(state);
    CHECK_EQ(recorder.replay().rounds.size(), 1u);

    const std::string path = (std::filesystem::temp_directory_path() / "keyumi_long_round.kreplay").string();
    std::string error;
    CHECK(save_replay(path, recorder.replay(), error));
    Replay loaded;
    CHECK(load_replay(path, loaded, error));
    CHECK_EQ(loaded.rounds.size(), 1u);
}

KEYUMI_TEST(a_board_refuses_inputs_no_controller_gives) {
    const GameConfig config = load_mode("duel");
    ReplayRecorder recorder;
    recorder.begin(config);
    GameState state;
    game_state_reset(state, config, 9);
    recorder.start_round(9);
    PlayerInput inputs[kMaxPlayers] = {};
    inputs[0].move_x = 1;
    inputs[0].buttons = kButtonJump;
    recorder.record(inputs);
    recorder.finish_round(state);
    std::string error;
    CHECK(replay_inputs_are_plain(recorder.replay(), error));

    // An analog angle, which a modified client could send.
    Replay bent = recorder.replay();
    bent.rounds[0].inputs[0].move_x = 90;
    CHECK(!replay_inputs_are_plain(bent, error));
    CHECK(error.find("round 1") != std::string::npos);
    Replay extra = recorder.replay();
    extra.rounds[0].inputs[0].buttons = 0x80;
    CHECK(!replay_inputs_are_plain(extra, error));
}

KEYUMI_TEST(a_recording_batch_keeps_the_first_match_each_slot_finishes) {
    // Training writes these out, so each must play back, carry its ruleset,
    // and stay put while the slot plays on, until the next reset records anew.
    const GameConfig config = load_mode("duel");
    constexpr int kMatches = 6;
    BatchSim batch(kMatches, config, 3, 1, true);
    const auto seats = static_cast<std::size_t>(batch.seats());
    std::vector<std::int32_t> actions(kMatches * seats * kActionComponents, 0);
    Rng rng;
    rng.seed(17);

    const auto play = [&](int ticks) {
        for (int tick = 0; tick < ticks; ++tick) {
            for (auto& value : actions) value = static_cast<std::int32_t>(rng.below(4));
            batch.step(actions.data(), nullptr, nullptr, nullptr, nullptr, nullptr);
        }
    };
    const auto final_hashes = [&] {
        std::vector<std::uint64_t> hashes;
        for (int index = 0; index < kMatches; ++index) {
            const Replay* replay = batch.finished_replay(index);
            hashes.push_back(replay != nullptr && replay->rounds.size() == 1 ? replay->rounds[0].final_hash : 0);
        }
        return hashes;
    };

    for (int index = 0; index < kMatches; ++index) CHECK(batch.finished_replay(index) == nullptr);
    play(2 * config.round_time + 10);
    const std::vector<std::uint64_t> first = final_hashes();
    for (int index = 0; index < kMatches; ++index) {
        const Replay* replay = batch.finished_replay(index);
        CHECK(replay != nullptr);
        if (replay == nullptr) continue;
        CHECK_EQ(replay->ruleset, config_to_text(config));
        CHECK_EQ(replay->ruleset_hash, config.hash());
        CHECK_EQ(replay->rounds.size(), 1u);
        std::string error;
        CHECK(verify_replay(*replay, error));
    }

    play(config.round_time);
    CHECK(final_hashes() == first);

    // The same seed plays the same matches, actions and all, so the slots
    // record them over again.
    batch.reset(3);
    rng.seed(17);
    for (int index = 0; index < kMatches; ++index) CHECK(batch.finished_replay(index) == nullptr);
    play(2 * config.round_time + 10);
    CHECK(final_hashes() == first);
}
