// The run log: every run against the clock, once, as it ended.
//
// A run is one attempt at a course: a trial, a mission at a party size, or
// Survival at a party size, each course a board. It is logged when it ends,
// however it ends: who played and with what, the outcome, the time, the
// splits, the counts the results show, and the replay it was saved as. A
// line is a few hundred bytes, so the log is the one record kept, and the
// rest is worked out from it as it loads: personal bests (only from runs a
// person played), each board's table, places, attempts, and sums of best.
//
// A board is its key and its ruleset hash, so a change to a course's rules
// starts a fresh board rather than ranking runs played under different rules
// together; a run's hash finds its board because a board's rules are built
// the way the match's are.
//
// The log is runs.toml beside the settings, appended a run at a time, each
// in one write, and never rewritten, so a crash loses at most the run being
// written; a run cut short that way is moved aside when the log is next
// read, and the rest is kept. The bots' runs come with the game in
// bots/hiscores.toml, the same format, written by python -m
// keyumi.training.trials --hiscores, and are only read. A run and its replay
// are also exactly what an online board would take.

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace keyumi::client {

// Which board a run goes on.
struct BoardId {
    std::string key;    // "trials/trial_pillars", "mission/04_the_bog/2", "survival/1"
    std::string title;  // "Pillars trial"
    std::uint64_t rules = 0;
    bool longer_is_better = false;  // Survival: the longest run is best
};

enum class Outcome : std::uint8_t { Cleared, OutOfTime, Wiped, Quit };
const char* outcome_name(Outcome outcome);

struct RunRecord {
    BoardId board;
    std::string when;     // "2026-11-10 13:24:05", local time
    std::string version;  // the game's
    std::uint64_t seed = 0;
    std::string name;     // the player here, or the bot
    // Each party seat's player spec, in seat order: "mouse", "pad:1",
    // "ladder:Mythic". Rivals are not the party's.
    std::vector<std::string> seats;
    int humans = 0;
    Outcome outcome = Outcome::Cleared;
    int ticks = 0;
    // The tick of each target broken, stage cleared, or wave begun.
    std::vector<int> splits;
    int kills = 0;
    int deaths = 0;
    int arrows = 0;
    int arrow_hits = 0;
    int swings = 0;
    int sword_hits = 0;
    std::string replay;  // the replay's file, if one was kept

    [[nodiscard]] bool bot() const { return humans == 0; }
    // Whether it has a time to rank: a clear, or any run of a course whose
    // best is the longest.
    [[nodiscard]] bool scored() const {
        return ticks > 0 && (outcome == Outcome::Cleared || (board.longer_is_better && outcome != Outcome::Quit));
    }
};

// Who a board's table shows.
enum class Showing : std::uint8_t { Everyone, People, Bots };

class RunLog {
public:
    // Reads the log at `path`; a missing file is none. A run cut short at the
    // end, as it was being written, is left out, and with `mend` moved aside
    // to PATH.torn-STAMP (set_aside) so the log can go on. False when the log
    // will not parse otherwise, or was not mended, and then it should not be
    // appended to.
    bool load(const std::string& path, std::vector<std::string>& problems, bool mend = true);
    // Where the last load moved a run cut short, or empty.
    [[nodiscard]] const std::string& set_aside() const { return set_aside_; }
    // The bots' runs, read beside the player's.
    void load_bots(const std::string& path, std::vector<std::string>& problems);
    // Adds a run and, with `path`, appends it to the log there.
    bool add(const RunRecord& run, const std::string& path, std::string& error);

    // A board's ranked runs, best first; at most one run a bot, its best.
    [[nodiscard]] std::vector<const RunRecord*> table(const BoardId& board, Showing showing = Showing::Everyone,
                                                      int rows = 10) const;
    // Where `run` would stand on its board among everyone, from 1.
    [[nodiscard]] int place(const RunRecord& run) const;
    // The best run a person played on the board, or null.
    [[nodiscard]] const RunRecord* personal_best(const BoardId& board) const;
    // The best bot's run, or null.
    [[nodiscard]] const RunRecord* par(const BoardId& board) const;
    // Every run people played on the board, ranked or not, newest first.
    [[nodiscard]] std::vector<const RunRecord*> history(const BoardId& board) const;
    [[nodiscard]] int attempts(const BoardId& board) const;
    // The best of each split over people's clears: the fastest each part of
    // the course has been run, empty before a clear.
    [[nodiscard]] std::vector<int> best_splits(const BoardId& board) const;
    [[nodiscard]] const std::vector<RunRecord>& runs() const { return runs_; }

    [[nodiscard]] static bool better(const BoardId& board, const RunRecord& a, const RunRecord& b);

private:
    // A board's runs as the queries want them. Worked out the first time a
    // board is asked about and kept until the runs change, since the hiscores,
    // the ghost, and the run card ask every frame.
    struct Board {
        std::uint64_t rules = 0;
        bool longer = false;  // the query's, which ranks them
        std::vector<const RunRecord*> ranked;   // everyone's scored runs, best first
        std::vector<const RunRecord*> people;   // the same, people's only
        std::vector<const RunRecord*> bots;     // and bots' only
        std::vector<const RunRecord*> history;  // every run people played, newest first
    };
    [[nodiscard]] const Board& board(const BoardId& id) const;
    bool load_runs(const std::string& path, std::vector<std::string>& problems, bool mend);
    // Drops what was worked out, when the runs change: a run added may move
    // every other in memory.
    void forget() { boards_.clear(); }

    std::vector<RunRecord> runs_;
    std::vector<RunRecord> bot_runs_;
    // Where each board key's runs are, in runs_ and bot_runs_, in order.
    std::map<std::string, std::vector<std::size_t>, std::less<>> runs_by_key_;
    std::map<std::string, std::vector<std::size_t>, std::less<>> bot_runs_by_key_;
    mutable std::map<std::string, std::vector<Board>, std::less<>> boards_;
    std::string set_aside_;
};

// A run as the log writes it: a [[runs]] table.
std::string run_text(const RunRecord& run);
// "1:05.32" from ticks: hundredths, as a run against the clock is told.
std::string format_run(int ticks);
// "+0.42" or "-1.05": how far a time is from another, in seconds.
std::string format_delta(int ticks);
// runs.toml in the directory the settings file is in.
std::string run_log_path_beside(const std::string& settings_path);

}  // namespace keyumi::client
