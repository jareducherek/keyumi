#include "replay_browser.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <map>

#include "keyumi/replay.hpp"
#include "palette.hpp"
#include "raylib.h"
#include "replay_store.hpp"
#include "run_card.hpp"
#include "ui.hpp"

namespace keyumi::client {
namespace {

const char* const kFilterNames[] = {"ALL", "RUNS", "TRIALS", "CAMPAIGN", "SURVIVAL", "VERSUS", "STARRED"};

// Recordings are named STAMP-MODE.kreplay, with STAMP as YYYYMMDD-HHMMSS,
// and STAMP-MODE-2.kreplay and on for more saved in the same second.
void read_name(const std::string& stem, std::string& when, std::string& mode) {
    if (stem.size() > 16 && stem[8] == '-' && stem[15] == '-') {
        when = stem.substr(0, 4) + "-" + stem.substr(4, 2) + "-" + stem.substr(6, 2) + "  " + stem.substr(9, 2) + ":" +
               stem.substr(11, 2);
        int copy = 1;
        mode = replay_copy_of(stem.substr(16), copy);
    } else {
        when = "";
        mode = stem;
    }
}

// Newest first: the stamp leads the name, so the names backwards, with a
// later copy from the same second before the first.
bool newer_name(const std::string& a, const std::string& b) {
    int copy_a = 1;
    int copy_b = 1;
    const std::string stem_a = replay_copy_of(std::filesystem::path(a).stem().string(), copy_a);
    const std::string stem_b = replay_copy_of(std::filesystem::path(b).stem().string(), copy_b);
    return stem_a != stem_b ? stem_a > stem_b : copy_a > copy_b;
}

bool starts(const std::string& text, const char* prefix) { return text.rfind(prefix, 0) == 0; }

constexpr int kTop = 150;
constexpr int kRowHeight = 38;

int row_width() { return std::min(960, ui_width() - 60); }
int rows_fit() { return std::max(1, (ui_height() - kTop - 110) / kRowHeight); }
Rectangle row_box(int place) {
    return Rectangle{static_cast<float>((ui_width() - row_width()) / 2), static_cast<float>(kTop + place * kRowHeight),
                     static_cast<float>(row_width()), static_cast<float>(kRowHeight - 6)};
}

// The filters, as tabs across the screen: their boxes, for drawing and for
// the mouse.
std::array<Rectangle, 7> filter_tabs() {
    int total = 0;
    for (const char* name : kFilterNames) total += text_width(name, Type::Body) + 28;
    int x = ui_width() / 2 - total / 2;
    std::array<Rectangle, 7> boxes{};
    for (std::size_t index = 0; index < boxes.size(); ++index) {
        const int width = text_width(kFilterNames[index], Type::Body);
        boxes[index] = Rectangle{static_cast<float>(x), 114.0f, static_cast<float>(width), 24.0f};
        x += width + 28;
    }
    return boxes;
}

}  // namespace

void ReplayBrowser::open(const std::string& directory, const RunLog* log, std::uintmax_t budget) {
    directory_ = directory;
    log_ = log;
    budget_ = budget;
    entries_.clear();
    // The runs, by the name of the replay each was saved as.
    std::map<std::string, const RunRecord*> runs;
    if (log_ != nullptr) {
        for (const RunRecord& run : log_->runs()) {
            if (!run.replay.empty()) runs[std::filesystem::path(run.replay).filename().string()] = &run;
        }
    }
    const auto starred = starred_replays(directory);
    std::error_code ignored;
    for (const auto& file : std::filesystem::directory_iterator(directory, ignored)) {
        if (file.path().extension() != ".kreplay") continue;
        Entry entry;
        entry.path = file.path().string();
        entry.name = file.path().filename().string();
        entry.bytes = file.file_size(ignored);
        read_name(file.path().stem().string(), entry.when, entry.mode);
        if (const auto found = runs.find(entry.name); found != runs.end()) entry.run = found->second;
        entry.starred = starred.count(entry.name) > 0;
        entries_.push_back(std::move(entry));
    }
    std::sort(entries_.begin(), entries_.end(),
              [](const Entry& a, const Entry& b) { return newer_name(a.name, b.name); });
    used_ = replay_usage(directory).bytes;
    list_.resize(static_cast<int>(visible().size()), rows_fit());
    confirming_ = false;
}

void ReplayBrowser::read_details(Entry& entry) {
    entry.read = true;
    Replay replay;
    std::string error;
    if (!load_replay(entry.path, replay, error)) {
        entry.problem = error;
        return;
    }
    entry.players = replay.players;
    entry.rounds = static_cast<int>(replay.rounds.size());
    int ticks = 0;
    for (int round = 0; round < entry.rounds; ++round) {
        ticks += replay.ticks(round);
        const int winner = replay.rounds[static_cast<std::size_t>(round)].winner;
        entry.winners += (round > 0 ? " " : "") +
                         (winner >= 0 && winner < kMaxPlayers ? "P" + std::to_string(winner + 1) : std::string("-"));
    }
    entry.seconds = static_cast<double>(ticks) / static_cast<double>(kTickRate);
}

bool ReplayBrowser::shown(const Entry& entry) const {
    const std::string key = entry.run != nullptr ? entry.run->board.key : "";
    switch (filter_) {
        case Filter::All: return true;
        case Filter::Runs: return entry.run != nullptr;
        case Filter::Trials: return starts(key, "trials/");
        case Filter::Campaign: return starts(key, "mission/");
        case Filter::Survival: return starts(key, "survival/");
        case Filter::Versus: return entry.run == nullptr;
        case Filter::Starred: return entry.starred;
    }
    return true;
}

std::vector<int> ReplayBrowser::visible() const {
    std::vector<int> shown_entries;
    for (int index = 0; index < static_cast<int>(entries_.size()); ++index) {
        if (shown(entries_[static_cast<std::size_t>(index)])) shown_entries.push_back(index);
    }
    return shown_entries;
}

ReplayBrowser::Result ReplayBrowser::update(const MenuInput& nav) {
    const std::vector<int> rows = visible();
    const int count = static_cast<int>(rows.size());
    list_.resize(count, rows_fit());
    if (confirming_) {
        if (nav.confirm && count > 0) {
            std::error_code failed;
            const Entry& entry = entries_[static_cast<std::size_t>(rows[static_cast<std::size_t>(list_.selected())])];
            std::filesystem::remove(entry.path, failed);
            message_ = failed ? "could not delete it: " + failed.message() : "deleted";
            open(directory_, log_, budget_);
        } else if (nav.back) {
            confirming_ = false;
        }
        return Result::Stay;
    }
    if (nav.back) return Result::Back;
    int tab = -1;
    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        const auto tabs = filter_tabs();
        for (std::size_t index = 0; index < tabs.size(); ++index) {
            if (CheckCollisionPointRec(ui_mouse(), tabs[index])) tab = static_cast<int>(index);
        }
    }
    if (nav.left || nav.right || tab >= 0) {
        filter_ = tab >= 0 ? static_cast<Filter>(tab)
                           : static_cast<Filter>((static_cast<int>(filter_) + (nav.right ? 1 : kFilters - 1)) % kFilters);
        list_.resize(static_cast<int>(visible().size()), rows_fit());
        list_.select(0);
        message_.clear();
        return Result::Stay;
    }
    if (count == 0) return Result::Stay;
    const bool picked = list_.update(list_input(nav, list_, row_box)) >= 0;
    Entry& entry = entries_[static_cast<std::size_t>(rows[static_cast<std::size_t>(list_.selected())])];
    if (IsKeyPressed(KEY_DELETE) || IsKeyPressed(KEY_BACKSPACE) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_UP)) {
        confirming_ = true;
        message_.clear();
    }
    // A star keeps it whatever the budget.
    if (IsKeyPressed(KEY_S) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_LEFT)) {
        std::string error;
        if (star_replay(directory_, entry.name, !entry.starred, error)) {
            entry.starred = !entry.starred;
            message_ = entry.starred ? "starred: kept whatever the budget" : "no longer starred";
        } else {
            message_ = error;
        }
    }
    if ((IsKeyPressed(KEY_TAB) || pad_pressed(GAMEPAD_BUTTON_MIDDLE_LEFT)) && entry.run != nullptr) {
        board_ = entry.run->board.key;
        return Result::Board;
    }
    if (picked) {
        if (!entry.read && entry.run == nullptr) read_details(entry);
        if (!entry.problem.empty()) {
            message_ = "it will not play: " + entry.problem;
        } else {
            chosen_ = entry.path;
            return Result::Play;
        }
    }
    return Result::Stay;
}

