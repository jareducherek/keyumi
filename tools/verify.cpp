// Checks a run's claim against its replay, as a board would before taking a
// score: the replay re-simulates to its recorded states, under the rules the
// board is for, to the time claimed, and clears when it says it cleared.
//
//   build/keyumi_verify replays/20261110-134919-trials.kreplay
//   build/keyumi_verify RUN.kreplay --rules 0xa65502e15e1f9276 --ticks 310 --cleared
//
// With no claims it says what the replay shows. Exits nonzero when the replay
// does not verify or a claim does not hold.

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "keyumi/replay.hpp"

using namespace keyumi;

int main(int argc, char** argv) {
    std::string path;
    bool check_rules = false;
    std::uint64_t rules = 0;
    int ticks = -1;
    bool cleared = false;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--rules" && i + 1 < argc) {
            check_rules = true;
            rules = std::strtoull(argv[++i], nullptr, 0);
        } else if (argument == "--ticks" && i + 1 < argc) {
            ticks = std::atoi(argv[++i]);
        } else if (argument == "--cleared") {
            cleared = true;
        } else if (argument == "--help" || argument == "-h") {
            std::puts("keyumi_verify REPLAY [--rules HASH] [--ticks N] [--cleared]");
            return 0;
        } else {
            path = argument;
        }
    }
    if (path.empty()) {
        std::fputs("keyumi_verify REPLAY [--rules HASH] [--ticks N] [--cleared]\n", stderr);
        return 2;
    }

    Replay replay;
    std::string error;
    if (!load_replay(path, replay, error)) {
        std::printf("%s: %s\n", path.c_str(), error.c_str());
        return 1;
    }
    ReplayOutcome outcome;
    if (!replay_inputs_are_plain(replay, error)) {
        std::printf("%s: does not verify: %s\n", path.c_str(), error.c_str());
        return 1;
    }
    if (!replay_outcome(replay, outcome, error)) {
        std::printf("%s: does not verify: %s\n", path.c_str(), error.c_str());
        return 1;
    }
    std::printf("%s: verifies, rules %#018" PRIx64 ", %d ticks (%.2f s)%s, %s\n", path.c_str(), outcome.rules, outcome.ticks,
                outcome.ticks / 60.0, outcome.all_ticks != outcome.ticks ? (", " + std::to_string(outcome.all_ticks) + " in all").c_str() : "",
                outcome.cleared ? "cleared" : "not cleared");

    int failed = 0;
    if (check_rules && outcome.rules != rules) {
        std::printf("  claim refused: played under %#018" PRIx64 ", not the board's %#018" PRIx64 "\n", outcome.rules, rules);
        ++failed;
    }
    // A run's time is its last round's, or every round's once a stage was retried.
    if (ticks >= 0 && ticks != outcome.ticks && ticks != outcome.all_ticks) {
        std::printf("  claim refused: %d ticks claimed, the replay takes %d\n", ticks, outcome.ticks);
        ++failed;
    }
    if (cleared && !outcome.cleared) {
        std::printf("  claim refused: claimed a clear, the replay does not clear\n");
        ++failed;
    }
    if (failed == 0 && (check_rules || ticks >= 0 || cleared)) std::puts("  the claim holds");
    return failed == 0 ? 0 : 1;
}
