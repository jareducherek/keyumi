// The run log: a run takes its place among the player's and the bots', only
// people's runs are personal bests, quits count as attempts but rank
// nowhere, best splits are the best of each part, and the log survives
// being appended to, read back, broken, and a run cut short as it was
// written, which is moved aside so the log can go on.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "run_log.hpp"
#include "score_service.hpp"
#include "test_harness.hpp"

using namespace keyumi::client;

namespace {

std::string temp_path(const std::string& name) {
    const auto path = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove(path);
    return path.string();
}

const BoardId kTrial{"trials/trial_pillars", "Pillars trial", 0x1234, false};

std::string contents_of(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void append_raw(const std::string& path, const std::string& text) {
    std::ofstream(path, std::ios::app | std::ios::binary) << text;
}

// Removes what earlier runs of a test moved aside beside `path`.
void remove_set_aside(const std::string& path) {
    const std::filesystem::path log(path);
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator(log.parent_path(), ignored)) {
        if (entry.path().filename().string().rfind(log.filename().string() + ".torn-", 0) == 0) {
            std::filesystem::remove(entry.path(), ignored);
        }
    }
}

RunRecord run(int ticks, Outcome outcome = Outcome::Cleared, const std::string& when = "2026-11-10 10:00:00",
              std::vector<int> splits = {}) {
    RunRecord made;
    made.board = kTrial;
    made.name = "ada";
    made.humans = 1;
    made.seats = {"mouse"};
    made.outcome = outcome;
    made.ticks = ticks;
    made.when = when;
    made.splits = std::move(splits);
    return made;
}

}  // namespace

KEYUMI_TEST(a_run_takes_its_place_among_the_bots) {
    const std::string bots = temp_path("keyumi_bot_runs.toml");
    std::ofstream(bots) << "[[runs]]\nboard = \"trials/trial_pillars\"\ntitle = \"Pillars trial\"\nrules = \"0x1234\"\n"
                           "name = \"Speedrunner\"\nticks = 300\nreplay = \"best-runs/pillars/speedrunner.kreplay\"\n\n"
                           "[[runs]]\nboard = \"trials/trial_pillars\"\ntitle = \"Pillars trial\"\nrules = \"0x9999\"\n"
                           "name = \"Older rules\"\nticks = 100\n";
    RunLog log;
    std::vector<std::string> problems;
    log.load_bots(bots, problems);
    CHECK(problems.empty());
    std::string error;
    CHECK(log.add(run(400), "", error));
    CHECK_EQ(log.place(log.runs().back()), 2);
    CHECK(log.add(run(250), "", error));
    CHECK_EQ(log.place(log.runs().back()), 1);

    // A board is its rules too: the bot's run under other rules is not on it.
    const std::vector<const RunRecord*> table = log.table(kTrial);
    CHECK_EQ(table.size(), std::size_t{3});
    CHECK_EQ(table[0]->ticks, 250);
    CHECK(table[1]->bot());
    CHECK_EQ(log.par(kTrial)->name, std::string("Speedrunner"));
    // A bot's replay is found beside the file that names it.
    const std::string beside =
        (std::filesystem::path(bots).parent_path() / "best-runs/pillars/speedrunner.kreplay").string();
    CHECK_EQ(log.par(kTrial)->replay, beside);
    CHECK_EQ(log.table(kTrial, Showing::People).size(), std::size_t{2});
    CHECK_EQ(log.table(kTrial, Showing::Bots).size(), std::size_t{1});
}

