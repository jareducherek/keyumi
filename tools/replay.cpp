// Inspects and verifies recorded matches.
//
//   build/keyumi_replay replays/20261031-101500.kreplay
//   build/keyumi_replay --ruleset replays/*.kreplay
//   build/keyumi_replay --moments replays/*.kreplay
//   build/keyumi_replay --monster-stats replays/*.kreplay
//
// For each file: the ruleset it was played under, then each round's length
// and winner, re-simulated from the recorded inputs to confirm it still ends
// in the state it was recorded in. Exits nonzero if any file fails to load or
// verify, so it can gate a change to the simulation: a replay that stops
// verifying means the change altered how the game plays out.
//
// --moments lists what happened in each round worth finding again (replay_scan.hpp),
// and --monster-stats adds up how every monster kind fought across all the
// files, by name.

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "keyumi/replay.hpp"
#include "keyumi/replay_scan.hpp"
#include "keyumi/simulation.hpp"

using namespace keyumi;

namespace {

constexpr const char* kUsage = "keyumi_replay [--ruleset] [--moments] [--monster-stats] FILE...";

std::string describe_winner(std::int32_t winner) {
    if (winner == kTeamMonsters) return "monsters";
    if (winner < 0) return "draw";
    return "team " + std::to_string(winner + 1);
}

std::string describe_combatant(const GameConfig& config, int id, int monster_kind) {
    if (id < 0) return "";
    if (id < kMaxPlayers) return "seat " + std::to_string(id + 1);
    if (monster_kind >= 0 && monster_kind < config.monster_kind_count) return config.monster_kinds[monster_kind].name;
    return "a monster";
}

void print_moment(const GameConfig& config, const Moment& moment) {
    const double seconds = static_cast<double>(moment.tick) / kTickRate;
    std::printf("    round %d  %d:%05.2f  %-8s", moment.round + 1, static_cast<int>(seconds) / 60,
                seconds - 60.0 * (static_cast<int>(seconds) / 60), moment_kind_name(moment.kind));
    if (moment.seat >= 0) std::printf("  seat %d", moment.seat + 1);
    switch (moment.kind) {
        case MomentKind::WaveStarted: std::printf("  wave %d", moment.other + 1); break;
        case MomentKind::StageCleared: std::printf("  stage %d", moment.other + 1); break;
        case MomentKind::Kill:
        case MomentKind::Stuck:
        case MomentKind::Whiff: std::printf("  %s", describe_combatant(config, moment.other, moment.monster_kind).c_str()); break;
        case MomentKind::Stomp: std::printf("  on %s", describe_combatant(config, moment.other, moment.monster_kind).c_str()); break;
        default:
            if (moment.other >= 0) std::printf("  by %s", describe_combatant(config, moment.other, moment.monster_kind).c_str());
            break;
    }
    std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
    bool print_ruleset = false;
    bool print_moments = false;
    bool print_stats = false;
    int files = 0;
    int failures = 0;
    std::vector<KindStats> totals(kMaxMonsterKinds);
    // Only its kind names are used: every kind seen, in the order first seen.
    GameConfig last_config;
    last_config.monster_kind_count = 0;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--ruleset") {
            print_ruleset = true;
            continue;
        }
        if (argument == "--moments") {
            print_moments = true;
            continue;
        }
        if (argument == "--monster-stats") {
            print_stats = true;
            continue;
        }
        if (argument == "--help" || argument == "-h") {
            std::puts(kUsage);
            return 0;
        }
        ++files;

        Replay replay;
        std::string error;
        if (!load_replay(argument, replay, error)) {
            std::printf("%s: %s\n", argument.c_str(), error.c_str());
            ++failures;
            continue;
        }

        std::printf("%s: %d players, %zu rounds, ruleset %016llx\n", argument.c_str(), replay.players,
                    replay.rounds.size(), static_cast<unsigned long long>(replay.ruleset_hash));
        if (print_ruleset) std::printf("%s\n", replay.ruleset.c_str());

        for (int round = 0; round < static_cast<int>(replay.rounds.size()); ++round) {
            const ReplayRound& recorded = replay.rounds[static_cast<std::size_t>(round)];
            const int ticks = replay.ticks(round);
            std::printf("  round %d: %d ticks (%.1fs), seed %llu, %s\n", round + 1, ticks,
                        static_cast<double>(ticks) / kTickRate, static_cast<unsigned long long>(recorded.seed),
                        describe_winner(recorded.winner).c_str());
        }

        int failed_round = 0;
        if (verify_replay(replay, error, &failed_round)) {
            std::printf("  verified: every round replays to its recorded state\n");
        } else {
            std::printf("  DESYNC: %s\n", error.c_str());
            ++failures;
        }

        if (!print_moments && !print_stats) continue;
        std::vector<Moment> moments;
        std::vector<KindStats> kinds;
        GameConfig config;
        if (!scan_replay(replay, moments, kinds, error) || !replay_config(replay, config, error)) {
            std::printf("  cannot scan: %s\n", error.c_str());
            continue;
        }
        if (print_moments) {
            std::printf("  %zu moments\n", moments.size());
            for (const Moment& moment : moments) print_moment(config, moment);
        }
        // Kinds are added up by name, since files from different modes may
        // number them differently.
        for (int kind = 0; kind < config.monster_kind_count; ++kind) {
            int index = last_config.find_monster_kind(config.monster_kinds[kind].name);
            if (index < 0) {
                if (last_config.monster_kind_count >= kMaxMonsterKinds) continue;
                index = last_config.monster_kind_count++;
                last_config.monster_kinds[index] = config.monster_kinds[kind];
            }
            totals[static_cast<std::size_t>(index)].add(kinds[static_cast<std::size_t>(kind)]);
        }
    }

    if (files == 0) {
        std::puts(kUsage);
        return 2;
    }
    if (print_stats) {
        std::printf("\nmonster kinds over %d files:\n%s", files, format_kind_stats(last_config, totals, files).c_str());
    }
    return failures == 0 ? 0 : 1;
}
