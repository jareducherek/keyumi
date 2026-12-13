#include "hiscore_screen.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "palette.hpp"
#include "raylib.h"
#include "run_card.hpp"
#include "ui.hpp"
#include "wrap.hpp"

namespace keyumi::client {
namespace {

const char* const kGroupNames[] = {"TRIALS", "CAMPAIGN", "SURVIVAL"};
const char* const kShowingNames[] = {"EVERYONE", "YOU", "BOTS"};

constexpr int kIndexTop = 176;
constexpr int kIndexRow = 30;
constexpr float kBoardTop = 146.0f;
constexpr float kBoardRow = 34.0f;
constexpr int kTimesShown = 10;

int index_rows(int height) { return std::max(4, (height - kIndexTop - 110) / kIndexRow); }

std::string time_or_dash(const RunRecord* run) { return run == nullptr ? "-" : format_run(run->ticks); }

// The index's table across the screen, and its row at place `place`.
float index_width() { return std::min(940.0f, static_cast<float>(ui_width()) - 60.0f); }
float index_left() { return (static_cast<float>(ui_width()) - index_width()) / 2.0f; }
Rectangle index_row(int place) {
    return Rectangle{index_left(), static_cast<float>(kIndexTop + place * kIndexRow), index_width(),
                     static_cast<float>(kIndexRow - 4)};
}

// A board page's times, the left part of what it spreads across.
float board_total() { return std::min(1100.0f, static_cast<float>(ui_width()) - 60.0f); }
float board_left() { return (static_cast<float>(ui_width()) - board_total()) / 2.0f; }
float times_width() { return board_total() * 0.58f; }
Rectangle time_row(int place) {
    return Rectangle{board_left(), kBoardTop + static_cast<float>(place) * kBoardRow, times_width(), 30.0f};
}

// Tabs across the screen at `y`, `gap` apart: their boxes, for drawing and
// for the mouse to pick one.
template <std::size_t N>
std::array<Rectangle, N> tab_boxes(const char* const (&names)[N], Type type, int gap, int y) {
    int total = 0;
    for (const char* name : names) total += text_width(name, type) + gap;
    int x = ui_width() / 2 - total / 2;
    std::array<Rectangle, N> boxes{};
    for (std::size_t index = 0; index < N; ++index) {
        const int width = text_width(names[index], type);
        boxes[index] = Rectangle{static_cast<float>(x), static_cast<float>(y), static_cast<float>(width),
                                 static_cast<float>(text_height(type) + 8)};
        x += width + gap;
    }
    return boxes;
}

// The tab clicked this frame, or -1.
template <std::size_t N>
int tab_clicked(const std::array<Rectangle, N>& boxes) {
    if (!IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) return -1;
    for (std::size_t index = 0; index < N; ++index) {
        if (CheckCollisionPointRec(ui_mouse(), boxes[index])) return static_cast<int>(index);
    }
    return -1;
}

}  // namespace

void HiscoreScreen::open(std::vector<BoardId> boards, const std::string& key, bool page) {
    boards_ = std::move(boards);
    group_of_.clear();
    for (const BoardId& board : boards_) {
        group_of_.push_back(board.key.rfind("trials/", 0) == 0 ? 0 : board.key.rfind("mission/", 0) == 0 ? 1 : 2);
    }
    on_board_ = false;
    message_.clear();
    const int fits = index_rows(ui_height());
    for (int group = 0; group < kGroups; ++group) {
        rows_[static_cast<std::size_t>(group)].resize(static_cast<int>(boards_in(group).size()), fits);
    }
    for (int index = 0; index < static_cast<int>(boards_.size()); ++index) {
        if (boards_[static_cast<std::size_t>(index)].key != key) continue;
        group_ = group_of_[static_cast<std::size_t>(index)];
        const std::vector<int> in = boards_in(group_);
        rows_[static_cast<std::size_t>(group_)].select(static_cast<int>(std::find(in.begin(), in.end(), index) - in.begin()));
        if (page) open_board(index);
    }
}

void HiscoreScreen::open_board(int board) {
    on_board_ = true;
    board_ = board;
    showing_ = Showing::Everyone;
    times_.select(0);
    message_.clear();
}

std::vector<int> HiscoreScreen::boards_in(int group) const {
    std::vector<int> in;
    for (int index = 0; index < static_cast<int>(boards_.size()); ++index) {
        if (group_of_[static_cast<std::size_t>(index)] == group) in.push_back(index);
    }
    return in;
}

HiscoreScreen::Result HiscoreScreen::update(const MenuInput& nav, const RunLog& log) {
    if (!on_board_) {
        if (nav.back) return Result::Back;
        const int tab = tab_clicked(tab_boxes(kGroupNames, Type::Label, 48, 96));
        if (nav.left || nav.right || tab >= 0) {
            group_ = tab >= 0 ? tab : (group_ + (nav.right ? 1 : kGroups - 1)) % kGroups;
            message_.clear();
        }
        const std::vector<int> in = boards_in(group_);
        ListView& rows = rows_[static_cast<std::size_t>(group_)];
        rows.resize(static_cast<int>(in.size()), index_rows(ui_height()));
        if (in.empty()) return Result::Stay;
        const int picked = rows.update(list_input(nav, rows, index_row));
        if (picked >= 0) open_board(in[static_cast<std::size_t>(picked)]);
        return Result::Stay;
    }

    // A board's page.
    if (nav.back) {
        on_board_ = false;
        message_.clear();
        return Result::Stay;
    }
    const int tab = tab_clicked(tab_boxes(kShowingNames, Type::Body, 40, 106));
    if (nav.left || nav.right || tab >= 0) {
        showing_ = tab >= 0 ? static_cast<Showing>(tab)
                            : static_cast<Showing>((static_cast<int>(showing_) + (nav.right ? 1 : 2)) % 3);
        times_.select(0);
        message_.clear();
    }
    const std::vector<const RunRecord*> times =
        log.table(boards_[static_cast<std::size_t>(board_)], showing_, kTimesShown);
    times_.resize(static_cast<int>(times.size()), kTimesShown);
    if (times.empty()) return Result::Stay;
    const int picked = times_.update(list_input(nav, times_, time_row));
    if (picked >= 0) {
        const RunRecord& run = *times[static_cast<std::size_t>(picked)];
        std::error_code missing;
        if (run.replay.empty() || !std::filesystem::exists(run.replay, missing)) {
            message_ = run.bot() && run.replay.empty() ? "a bot's best has no replay; Watch the bots plays one live"
                                                       : "that run's replay is not kept";
        } else {
            chosen_ = run.replay;
            return Result::Play;
        }
    }
    return Result::Stay;
}

void HiscoreScreen::draw(const RunLog& log, const std::string& status) const {
    const int height = ui_height();
    style::veil(215);
    if (on_board_) {
        draw_board(log);
    } else {
        draw_index(log);
    }
    const std::string line = !message_.empty() ? message_ : status;
    style::status(line);
    const char* hints = on_board_ ? "Left and right: everyone, you, or the bots   Up and down to choose   Enter to watch a run   Esc or B for the index"
                                  : "Left and right for Trials, Campaign, Survival   Up and down to choose   Enter for the board   Esc or B to go back";
    style::centered(hints, height - 40, Type::Body, style::kFaint);
}

void HiscoreScreen::draw_index(const RunLog& log) const {
    const int height = ui_height();
    style::centered("HISCORES", 30, Type::Title, style::kBright);

    // The groups, as tabs.
    const auto tabs = tab_boxes(kGroupNames, Type::Label, 48, 96);
    for (int group = 0; group < kGroups; ++group) {
        const Rectangle& tab = tabs[static_cast<std::size_t>(group)];
        const bool on = group == group_;
        if (on) DrawRectangle(static_cast<int>(tab.x) - 10, 122, static_cast<int>(tab.width) + 20, 3, style::kAccent);
        draw_text(kGroupNames[group], static_cast<int>(tab.x), 96, Type::Label, on ? style::kAccent : style::kDim);
    }

    const float table_width = index_width();
    const float left = index_left();
    const float best_x = left + table_width * 0.48f;
    const float place_x = left + table_width * 0.63f;
    const float tries_x = left + table_width * 0.74f;
    const float par_x = left + table_width * 0.84f;
    draw_text("board", static_cast<int>(left) + 12, 150, Type::Caption, style::kDim);
    draw_text("your best", static_cast<int>(best_x), 150, Type::Caption, style::kDim);
    draw_text("place", static_cast<int>(place_x), 150, Type::Caption, style::kDim);
    draw_text("tries", static_cast<int>(tries_x), 150, Type::Caption, style::kDim);
    draw_text("par (bots)", static_cast<int>(par_x), 150, Type::Caption, style::kDim);

    const std::vector<int> in = boards_in(group_);
    const ListView& rows = rows_[static_cast<std::size_t>(group_)];
    const int chosen = rows.selected();
    int bests = 0;
    int sum = 0;
    int par_sum = 0;
    int pars = 0;
    for (int position = 0; position < static_cast<int>(in.size()); ++position) {
        const BoardId& board = boards_[static_cast<std::size_t>(in[static_cast<std::size_t>(position)])];
        const RunRecord* best = log.personal_best(board);
        const RunRecord* par = log.par(board);
        if (best != nullptr) {
            ++bests;
            sum += best->ticks;
        }
        if (par != nullptr) {
            ++pars;
            par_sum += par->ticks;
        }
        const int shown_at = rows.position(position);
        if (shown_at < 0) continue;
        const Rectangle box = index_row(shown_at);
        const float y = box.y;
        style::row(box, position == chosen);
        draw_text(fit_text(board.title, Type::Body, static_cast<int>(best_x - left) - 24), static_cast<int>(left) + 12,
                 static_cast<int>(y) + 4, Type::Body, style::kBright);
        draw_text(time_or_dash(best), static_cast<int>(best_x), static_cast<int>(y) + 4, Type::Body,
                 best != nullptr ? legible(seat_color(0)) : style::kDim);
        const std::string place = best != nullptr ? ordinal(log.place(*best)) : "-";
        draw_text(place, static_cast<int>(place_x), static_cast<int>(y) + 4, Type::Body, style::kBright);
        draw_text(std::to_string(log.attempts(board)), static_cast<int>(tries_x), static_cast<int>(y) + 4, Type::Body, style::kBright);
        const bool beaten = best != nullptr && par != nullptr && RunLog::better(board, *best, *par);
        draw_text(time_or_dash(par), static_cast<int>(par_x), static_cast<int>(y) + 4, Type::Body,
                 beaten ? style::kGood : style::kDim);
    }
    if (rows.more_above()) {
        draw_text("more above", static_cast<int>(left + table_width) - 80, kIndexTop - 16, Type::Caption, style::kDim);
    }
    if (rows.more_below()) {
        draw_text("more below", static_cast<int>(left + table_width) - 80, kIndexTop + rows.fits() * kIndexRow, Type::Caption,
                 style::kDim);
    }

    // The group's total: what all its boards add up to, where they are all run.
    char total[160];
    if (group_ == 2) {
        std::snprintf(total, sizeof(total), "%d of %zu boards with a run of yours", bests, in.size());
    } else if (bests == static_cast<int>(in.size()) && bests > 0) {
        std::snprintf(total, sizeof(total), "sum of your bests %s   par %s", format_run(sum).c_str(),
                      pars == bests ? format_run(par_sum).c_str() : "-");
    } else {
        std::snprintf(total, sizeof(total), "%d of %zu cleared: clear them all for a sum of bests%s%s", bests, in.size(),
                      pars == static_cast<int>(in.size()) && pars > 0 ? "   par " : "",
                      pars == static_cast<int>(in.size()) && pars > 0 ? format_run(par_sum).c_str() : "");
    }
    style::centered(total, height - 100, Type::Body, style::kDim);
}

void HiscoreScreen::draw_board(const RunLog& log) const {
    const BoardId& board = boards_[static_cast<std::size_t>(board_)];
    style::centered(board.title, 34, Type::Heading, style::kBright);
    style::centered(board.longer_is_better ? "the longest runs" : "the fastest clears", 80, Type::Caption, style::kDim);

    const auto tabs = tab_boxes(kShowingNames, Type::Body, 40, 106);
    for (int index = 0; index < 3; ++index) {
        const Rectangle& tab = tabs[static_cast<std::size_t>(index)];
        const bool on = index == static_cast<int>(showing_);
        if (on) DrawRectangle(static_cast<int>(tab.x) - 8, 128, static_cast<int>(tab.width) + 16, 3, style::kAccent);
        draw_text(kShowingNames[index], static_cast<int>(tab.x), 106, Type::Body, on ? style::kAccent : style::kDim);
    }

    // The times.
    const float total_width = board_total();
    const float left = board_left();
    const float table_width = times_width();
    float y = kBoardTop;
    const std::vector<const RunRecord*> times = log.table(board, showing_, kTimesShown);
    if (times.empty()) draw_text("no times here yet", static_cast<int>(left) + 12, static_cast<int>(y) + 8, Type::Body, style::kDim);
    for (int index = 0; index < static_cast<int>(times.size()); ++index) {
        const RunRecord& run = *times[static_cast<std::size_t>(index)];
        style::row(time_row(index), index == times_.selected());
        draw_text(std::to_string(index + 1), static_cast<int>(left) + 12, static_cast<int>(y) + 6, Type::Body,
                 index == 0 ? style::kAccent : style::kBright);
        const Color ink = run.bot() ? style::kDim : legible(seat_color(0));
        draw_text(fit_text(run.name + (run.bot() ? " (bot)" : ""), Type::Body, static_cast<int>(table_width * 0.42f)),
                 static_cast<int>(left) + 48, static_cast<int>(y) + 6, Type::Body, ink);
        draw_text(format_run(run.ticks), static_cast<int>(left + table_width * 0.52f), static_cast<int>(y) + 6, Type::Body,
                 style::kBright);
        const std::string detail = run.when.substr(0, 10) + (run.replay.empty() ? "" : "   replay");
        draw_text(detail, static_cast<int>(left + table_width * 0.70f), static_cast<int>(y) + 9, Type::Caption, style::kDim);
        y += 34.0f;
    }

    // The player's own runs on it.
    const float side = left + table_width + 30.0f;
    const float side_width = total_width - table_width - 30.0f;
    float side_y = 146.0f;
    const std::vector<const RunRecord*> history = log.history(board);
    const std::string tries = "YOUR RUNS   " + std::to_string(history.size()) + (history.size() == 1 ? " try" : " tries");
    draw_text(tries, static_cast<int>(side), static_cast<int>(side_y), Type::Caption, style::kDim);
    side_y += 22.0f;
    for (std::size_t index = 0; index < history.size() && index < 7; ++index) {
        const RunRecord& run = *history[index];
        const std::string what = run.scored() ? format_run(run.ticks) : outcome_name(run.outcome);
        draw_text(what, static_cast<int>(side), static_cast<int>(side_y), Type::Body, run.scored() ? style::kBright : style::kDim);
        draw_text(run.when, static_cast<int>(side + side_width * 0.42f), static_cast<int>(side_y) + 2, Type::Caption, style::kDim);
        side_y += 22.0f;
    }
    if (history.empty()) {
        draw_text("none yet", static_cast<int>(side), static_cast<int>(side_y), Type::Body, style::kDim);
        side_y += 22.0f;
    }

    // The best run's splits, and the best of each part.
    const RunRecord* best = log.personal_best(board);
    const std::vector<int> best_parts = log.best_splits(board);
    if (best != nullptr && !best->splits.empty()) {
        side_y += 14.0f;
        draw_text("YOUR BEST'S SPLITS", static_cast<int>(side), static_cast<int>(side_y), Type::Caption, style::kDim);
        side_y += 22.0f;
        std::vector<std::string> pieces;
        for (const int split : best->splits) pieces.push_back(format_run(split).substr(2));
        const std::vector<std::string> lines = pack_lines(pieces, "  ", static_cast<int>(side_width),
                                                          [](const std::string& line) { return text_width(line, Type::Caption); });
        for (std::size_t index = 0; index < lines.size(); ++index) {
            draw_text(lines[index], static_cast<int>(side), static_cast<int>(side_y), Type::Caption, style::kBright);
            side_y += index + 1 < lines.size() ? 18.0f : 26.0f;
        }
        if (!best_parts.empty()) {
            const std::string sum = "sum of best splits   " + format_run(best_parts.back());
            draw_text(sum, static_cast<int>(side), static_cast<int>(side_y), Type::Body, style::kAccent);
        }
    }
}

}  // namespace keyumi::client