KEYUMI_TEST(a_board_shows_one_run_a_bot_its_best) {
    const std::string bots = temp_path("keyumi_bot_runs_capped.toml");
    std::ofstream(bots) << "[[runs]]\nboard = \"trials/trial_pillars\"\ntitle = \"Pillars trial\"\nrules = \"0x1234\"\n"
                           "name = \"Speedrunner\"\nticks = 300\nreplay = \"best-runs/pillars/speedrunner.kreplay\"\n";
    RunLog log;
    std::vector<std::string> problems;
    log.load_bots(bots, problems);
    CHECK(problems.empty());
    std::string error;
    // The same bot again, faster, logged here, then slower: one entry, the
    // fastest, with its replay, in the bots' table and everyone's alike.
    RunRecord faster = run(250);
    faster.humans = 0;
    faster.name = "Speedrunner";
    faster.replay = "replays/speedrunner-fast.kreplay";
    CHECK(log.add(faster, "", error));
    RunRecord slower = run(400);
    slower.humans = 0;
    slower.name = "Speedrunner";
    CHECK(log.add(slower, "", error));
    RunRecord other = run(200);
    other.humans = 0;
    other.name = "Steady bot";
    CHECK(log.add(other, "", error));
    const std::vector<const RunRecord*> bots_only = log.table(kTrial, Showing::Bots, 0);
    CHECK_EQ(bots_only.size(), std::size_t{2});
    CHECK_EQ(bots_only[0]->name, std::string("Steady bot"));
    CHECK_EQ(bots_only[1]->ticks, 250);
    CHECK_EQ(bots_only[1]->replay, std::string("replays/speedrunner-fast.kreplay"));
    CHECK_EQ(log.table(kTrial, Showing::Everyone, 0).size(), std::size_t{2});
    CHECK_EQ(log.par(kTrial)->name, std::string("Steady bot"));
    // A kept-off run stands where its bot's kept run stands.
    CHECK_EQ(log.place(slower), 2);
}

KEYUMI_TEST(only_people_set_bests_and_a_quit_ranks_nowhere) {
    RunLog log;
    std::string error;
    RunRecord bot = run(100);
    bot.humans = 0;
    bot.name = "speedrunner";
    log.add(bot, "", error);
    CHECK(log.personal_best(kTrial) == nullptr);
    log.add(run(500, Outcome::OutOfTime), "", error);
    log.add(run(90, Outcome::Quit), "", error);
    log.add(run(700), "", error);
    CHECK_EQ(log.personal_best(kTrial)->ticks, 700);
    // Every run a person played is an attempt, newest first.
    CHECK_EQ(log.attempts(kTrial), 3);
    CHECK_EQ(log.history(kTrial).front()->ticks, 700);
    // A quit is no time on any board, however short.
    CHECK_EQ(log.table(kTrial).size(), std::size_t{2});

    // Survival ranks the longest, a wipe as much as anything.
    const BoardId survival{"survival/1", "Survival, alone", 0x55, true};
    RunRecord lasted = run(600, Outcome::Wiped);
    lasted.board = survival;
    log.add(lasted, "", error);
    lasted.ticks = 900;
    log.add(lasted, "", error);
    CHECK_EQ(log.personal_best(survival)->ticks, 900);
}

KEYUMI_TEST(best_splits_are_the_best_of_each_part) {
    RunLog log;
    std::string error;
    log.add(run(300, Outcome::Cleared, "2026-11-10 10:00:00", {100, 200, 300}), "", error);
    log.add(run(320, Outcome::Cleared, "2026-11-10 10:01:00", {150, 190, 320}), "", error);
    // Parts: 100 or 150, 100 or 40, 100 or 130: best 100, 40, 100.
    const std::vector<int> best = log.best_splits(kTrial);
    CHECK_EQ(best.size(), std::size_t{3});
    CHECK_EQ(best[0], 100);
    CHECK_EQ(best[1], 140);
    CHECK_EQ(best[2], 240);
}

