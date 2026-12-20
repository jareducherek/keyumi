#include "run_log.hpp"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <sstream>
#include <string_view>

#include "keyumi/file_io.hpp"
#include "toml_file.hpp"

namespace keyumi::client {
namespace {

Outcome outcome_from(const std::string& name) {
    if (name == "out_of_time") return Outcome::OutOfTime;
    if (name == "wiped") return Outcome::Wiped;
    if (name == "quit") return Outcome::Quit;
    return Outcome::Cleared;
}

int number(const toml::table& table, const char* key) {
    return static_cast<int>(table[key].value_or(std::int64_t{0}));
}

std::vector<int> numbers(const toml::table& table, const char* key) {
    std::vector<int> out;
    if (const toml::array* list = table[key].as_array()) {
        for (const toml::node& item : *list) out.push_back(static_cast<int>(item.value_or(std::int64_t{0})));
    }
    return out;
}

std::vector<std::string> strings(const toml::table& table, const char* key) {
    std::vector<std::string> out;
    if (const toml::array* list = table[key].as_array()) {
        for (const toml::node& item : *list) out.push_back(item.value_or(std::string()));
    }
    return out;
}

RunRecord read_run(const toml::table& run, bool bots) {
    RunRecord read;
    read.board.key = run["board"].value_or(std::string());
    read.board.title = run["title"].value_or(read.board.key);
    read.board.rules = std::strtoull(run["rules"].value_or(std::string("0")).c_str(), nullptr, 0);
    read.board.longer_is_better = run["longer"].value_or(false);
    read.when = run["when"].value_or(std::string());
    read.version = run["version"].value_or(std::string());
    read.seed = static_cast<std::uint64_t>(run["seed"].value_or(std::int64_t{0}));
    read.name = run["name"].value_or(std::string("?"));
    read.seats = strings(run, "seats");
    read.humans = bots ? 0 : static_cast<int>(run["humans"].value_or(std::int64_t{1}));
    read.outcome = outcome_from(run["outcome"].value_or(std::string("cleared")));
    read.ticks = number(run, "ticks");
    read.splits = numbers(run, "splits");
    read.kills = number(run, "kills");
    read.deaths = number(run, "deaths");
    read.arrows = number(run, "arrows");
    read.arrow_hits = number(run, "arrow_hits");
    read.swings = number(run, "swings");
    read.sword_hits = number(run, "sword_hits");
    read.replay = run["replay"].value_or(std::string());
    return read;
}

void read_table_runs(const toml::table& table, const std::string& path, bool bots, std::vector<RunRecord>& into,
                     std::vector<std::string>& problems) {
    const toml::array* runs = table["runs"].as_array();
    if (runs == nullptr) return;
    for (const toml::node& item : *runs) {
        const toml::table* run = item.as_table();
        if (run == nullptr) continue;
        RunRecord read = read_run(*run, bots);
        if (read.board.key.empty() || read.ticks < 0) {
            problems.push_back(path + ": a run with no board, skipped");
            continue;
        }
        into.push_back(std::move(read));
    }
}

// Reads every [[runs]] in `path`; false when the file does not parse.
bool read_runs(const std::string& path, bool bots, std::vector<RunRecord>& into, std::vector<std::string>& problems) {
    toml::table table;
    if (!read_toml(path, table, problems)) return false;
    read_table_runs(table, path, bots, into, problems);
    return true;
}

// Reads the log's `text` a run at a time, keeping every run that reads. Each
// begins on a line that begins with "[", whole or cut short, and zeros, which
// a power cut can leave where a run was being written, begin a part of their
// own. True when the only parts that do not read come at the end, after some
// that do, and then `tail` is where they begin.
bool read_runs_one_by_one(const std::string& path, const std::string& text, std::vector<RunRecord>& into,
                          std::vector<std::string>& problems, std::size_t& tail) {
    const std::size_t zeros = std::min(text.find('\0'), text.size());
    std::vector<std::size_t> starts = {0};
    for (std::size_t at = 1; at < zeros; ++at) {
        if (text[at] == '[' && text[at - 1] == '\n') starts.push_back(at);
    }
    starts.push_back(zeros);
    tail = text.size();
    bool only_at_end = true;
    for (std::size_t part = 0; part + 1 < starts.size(); ++part) {
        const std::string_view piece(text.data() + starts[part], starts[part + 1] - starts[part]);
        toml::table table;
        try {
            table = toml::parse(piece, path);
        } catch (const toml::parse_error&) {
            tail = std::min(tail, starts[part]);
            continue;
        }
        if (tail < text.size()) only_at_end = false;
        read_table_runs(table, path, false, into, problems);
    }
    if (zeros < text.size()) tail = std::min(tail, zeros);
    return only_at_end && tail > 0 && tail < text.size();
}

}  // namespace

const char* outcome_name(Outcome outcome) {
    switch (outcome) {
        case Outcome::Cleared: return "cleared";
        case Outcome::OutOfTime: return "out_of_time";
        case Outcome::Wiped: return "wiped";
        case Outcome::Quit: return "quit";
    }
    return "cleared";
}

namespace {

using KeyIndex = std::map<std::string, std::vector<std::size_t>, std::less<>>;

// What makes two bot runs the same bot: the name they are shown under, or
// the first seat's spec when there is no name.
std::string bot_type(const RunRecord& run) { return !run.name.empty() ? run.name : run.seats.empty() ? "" : run.seats.front(); }

// Where each board key's runs are in `runs`, in order.
void index_by_key(const std::vector<RunRecord>& runs, KeyIndex& index) {
    index.clear();
    for (std::size_t at = 0; at < runs.size(); ++at) index[runs[at].board.key].push_back(at);
}

}  // namespace

bool RunLog::better(const BoardId& board, const RunRecord& a, const RunRecord& b) {
    if (a.ticks != b.ticks) return board.longer_is_better ? a.ticks > b.ticks : a.ticks < b.ticks;
    // The same time: the earlier run holds the place, and a person a bot's.
    if (a.when != b.when) return a.when < b.when;
    return !a.bot() && b.bot();
}

bool RunLog::load(const std::string& path, std::vector<std::string>& problems, bool mend) {
    const bool loaded = load_runs(path, problems, mend);
    index_by_key(runs_, runs_by_key_);
    forget();
    return loaded;
}

bool RunLog::load_runs(const std::string& path, std::vector<std::string>& problems, bool mend) {
    runs_.clear();
    set_aside_.clear();
    std::error_code missing;
    if (!std::filesystem::exists(path, missing)) return true;
    std::vector<std::string> unread;
    if (read_runs(path, false, runs_, unread)) {
        problems.insert(problems.end(), unread.begin(), unread.end());
        return true;
    }
    // A log is appended a run at a time, so one that does not parse most
    // likely ends in a run cut off as it was written, by a crash, a full
    // disk, or a power cut. Read run by run, every whole one is kept, and
    // the end that is not is moved aside so the log can go on. Anything
    // else is the player's to fix, and the runs that read are only shown.
    runs_.clear();
    std::string text;
    std::size_t tail = 0;
    std::vector<std::string> skipped;
    if (!read_whole_file(path, text) || !read_runs_one_by_one(path, text, runs_, skipped, tail)) {
        problems.insert(problems.end(), unread.begin(), unread.end());
        return false;
    }
    problems.insert(problems.end(), skipped.begin(), skipped.end());
    if (!mend) {
        problems.push_back(path + ": the last run was cut short as it was written");
        return false;
    }
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    std::string aside = path + ".torn-" + stamp;
    for (int copy = 2; std::filesystem::exists(aside, missing); ++copy) {
        aside = path + ".torn-" + stamp + "-" + std::to_string(copy);
    }
    std::string error;
    if (!write_file_atomically(aside, std::string_view(text).substr(tail), error)) {
        problems.push_back(error);
        return false;
    }
    std::error_code failed;
    std::filesystem::resize_file(path, tail, failed);
    if (failed) {
        problems.push_back("cannot shorten " + path + ": " + failed.message());
        return false;
    }
    set_aside_ = aside;
    problems.push_back(path + ": the last run was cut short as it was written, and is moved aside to " + aside);
    return true;
}

void RunLog::load_bots(const std::string& path, std::vector<std::string>& problems) {
    bot_runs_.clear();
    bot_runs_by_key_.clear();
    forget();
    std::error_code missing;
    if (!std::filesystem::exists(path, missing)) return;
    read_runs(path, true, bot_runs_, problems);
    // A bot's replay is named from beside the file, which ships with the game.
    const std::filesystem::path directory = std::filesystem::path(path).parent_path();
    for (RunRecord& run : bot_runs_) {
        if (!run.replay.empty() && std::filesystem::path(run.replay).is_relative()) {
            run.replay = (directory / run.replay).string();
        }
    }
    index_by_key(bot_runs_, bot_runs_by_key_);
}

std::string run_text(const RunRecord& run) {
    const auto text = [](const std::string& value) {
        std::ostringstream out;
        out << toml::value<std::string>(value);
        return out.str();
    };
    const auto list = [&](const auto& values, auto write) {
        std::string out = "[";
        for (std::size_t index = 0; index < values.size(); ++index) out += (index > 0 ? ", " : "") + write(values[index]);
        return out + "]";
    };
    char rules[24];
    std::snprintf(rules, sizeof(rules), "%#018" PRIx64, run.board.rules);
    std::ostringstream out;
    out << "\n[[runs]]\n";
    out << "board = " << text(run.board.key) << "\n";
    out << "title = " << text(run.board.title) << "\n";
    out << "rules = \"" << rules << "\"\n";
    out << "longer = " << (run.board.longer_is_better ? "true" : "false") << "\n";
    out << "when = " << text(run.when) << "\n";
    out << "version = " << text(run.version) << "\n";
    out << "seed = " << static_cast<std::int64_t>(run.seed) << "\n";
    out << "name = " << text(run.name) << "\n";
    out << "seats = " << list(run.seats, text) << "\n";
    out << "humans = " << run.humans << "\n";
    out << "outcome = \"" << outcome_name(run.outcome) << "\"\n";
    out << "ticks = " << run.ticks << "\n";
    out << "splits = " << list(run.splits, [](int value) { return std::to_string(value); }) << "\n";
    out << "kills = " << run.kills << "\n";
    out << "deaths = " << run.deaths << "\n";
    out << "arrows = " << run.arrows << "\n";
    out << "arrow_hits = " << run.arrow_hits << "\n";
    out << "swings = " << run.swings << "\n";
    out << "sword_hits = " << run.sword_hits << "\n";
    out << "replay = " << text(run.replay) << "\n";
    return out.str();
}

bool RunLog::add(const RunRecord& run, const std::string& path, std::string& error) {
    runs_.push_back(run);
    runs_by_key_[run.board.key].push_back(runs_.size() - 1);
    forget();
    if (path.empty()) return true;
    std::error_code ignored;
    const bool fresh = !std::filesystem::exists(path, ignored);
    // The run whole, in one write, so a crash leaves all of it or none.
    const std::string heading = fresh ? "# Keyumi's run log: every run against the clock, appended as it ends.\n" : "";
    return append_to_file(path, heading + run_text(run), error);
}

const RunLog::Board& RunLog::board(const BoardId& id) const {
    auto kept = boards_.find(id.key);
    if (kept == boards_.end()) kept = boards_.emplace(id.key, std::vector<Board>()).first;
    for (const Board& known : kept->second) {
        if (known.rules == id.rules && known.longer == id.longer_is_better) return known;
    }
    Board fresh;
    fresh.rules = id.rules;
    fresh.longer = id.longer_is_better;
    // The player's runs, then the bots' that came with the game, ranked
    // stably, so a tie keeps that order. A bot's run logged here, watched,
    // ranks with the bots.
    if (const auto found = runs_by_key_.find(id.key); found != runs_by_key_.end()) {
        for (const std::size_t at : found->second) {
            const RunRecord& run = runs_[at];
            if (run.board.rules != id.rules) continue;
            if (run.scored()) fresh.ranked.push_back(&run);
            if (!run.bot()) fresh.history.push_back(&run);
        }
    }
    if (const auto found = bot_runs_by_key_.find(id.key); found != bot_runs_by_key_.end()) {
        for (const std::size_t at : found->second) {
            const RunRecord& run = bot_runs_[at];
            if (run.board.rules == id.rules && run.scored()) fresh.ranked.push_back(&run);
        }
    }
    std::stable_sort(fresh.ranked.begin(), fresh.ranked.end(),
                     [&](const RunRecord* a, const RunRecord* b) { return better(id, *a, *b); });
    // A board shows at most one run a bot: its best. Later runs of the same
    // bot (by name, or by seat spec when unnamed) drop out of the ranking,
    // whichever file they came from; people's runs are all kept.
    {
        std::vector<const RunRecord*> ranked;
        std::vector<std::string> bots_seen;
        for (const RunRecord* run : fresh.ranked) {
            if (run->bot()) {
                const std::string type = bot_type(*run);
                if (std::find(bots_seen.begin(), bots_seen.end(), type) != bots_seen.end()) continue;
                bots_seen.push_back(type);
            }
            ranked.push_back(run);
        }
        fresh.ranked = std::move(ranked);
    }
    // better() ranks people and bots alike, so either alone, ranked, is the
    // whole ranking with the other left out.
    for (const RunRecord* run : fresh.ranked) (run->bot() ? fresh.bots : fresh.people).push_back(run);
    std::reverse(fresh.history.begin(), fresh.history.end());
    kept->second.push_back(std::move(fresh));
    return kept->second.back();
}

std::vector<const RunRecord*> RunLog::table(const BoardId& board_id, Showing showing, int rows) const {
    const Board& kept = board(board_id);
    const std::vector<const RunRecord*>& entries = showing == Showing::People ? kept.people
                                                   : showing == Showing::Bots ? kept.bots
                                                                              : kept.ranked;
    const std::size_t shown = rows > 0 ? std::min(entries.size(), static_cast<std::size_t>(rows)) : entries.size();
    return std::vector<const RunRecord*>(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(shown));
}

int RunLog::place(const RunRecord& run) const {
    if (!run.scored()) return 0;
    const Board& kept = board(run.board);
    // A bot run kept off the board by a better run of the same bot stands
    // where that kept run stands.
    const RunRecord* target = &run;
    if (run.bot()) {
        for (const RunRecord* other : kept.ranked) {
            if (other->bot() && bot_type(*other) == bot_type(run)) {
                target = other;
                break;
            }
        }
    }
    int ahead = 0;
    for (const RunRecord* other : kept.ranked) {
        if (other == target) break;
        if (better(run.board, *other, *target)) ++ahead;
    }
    return ahead + 1;
}

const RunRecord* RunLog::personal_best(const BoardId& board_id) const {
    const std::vector<const RunRecord*>& mine = board(board_id).people;
    return mine.empty() ? nullptr : mine.front();
}

const RunRecord* RunLog::par(const BoardId& board_id) const {
    const std::vector<const RunRecord*>& bots = board(board_id).bots;
    return bots.empty() ? nullptr : bots.front();
}

std::vector<const RunRecord*> RunLog::history(const BoardId& board_id) const { return board(board_id).history; }

int RunLog::attempts(const BoardId& board_id) const { return static_cast<int>(board(board_id).history.size()); }

std::vector<int> RunLog::best_splits(const BoardId& board) const {
    // Each part of the course is the time between one split and the next.
    std::vector<int> best;
    for (const RunRecord* run : RunLog::board(board).history) {
        if (run->outcome != Outcome::Cleared || run->splits.empty()) continue;
        if (best.empty()) best.assign(run->splits.size(), 0);
        if (run->splits.size() != best.size()) continue;
        int previous = 0;
        for (std::size_t index = 0; index < run->splits.size(); ++index) {
            const int part = run->splits[index] - previous;
            previous = run->splits[index];
            if (best[index] == 0 || part < best[index]) best[index] = part;
        }
    }
    // As splits again: each the sum of the best parts up to it.
    for (std::size_t index = 1; index < best.size(); ++index) best[index] += best[index - 1];
    return best;
}

std::string format_run(int ticks) {
    const int hundredths = ticks * 100 / 60;
    char text[32];
    std::snprintf(text, sizeof(text), "%d:%02d.%02d", hundredths / 6000, hundredths / 100 % 60, hundredths % 100);
    return text;
}

std::string format_delta(int ticks) {
    const int hundredths = (ticks < 0 ? -ticks : ticks) * 100 / 60;
    char text[32];
    std::snprintf(text, sizeof(text), "%s%d.%02d", ticks < 0 ? "-" : "+", hundredths / 100, hundredths % 100);
    return text;
}

std::string run_log_path_beside(const std::string& settings_path) {
    const std::filesystem::path settings(settings_path);
    return (settings.has_parent_path() ? settings.parent_path() / "runs.toml" : std::filesystem::path("runs.toml")).string();
}

}  // namespace keyumi::client