void ReplayBrowser::draw(const std::string& status) const {
    const int width = ui_width();
    const int height = ui_height();
    style::veil(215);
    const Color dim = style::kDim;
    style::centered("REPLAYS", 30, Type::Title, style::kBright);
    char count[96];
    std::snprintf(count, sizeof(count), "%zu in replays/, %s of %s, newest first", entries_.size(), format_bytes(used_).c_str(),
                  budget_ > 0 ? format_bytes(budget_).c_str() : "any size");
    style::centered(count, 88, Type::Caption, dim);

    // The filters, as tabs.
    const auto tabs = filter_tabs();
    for (int index = 0; index < kFilters; ++index) {
        const Rectangle& tab = tabs[static_cast<std::size_t>(index)];
        const bool on = index == static_cast<int>(filter_);
        if (on) DrawRectangle(static_cast<int>(tab.x) - 6, 134, static_cast<int>(tab.width) + 12, 3, style::kAccent);
        draw_text(kFilterNames[index], static_cast<int>(tab.x), 114, Type::Body, on ? style::kAccent : dim);
    }

    const std::vector<int> rows = visible();
    const int row_width = std::min(960, width - 60);
    const int left = (width - row_width) / 2;
    const int top = kTop;
    if (rows.empty()) {
        style::centered(entries_.empty() ? "nothing recorded yet: every match is saved here when it ends" : "none of these",
                 top + 20, Type::Body, dim);
    }
    for (int position = 0; position < static_cast<int>(rows.size()); ++position) {
        const int place = list_.position(position);
        if (place < 0) continue;
        Entry& entry = entries_[static_cast<std::size_t>(rows[static_cast<std::size_t>(position)])];
        if (entry.run == nullptr && !entry.read) read_details(entry);
        const Rectangle box = row_box(place);
        const int y = static_cast<int>(box.y);
        style::row(box, position == list_.selected());
        const std::string what = entry.run != nullptr ? entry.run->board.title : entry.mode;
        draw_text(fit_text(what, Type::Body, row_width * 30 / 100), left + 14, y + 8, Type::Body,
                 entry.problem.empty() ? style::kBright : style::alpha(style::kWarn, 200));
        draw_text(entry.when, left + row_width * 33 / 100, y + 10, Type::Caption, dim);
        std::string summary;
        if (entry.run != nullptr) {
            const RunRecord& run = *entry.run;
            summary = run.scored() ? format_run(run.ticks) : outcome_name(run.outcome);
            if (run.scored() && log_ != nullptr) summary += "   " + ordinal(log_->place(run));
            summary += "   " + run.name;
        } else if (!entry.problem.empty()) {
            summary = entry.problem;
        } else {
            char text[160];
            std::snprintf(text, sizeof(text), "%d player%s   %d round%s   %d:%02d   %s", entry.players,
                          entry.players == 1 ? "" : "s", entry.rounds, entry.rounds == 1 ? "" : "s",
                          static_cast<int>(entry.seconds) / 60,
                          static_cast<int>(entry.seconds) % 60, entry.winners.c_str());
            summary = text;
        }
        draw_text(fit_text(summary, Type::Body, row_width * 38 / 100), left + row_width * 49 / 100, y + 9, Type::Body, style::kBright);
        const std::string tail = (entry.starred ? "starred   " : "") + format_bytes(entry.bytes);
        draw_text(tail, left + row_width - 14 - text_width(tail, Type::Caption), y + 11, Type::Caption,
                 entry.starred ? style::kAccent : dim);
    }

    std::string line = !status.empty() ? status : message_;
    if (confirming_ && !rows.empty()) {
        const Entry& entry = entries_[static_cast<std::size_t>(rows[static_cast<std::size_t>(list_.selected())])];
        line = "Delete " + entry.mode + " from " + entry.when + "?   Enter or A to delete   Esc or B to keep it";
    }
    style::status(line);
    style::centered("Left and right to narrow   Enter to watch   S or X to star   Tab for its board   Delete or Y to delete   Esc to go back",
             height - 40, Type::Body, style::kFaint);
}

}  // namespace keyumi::client