KEYUMI_TEST(the_log_survives_appending_and_a_broken_file) {
    const std::string path = temp_path("keyumi_runs.toml");
    RunLog log;
    std::string error;
    RunRecord first = run(321, Outcome::Cleared, "2026-11-10 10:00:00", {100, 321});
    first.name = "ada \"the quick\"";
    first.seats = {"mouse", "ladder:Mythic"};
    first.replay = "replays/x.kreplay";
    first.seed = 0xfedcba9876543210ull;
    first.arrows = 9;
    CHECK(log.add(first, path, error));
    CHECK(log.add(run(400, Outcome::Quit), path, error));

    RunLog read;
    std::vector<std::string> problems;
    CHECK(read.load(path, problems));
    CHECK(problems.empty());
    CHECK_EQ(read.runs().size(), std::size_t{2});
    const RunRecord& back = read.runs().front();
    CHECK_EQ(back.name, first.name);
    CHECK_EQ(back.seats.size(), std::size_t{2});
    CHECK_EQ(back.seats[1], std::string("ladder:Mythic"));
    CHECK_EQ(back.splits.size(), std::size_t{2});
    CHECK_EQ(back.replay, first.replay);
    CHECK_EQ(back.seed, first.seed);
    CHECK_EQ(back.arrows, 9);
    CHECK(read.runs().back().outcome == Outcome::Quit);

    std::ofstream(path) << "[[runs]\nthis is not toml";
    RunLog broken;
    problems.clear();
    CHECK(!broken.load(path, problems));
    CHECK(!problems.empty());
}

KEYUMI_TEST(a_run_cut_short_is_moved_aside_and_the_log_goes_on) {
    const std::string path = temp_path("keyumi_torn_runs.toml");
    remove_set_aside(path);
    RunLog log;
    std::string error;
    CHECK(log.add(run(321), path, error));
    CHECK(log.add(run(400, Outcome::Quit), path, error));
    const std::string whole = contents_of(path);

    // A third run cut off halfway, as a crash or a full disk leaves it: the
    // two before it are read, and the half is kept aside, not lost.
    const std::string third = run_text(run(250));
    append_raw(path, third.substr(0, third.size() / 2));
    RunLog read;
    std::vector<std::string> problems;
    CHECK(read.load(path, problems));
    CHECK_EQ(read.runs().size(), std::size_t{2});
    CHECK_EQ(read.runs().front().ticks, 321);
    CHECK(!read.set_aside().empty());
    CHECK(!problems.empty());
    // Its record began a line after the run before ended.
    CHECK_EQ(contents_of(read.set_aside()), third.substr(1, third.size() / 2 - 1));
    CHECK_EQ(contents_of(path), whole + "\n");

    // And the log goes on.
    CHECK(read.add(run(250), path, error));
    RunLog again;
    problems.clear();
    CHECK(again.load(path, problems));
    CHECK(problems.empty());
    CHECK_EQ(again.runs().size(), std::size_t{3});
    CHECK(again.set_aside().empty());
    CHECK_EQ(again.personal_best(kTrial)->ticks, 250);

    // A power cut can leave zeros where a run was being written.
    const std::string before_zeros = contents_of(path);
    append_raw(path, std::string(300, '\0'));
    RunLog zeroed;
    CHECK(zeroed.load(path, problems));
    CHECK_EQ(zeroed.runs().size(), std::size_t{3});
    CHECK(!zeroed.set_aside().empty());
    CHECK(zeroed.set_aside() != read.set_aside());
    CHECK_EQ(contents_of(path), before_zeros);

    // A run for a screenshot reads what it can and leaves the file alone.
    append_raw(path, "\n[[runs]]\nboard = \"trials/trial_pillars\"\nname = \"cut");
    const std::string torn = contents_of(path);
    RunLog unattended;
    CHECK(!unattended.load(path, problems, false));
    CHECK_EQ(unattended.runs().size(), std::size_t{3});
    CHECK(unattended.set_aside().empty());
    CHECK_EQ(contents_of(path), torn);
    remove_set_aside(path);
}

KEYUMI_TEST(a_log_broken_before_its_end_is_left_for_the_player) {
    const std::string path = temp_path("keyumi_broken_runs.toml");
    remove_set_aside(path);
    const std::string broken = run_text(run(300)) + "\n[[runs]]\nboard = \"trials/trial_pillars\nticks = 1\n" +
                               run_text(run(200));
    std::ofstream(path, std::ios::binary) << broken;
    RunLog log;
    std::vector<std::string> problems;
    // Not appended to, and nothing moved, but the runs that read still show.
    CHECK(!log.load(path, problems));
    CHECK(!problems.empty());
    CHECK_EQ(log.runs().size(), std::size_t{2});
    CHECK(log.set_aside().empty());
    CHECK_EQ(contents_of(path), broken);
    remove_set_aside(path);
}

