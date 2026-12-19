// Plays modes with scripted bots in every seat and reports how they go.
//
//   build/keyumi_balance coop_stages horde
//   build/keyumi_balance --games 40 --skill 0.7 duel sword_duel bow_vs_sword
//   build/keyumi_balance --min-win 0.5 --max-win 0.9 coop_stages
//
// A mode is a name in config/modes, "ruleset" for config/ruleset.toml, or a
// path. For each one it plays --games matches and prints:
//
//   PvP   how often each team wins, draws, and how long matches last
//   PvM   how often the players clear every stage, how far they get, how
//         long they last, how much they lose, and per monster kind how many
//         spawned, how many died, and how much damage that kind dealt
//
// "Win" is seat 1's team winning, which in PvM means the players. With
// --min-win and --max-win the tool exits nonzero when a mode's win rate falls
// outside the range, so a bestiary edit that makes a mode trivial or
// impossible shows up as a failed check rather than a surprise in play.
// --record DIR saves every game as a replay, to watch what the numbers mean.
// --monster-stats adds how each kind fought (replay_scan.hpp): seconds stuck
// and turns per minute on the field, the share of its strikes and shots that
// landed, how long a kill took, and players felled per game.
//
// Bots are not people, so treat the numbers as a regression signal and a
// rough guide, not as the difficulty a player will feel.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/replay.hpp"
#include "keyumi/replay_scan.hpp"
#include "keyumi/simulation.hpp"

using namespace keyumi;

namespace {

constexpr const char* kUsage =
    "keyumi_balance [--games N] [--skill S] [--seed N] [--min-win F] [--max-win F] [--record DIR] [--monster-stats] "
    "MODE...";

// A round with no clock still has to end.
constexpr int kTickCap = 20 * 60 * kTickRate;

std::string resolve_mode(const std::string& name) {
    const std::string source = KEYUMI_SOURCE_DIR;
    if (name == "ruleset") return source + "/config/ruleset.toml";
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
        name.find(".toml") != std::string::npos) {
        return name;
    }
    return source + "/config/modes/" + name + ".toml";
}

struct KindTally {
    int spawned = 0;
    int killed = 0;
    long damage = 0;
};

struct Tally {
    int games = 0;
    int wins = 0;
    int draws = 0;
    int team_wins[kMaxPlayers + 1] = {};
    long ticks = 0;
    long stages = 0;
    long damage_taken = 0;
    long health_left_on_wins = 0;
    std::vector<KindTally> kinds;
    std::vector<KindStats> monster_stats;
};

void play(const GameConfig& config, double skill, std::uint64_t seed, Tally& tally, ReplayRecorder* recorder,
          bool monster_stats) {
    GameState state;
    game_state_reset(state, config, seed);
    if (recorder != nullptr) {
        recorder->begin(config);
        recorder->start_round(seed);
    }
    MomentScanner scanner(config);
    if (monster_stats) scanner.start_round(state, 0);
    const int players = config.active_players();
    std::vector<ScriptedPolicy> bots;
    for (int seat = 0; seat < players; ++seat) {
        bots.emplace_back(config.is_rival(seat) ? static_cast<double>(fx_to_float(config.rival_skill)) : skill);
        bots.back().reset(seed * 0x9e3779b97f4a7c15ULL + static_cast<std::uint64_t>(seat));
    }

    int tick = 0;
    while (!state.finished() && tick < kTickCap) {
        PlayerInput inputs[kMaxPlayers];
        for (int seat = 0; seat < players; ++seat) inputs[seat] = bots[static_cast<std::size_t>(seat)].act(state, config, seat);
        if (recorder != nullptr) recorder->record(inputs);
        simulate_tick(state, config, inputs);
        ++tick;
        if (monster_stats) scanner.observe(state);

        for (int seat = 0; seat < players; ++seat) tally.damage_taken += state.events.damage_taken[seat];
        for (int e = 0; e < state.events.fx_count; ++e) {
            const FxEvent& fx = state.events.fx[e];
            const int slot = fx.seat - kMonsterIdBase;
            if (fx.kind == FxKind::MonsterSpawned) {
                ++tally.kinds[fx.detail].spawned;
            } else if (fx.kind == FxKind::Death && slot >= 0) {
                ++tally.kinds[state.monsters[slot].kind].killed;
            } else if ((fx.kind == FxKind::MonsterStrike || fx.kind == FxKind::ArrowHit) && slot >= 0 &&
                       fx.detail < kMaxPlayers) {
                tally.kinds[state.monsters[slot].kind].damage += fx.amount;
            }
        }
    }

    if (recorder != nullptr) recorder->finish_round(state);
    if (monster_stats) {
        scanner.finish_round();
        for (std::size_t kind = 0; kind < tally.monster_stats.size(); ++kind) tally.monster_stats[kind].add(scanner.kinds()[kind]);
    }
    ++tally.games;
    tally.ticks += tick;
    tally.stages += state.stage.index;
    const int winner = state.finished() ? state.winner : -1;
    if (winner < 0) {
        ++tally.draws;
    } else {
        ++tally.team_wins[std::min(winner, kMaxPlayers)];
    }
    if (winner == config.team_of_player(0)) {
        ++tally.wins;
        for (int seat = 0; seat < players; ++seat) tally.health_left_on_wins += state.players[seat].hp;
    }
}

