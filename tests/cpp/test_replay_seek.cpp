// Replay seeking: a jump that steps on from a keyframe, or from where playback
// already is, must land on exactly the state that playing the round from its
// start gives, forward or back, across rounds, for every golden replay and
// for a long recorded match of several rounds.

#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/replay.hpp"
#include "keyumi/rng.hpp"
#include "keyumi/simulation.hpp"
#include "replay_seek.hpp"
#include "test_harness.hpp"

using namespace keyumi;
using keyumi::client::ReplaySeeker;

namespace {

bool same_state(const GameState& a, const GameState& b) {
    if (a.hash() != b.hash() || a.tick != b.tick) return false;
    // The tick's effects are not hashed, but playback shows them.
    if (a.events.fx_count != b.events.fx_count) return false;
    for (int i = 0; i < a.events.fx_count && i < kMaxFxEvents; ++i) {
        const FxEvent& x = a.events.fx[i];
        const FxEvent& y = b.events.fx[i];
        if (!(x.position == y.position) || x.kind != y.kind || x.seat != y.seat || x.detail != y.detail ||
            x.direction != y.direction || x.amount != y.amount) {
            return false;
        }
    }
    return std::memcmp(a.events.kills, b.events.kills, sizeof(a.events.kills)) == 0 &&
           std::memcmp(a.events.damage_dealt, b.events.damage_dealt, sizeof(a.events.damage_dealt)) == 0;
}

// Jumps about `replay` the way a viewer does, between seeks playing on a
// while, and checks each landing against a seek from the round's start.
// Returns the number of landings that differed.
int wander(const Replay& replay, int spacing, std::uint64_t seed, int jumps) {
    GameConfig config;
    std::string error;
    if (!replay_config(replay, config, error)) return 1000;
    ReplaySeeker seeker(spacing);
    Rng rng;
    rng.seed(seed);
    GameState shown;
    int round = -1;
    int tick = 0;
    int wrong = 0;
    const int rounds = static_cast<int>(replay.rounds.size());
    for (int jump = 0; jump < jumps; ++jump) {
        int to_round = round < 0 ? 0 : round;
        if (rounds > 1 && rng.below(4) == 0) to_round = static_cast<int>(rng.below(static_cast<std::uint32_t>(rounds)));
        const int length = replay.ticks(to_round);
        int to_tick = 0;
        switch (rng.below(5)) {
            case 0: to_tick = tick + 5 * kTickRate; break;   // five seconds on
            case 1: to_tick = tick - 5 * kTickRate; break;   // five seconds back
            case 2: to_tick = tick - 1; break;               // a frame back
            case 3: to_tick = length; break;                 // the end
            default: to_tick = static_cast<int>(rng.below(static_cast<std::uint32_t>(length + 1))); break;
        }
        if (to_round != round) to_tick = std::clamp(to_tick, 0, length);
        to_tick = std::clamp(to_tick, 0, length);
        seeker.seek(replay, config, to_round, to_tick, shown, round, tick);
        round = to_round;
        tick = to_tick;
        GameState expected;
        replay_seek(replay, config, round, tick, expected);
        if (!same_state(shown, expected)) ++wrong;
        // Then plays on a little, as playback does, keeping keyframes as it goes.
        const int play = static_cast<int>(rng.below(3 * static_cast<std::uint32_t>(spacing)));
        for (int step = 0; step < play && tick < replay.ticks(round); ++step) {
            replay_step(replay, config, round, tick, shown);
            ++tick;
            seeker.stepped(round, tick, shown);
        }
    }
    return wrong;
}

std::vector<std::string> golden_replays() {
    std::vector<std::string> found;
    std::error_code ignored;
    for (const auto& entry :
         std::filesystem::recursive_directory_iterator(std::string(KEYUMI_SOURCE_DIR) + "/bots", ignored)) {
        if (entry.path().extension() == ".kreplay") found.push_back(entry.path().string());
    }
    return found;
}

// A long match of several rounds with bots in every seat, monsters and all.
Replay record_long_match() {
    GameConfig config;
    ConfigParseResult result;
    config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/coop_stages.toml", config, result);
    ReplayRecorder recorder;
    recorder.begin(config);
    std::vector<ScriptedPolicy> bots(kMaxPlayers, ScriptedPolicy(0.8));
    GameState state;
    for (int round = 0; round < 3; ++round) {
        const std::uint64_t seed = 40 + static_cast<std::uint64_t>(round);
        game_state_reset(state, config, seed);
        for (int seat = 0; seat < kMaxPlayers; ++seat) {
            bots[static_cast<std::size_t>(seat)].reset(seed + static_cast<std::uint64_t>(seat));
        }
        recorder.start_round(seed);
        for (int tick = 0; tick < 3000 && !state.finished(); ++tick) {
            PlayerInput inputs[kMaxPlayers];
            for (int seat = 0; seat < config.active_players(); ++seat) {
                inputs[seat] = bots[static_cast<std::size_t>(seat)].act(state, config, seat);
            }
            recorder.record(inputs);
            simulate_tick(state, config, inputs);
        }
        recorder.finish_round(state);
    }
    return recorder.replay();
}

}  // namespace

KEYUMI_TEST(seeking_lands_where_playing_from_the_start_does_in_every_golden_replay) {
    const std::vector<std::string> paths = golden_replays();
    CHECK(!paths.empty());
    for (const std::string& path : paths) {
        Replay replay;
        std::string error;
        CHECK(load_replay(path, replay, error));
        // Keyframes far closer together than playback keeps them, so every
        // replay has several to step on from.
        const int wrong = wander(replay, 17, std::hash<std::string>()(path), 60);
        if (wrong != 0) std::printf("      %s: %d landings differ\n", path.c_str(), wrong);
        CHECK_EQ(wrong, 0);
    }
}

KEYUMI_TEST(seeking_lands_where_playing_from_the_start_does_over_long_rounds) {
    const Replay replay = record_long_match();
    CHECK(replay.rounds.size() == 3);
    CHECK(replay.ticks(0) > 6 * ReplaySeeker::kDefaultSpacing);
    CHECK_EQ(wander(replay, ReplaySeeker::kDefaultSpacing, 7, 120), 0);
    CHECK_EQ(wander(replay, 1, 8, 40), 0);
}

KEYUMI_TEST(keyframes_are_kept_as_far_as_a_round_has_been_seen) {
    const Replay replay = record_long_match();
    GameConfig config;
    std::string error;
    CHECK(replay_config(replay, config, error));
    ReplaySeeker seeker(100);
    GameState state;
    seeker.seek(replay, config, 0, 450, state, -1, 0);
    CHECK_EQ(seeker.keyframes(), 5);  // ticks 0, 100, 200, 300, 400
    // Back within what is known keeps them all; another round starts over.
    seeker.seek(replay, config, 0, 120, state, 0, 450);
    CHECK_EQ(seeker.keyframes(), 5);
    seeker.seek(replay, config, 1, 0, state, 0, 120);
    CHECK_EQ(seeker.keyframes(), 1);
}

KEYUMI_TEST_MAIN("replay_seek")