namespace {

// The queries as the log answered them before it kept anything: every run
// looked at and sorted, every time. The kept answers must be these exactly.
std::vector<const RunRecord*> scan_table(const std::vector<const RunRecord*>& every, const BoardId& board,
                                         Showing showing) {
    std::vector<const RunRecord*> entries;
    for (const RunRecord* run : every) {
        if (run->board.key != board.key || run->board.rules != board.rules || !run->scored()) continue;
        if (showing == Showing::People && run->bot()) continue;
        if (showing == Showing::Bots && !run->bot()) continue;
        entries.push_back(run);
    }
    std::stable_sort(entries.begin(), entries.end(),
                     [&](const RunRecord* a, const RunRecord* b) { return RunLog::better(board, *a, *b); });
    // One run a bot, its best, as the log's boards show them.
    std::vector<const RunRecord*> kept;
    std::vector<std::string> bots_seen;
    for (const RunRecord* run : entries) {
        if (run->bot()) {
            if (std::find(bots_seen.begin(), bots_seen.end(), run->name) != bots_seen.end()) continue;
            bots_seen.push_back(run->name);
        }
        kept.push_back(run);
    }
    return kept;
}

}  // namespace

KEYUMI_TEST(kept_answers_match_a_full_scan_as_runs_are_added) {
    const std::string bots = temp_path("keyumi_bot_runs_scan.toml");
    std::ofstream(bots) << "[[runs]]\nboard = \"trials/trial_pillars\"\nrules = \"0x1234\"\nname = \"A\"\nticks = 300\n"
                           "when = \"2026-11-10 10:00:03\"\n\n"
                           "[[runs]]\nboard = \"trials/trial_pillars\"\nrules = \"0x1234\"\nname = \"B\"\nticks = 300\n"
                           "when = \"2026-11-10 10:00:03\"\n\n"
                           "[[runs]]\nboard = \"survival/2\"\nrules = \"0x55\"\nlonger = true\nname = \"C\"\n"
                           "outcome = \"wiped\"\nticks = 800\n";
    RunLog log;
    std::vector<std::string> problems;
    log.load_bots(bots, problems);
    std::vector<RunRecord> bot_copies;
    {
        RunLog only_bots;
        only_bots.load_bots(bots, problems);
        for (const BoardId& board : {kTrial, BoardId{"survival/2", "", 0x55, true}}) {
            for (const RunRecord* run : only_bots.table(board, Showing::Bots, 0)) bot_copies.push_back(*run);
        }
    }
    CHECK_EQ(bot_copies.size(), std::size_t{3});
    const BoardId boards[] = {kTrial, BoardId{"trials/trial_pillars", "", 0x9999, false},
                              BoardId{"survival/2", "", 0x55, true}, BoardId{"mission/01/1", "", 0x77, false}};
    const Outcome outcomes[] = {Outcome::Cleared, Outcome::OutOfTime, Outcome::Wiped, Outcome::Quit};
    std::string error;
    std::uint32_t seed = 12345;
    const auto next = [&](std::uint32_t below) {
        seed = seed * 1103515245u + 12345u;
        return (seed >> 8) % below;
    };
    for (int added = 0; added < 240; ++added) {
        // Asked before the run is added, so what was kept has to go when it is.
        for (const BoardId& board : boards) CHECK(log.table(board, Showing::Everyone, 0).size() < 1000);
        RunRecord made = run(200 + static_cast<int>(next(40)) * 5, outcomes[next(4)],
                             "2026-11-10 10:0" + std::to_string(next(10)) + ":0" + std::to_string(next(10)));
        made.board = boards[next(4)];
        made.humans = next(4) == 0 ? 0 : 1;
        CHECK(log.add(made, "", error));

        // The bots' file is read into a log of its own, so the scan sees the
        // same records the log ranks.
        std::vector<const RunRecord*> every;
        for (const RunRecord& logged : log.runs()) every.push_back(&logged);
        std::vector<const RunRecord*> shipped;
        for (const BoardId& board : boards) {
            for (const RunRecord* run : log.table(board, Showing::Bots, 0)) {
                if (run < log.runs().data() || run >= log.runs().data() + log.runs().size()) shipped.push_back(run);
            }
        }
        CHECK_EQ(shipped.size(), bot_copies.size());
        every.insert(every.end(), shipped.begin(), shipped.end());
        for (const BoardId& board : boards) {
            for (const Showing showing : {Showing::Everyone, Showing::People, Showing::Bots}) {
                const std::vector<const RunRecord*> expected = scan_table(every, board, showing);
                CHECK(log.table(board, showing, 0) == expected);
                const std::vector<const RunRecord*> top = log.table(board, showing, 10);
                CHECK(top.size() == std::min<std::size_t>(10, expected.size()));
                CHECK(std::equal(top.begin(), top.end(), expected.begin()));
            }
            const std::vector<const RunRecord*> people = scan_table(every, board, Showing::People);
            const std::vector<const RunRecord*> bots_only = scan_table(every, board, Showing::Bots);
            CHECK(log.personal_best(board) == (people.empty() ? nullptr : people.front()));
            CHECK(log.par(board) == (bots_only.empty() ? nullptr : bots_only.front()));
            std::vector<const RunRecord*> history;
            for (const RunRecord& logged : log.runs()) {
                if (logged.board.key != board.key || logged.board.rules != board.rules || logged.bot()) continue;
                history.push_back(&logged);
            }
            std::reverse(history.begin(), history.end());
            CHECK(log.history(board) == history);
            CHECK_EQ(log.attempts(board), static_cast<int>(history.size()));
        }
        // Where the newest run stands: one more than the runs strictly ahead
        // of it among everyone ranked before it.
        const RunRecord& newest = log.runs().back();
        int place = 0;
        if (newest.scored()) {
            // A bot kept off its board stands where its bot's kept run does.
            const RunRecord* target = &newest;
            const std::vector<const RunRecord*> ranked = scan_table(every, newest.board, Showing::Everyone);
            if (newest.bot()) {
                for (const RunRecord* other : ranked) {
                    if (other->bot() && other->name == newest.name) {
                        target = other;
                        break;
                    }
                }
            }
            int ahead = 0;
            for (const RunRecord* other : ranked) {
                if (other == target) break;
                if (RunLog::better(newest.board, *other, *target)) ++ahead;
            }
            place = ahead + 1;
        }
        CHECK_EQ(log.place(newest), place);
    }
    // Loading again starts over, and finds the same.
    RunLog fresh;
    fresh.load_bots(bots, problems);
    CHECK_EQ(fresh.table(kTrial, Showing::Bots, 0).size(), std::size_t{2});
    CHECK(fresh.personal_best(kTrial) == nullptr);
}

KEYUMI_TEST(a_run_is_told_in_hundredths) {
    CHECK_EQ(format_run(0), std::string("0:00.00"));
    CHECK_EQ(format_run(60 * 65 + 30), std::string("1:05.50"));
    CHECK_EQ(format_delta(-25), std::string("-0.41"));
    CHECK_EQ(format_delta(60), std::string("+1.00"));
}

KEYUMI_TEST(the_local_score_service_writes_to_the_log) {
    const std::string path = temp_path("keyumi_scores.toml");
    RunLog log;
    LocalScores scores(log, path);
    std::string error;
    CHECK(scores.submit(run(444), error));
    CHECK(scores.submit(run(333), error));
    const std::vector<RunRecord> table = scores.table(kTrial, Showing::People, 10);
    CHECK_EQ(table.size(), std::size_t{2});
    CHECK_EQ(table[0].ticks, 333);
    RunLog read;
    std::vector<std::string> problems;
    CHECK(read.load(path, problems));
    CHECK_EQ(read.runs().size(), std::size_t{2});
}

KEYUMI_TEST_MAIN("run_log")