void report(const std::string& name, const GameConfig& config, const Tally& tally) {
    const double games = std::max(tally.games, 1);
    std::printf("\n%s: %d players, %s, %d games\n", name.c_str(), config.active_players(),
                config.pvm() ? "pvm" : "pvp", tally.games);
    std::printf("  win %.0f%%   draw %.0f%%   average %.0fs\n", 100.0 * tally.wins / games,
                100.0 * tally.draws / games, static_cast<double>(tally.ticks) / kTickRate / games);

    if (!config.pvm()) {
        std::printf("  wins by team:");
        for (int team = 0; team < kMaxPlayers; ++team) {
            if (tally.team_wins[team] > 0) std::printf("  %d: %d", team + 1, tally.team_wins[team]);
        }
        std::printf("\n");
        return;
    }

    std::printf("  stages cleared %.1f of %d   damage taken %.0f   health left on a win %.0f\n",
                static_cast<double>(tally.stages) / games, config.stage_count,
                static_cast<double>(tally.damage_taken) / games,
                tally.wins > 0 ? static_cast<double>(tally.health_left_on_wins) / tally.wins : 0.0);
    std::printf("  %-14s %9s %9s %9s\n", "per game", "spawned", "killed", "damage");
    for (int kind = 0; kind < config.monster_kind_count; ++kind) {
        const KindTally& count = tally.kinds[static_cast<std::size_t>(kind)];
        if (count.spawned == 0) continue;
        std::printf("  %-14s %9.1f %9.1f %9.1f\n", config.monster_kinds[kind].name, count.spawned / games,
                    count.killed / games, static_cast<double>(count.damage) / games);
    }
    bool any = false;
    for (const KindStats& stats : tally.monster_stats) any = any || stats.spawned > 0;
    if (any) std::printf("%s", format_kind_stats(config, tally.monster_stats, tally.games).c_str());
}

}  // namespace

int main(int argc, char** argv) {
    int games = 10;
    double skill = 0.9;
    std::uint64_t seed = 1;
    double min_win = -1.0;
    double max_win = 2.0;
    std::string record_dir;
    bool monster_stats = false;
    std::vector<std::string> modes;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        const bool has_value = i + 1 < argc;
        if (argument == "--games" && has_value) {
            games = std::max(1, std::atoi(argv[++i]));
        } else if (argument == "--skill" && has_value) {
            skill = std::strtod(argv[++i], nullptr);
        } else if (argument == "--seed" && has_value) {
            seed = std::strtoull(argv[++i], nullptr, 10);
        } else if (argument == "--min-win" && has_value) {
            min_win = std::strtod(argv[++i], nullptr);
        } else if (argument == "--max-win" && has_value) {
            max_win = std::strtod(argv[++i], nullptr);
        } else if (argument == "--record" && has_value) {
            record_dir = argv[++i];
        } else if (argument == "--monster-stats") {
            monster_stats = true;
        } else if (argument == "--help" || argument == "-h") {
            std::puts(kUsage);
            return 0;
        } else {
            modes.push_back(argument);
        }
    }
    if (modes.empty()) {
        std::puts(kUsage);
        return 2;
    }
    if (!record_dir.empty()) {
        std::error_code error;
        std::filesystem::create_directories(record_dir, error);
    }

    int out_of_range = 0;
    for (const std::string& mode : modes) {
        GameConfig config;
        ConfigParseResult result;
        const std::string path = resolve_mode(mode);
        if (!config_load_file(path, config, result) || !result.ok) {
            std::printf("\n%s: %s\n", mode.c_str(), result.errors.empty() ? "cannot load" : result.errors.front().c_str());
            ++out_of_range;
            continue;
        }

        Tally tally;
        tally.kinds.resize(kMaxMonsterKinds);
        tally.monster_stats.resize(kMaxMonsterKinds);
        for (int game = 0; game < games; ++game) {
            ReplayRecorder recorder;
            play(config, skill, seed + static_cast<std::uint64_t>(game), tally, record_dir.empty() ? nullptr : &recorder,
                 monster_stats);
            if (record_dir.empty()) continue;
            const std::string stem = std::filesystem::path(path).stem().string();
            const std::string file = record_dir + "/" + stem + "-" + std::to_string(game + 1) + ".kreplay";
            std::string error;
            if (!save_replay(file, recorder.replay(), error)) std::printf("  %s\n", error.c_str());
        }
        report(mode, config, tally);

        const double rate = static_cast<double>(tally.wins) / tally.games;
        if (rate < min_win || rate > max_win) {
            std::printf("  OUT OF RANGE: win rate %.2f outside [%.2f, %.2f]\n", rate, std::max(min_win, 0.0),
                        std::min(max_win, 1.0));
            ++out_of_range;
        }
    }
    return out_of_range == 0 ? 0 : 1;
}
