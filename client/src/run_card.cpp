#include "run_card.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "palette.hpp"
#include "ui.hpp"

namespace keyumi::client {
namespace {

const Color kAhead = style::kGood;
const Color kBehind = style::kWarn;
const Color kDimText = style::kDim;

// Whether `a` is a better time than `b` on the board.
bool beats(const BoardId& board, int a, int b) { return board.longer_is_better ? a > b : a < b; }

const char* outcome_word(const RunRecord& run) {
    if (run.board.longer_is_better) return "LASTED";
    switch (run.outcome) {
        case Outcome::Cleared: return "CLEARED";
        case Outcome::OutOfTime: return "OUT OF TIME";
        case Outcome::Wiped: return "WIPED OUT";
        case Outcome::Quit: return "LEFT";
    }
    return "";
}

// What a split is called: a target, a stage, or a wave.
std::string split_name(const RunRecord& run, std::size_t index) {
    const std::string& key = run.board.key;
    if (key.rfind("trials/", 0) == 0) return "target " + std::to_string(index + 1);
    if (key.rfind("survival/", 0) == 0) return "wave " + std::to_string(index + 2);
    return "stage " + std::to_string(index + 1);
}

}  // namespace

std::string ordinal(int place) {
    const int tens = place % 100;
    const char* suffix = tens >= 11 && tens <= 13 ? "th"
                         : place % 10 == 1       ? "st"
                         : place % 10 == 2       ? "nd"
                         : place % 10 == 3       ? "rd"
                                                 : "th";
    return std::to_string(place) + suffix;
}

void draw_run_card(const RunLog& log, const RunRecord& run, const RunRecord* before, Rectangle area, bool headline,
                   const char* hints) {
    const BoardId& board = run.board;
    DrawRectangleRec(area, style::kPanel);
    DrawRectangleLinesEx(area, 1.0f, style::kEdge);
    DrawRectangle(static_cast<int>(area.x), static_cast<int>(area.y), static_cast<int>(area.width), 2,
                  style::alpha(style::kAccent, 120));

    const float pad = 24.0f;
    const float left = area.x + pad;
    const float column = (area.width - pad * 2.0f) / 10.0f;
    const float middle = left + column * 4.2f;
    const float right = left + column * 6.8f;
    float y = area.y + 18.0f;

    // The time, first.
    draw_text(fit_text(board.title, Type::Body, static_cast<int>(column * 4.0f)), static_cast<int>(left),
             static_cast<int>(y), Type::Body, kDimText);
    y += 26.0f;
    if (headline) {
        draw_text(outcome_word(run), static_cast<int>(left), static_cast<int>(y), Type::Label,
                 run.scored() ? style::kAccent : kBehind);
        y += 30.0f;
    }
    const std::string time = format_run(run.ticks);
    draw_text(time, static_cast<int>(left), static_cast<int>(y), Type::Title, run.scored() ? style::kBright : kDimText);
    y += 64.0f;

    // Against the best before it, and where it stands.
    std::string against;
    Color tone = kDimText;
    const bool new_best = !run.bot() && run.scored() && (before == nullptr || beats(board, run.ticks, before->ticks));
    if (before != nullptr && run.scored()) {
        against = format_delta(run.ticks - before->ticks) + " on your best  (" + format_run(before->ticks) + ")";
        tone = beats(board, run.ticks, before->ticks) ? kAhead : kBehind;
    } else if (before != nullptr) {
        against = "your best " + format_run(before->ticks);
    } else {
        against = run.bot() ? "no time of yours yet" : run.scored() ? "your first time on this board" : "no time yet";
    }
    draw_text(fit_text(against, Type::Body, static_cast<int>(column * 4.0f)), static_cast<int>(left), static_cast<int>(y),
             Type::Body, tone);
    y += 26.0f;
    if (new_best && before != nullptr) {
        draw_text("A NEW BEST", static_cast<int>(left), static_cast<int>(y), Type::Label, style::kAccent);
        y += 28.0f;
    }
    if (run.scored()) {
        const int place = log.place(run);
        const int field = static_cast<int>(log.table(board, Showing::Everyone, 0).size());
        const std::string standing = ordinal(place) + " of " + std::to_string(field) + " on the board";
        draw_text(standing, static_cast<int>(left), static_cast<int>(y), Type::Body, style::kBright);
        y += 26.0f;
    }
    char counts[160];
    std::snprintf(counts, sizeof(counts), "%d %s   arrows %d/%d   swords %d/%d   %d fall%s", run.kills,
                  board.key.rfind("trials/", 0) == 0 ? "targets" : "kills", std::min(run.arrow_hits, run.arrows), run.arrows,
                  std::min(run.sword_hits, run.swings), run.swings, run.deaths, run.deaths == 1 ? "" : "s");
    draw_text(fit_text(counts, Type::Caption, static_cast<int>(column * 4.0f)), static_cast<int>(left),
             static_cast<int>(area.y + area.height - 30.0f), Type::Caption, kDimText);

    // The splits, against the best's.
    float split_y = area.y + 18.0f;
    draw_text("SPLITS", static_cast<int>(middle), static_cast<int>(split_y), Type::Caption, kDimText);
    split_y += 24.0f;
    const bool comparable = before != nullptr && before->splits.size() == run.splits.size();
    const float row = std::clamp((area.height - 60.0f) / static_cast<float>(std::max<std::size_t>(run.splits.size(), 1)),
                                 16.0f, 26.0f);
    if (run.splits.empty()) draw_text("none on this run", static_cast<int>(middle), static_cast<int>(split_y), Type::Body, kDimText);
    for (std::size_t index = 0; index < run.splits.size(); ++index) {
        if (split_y + row > area.y + area.height - 10.0f) break;
        draw_text(split_name(run, index), static_cast<int>(middle), static_cast<int>(split_y), Type::Body, kDimText);
        draw_text(format_run(run.splits[index]), static_cast<int>(middle + column * 1.1f), static_cast<int>(split_y),
                 Type::Body, style::kBright);
        if (comparable) {
            const int delta = run.splits[index] - before->splits[index];
            draw_text(format_delta(delta), static_cast<int>(middle + column * 2.0f), static_cast<int>(split_y), Type::Body,
                     delta <= 0 ? kAhead : kBehind);
        }
        split_y += row;
    }

    // The board, with this run lit in it.
    float board_y = area.y + 18.0f;
    draw_text("THE BOARD", static_cast<int>(right), static_cast<int>(board_y), Type::Caption, kDimText);
    board_y += 24.0f;
    const std::vector<const RunRecord*> everyone = log.table(board, Showing::Everyone, 0);
    std::vector<std::pair<int, const RunRecord*>> shown;
    for (int index = 0; index < static_cast<int>(everyone.size()) && index < 5; ++index) {
        shown.emplace_back(index + 1, everyone[static_cast<std::size_t>(index)]);
    }
    const int place = run.scored() ? log.place(run) : 0;
    if (place > 5) {
        shown.resize(4);
        shown.emplace_back(place, &run);
    }
    if (shown.empty()) draw_text("no times yet", static_cast<int>(right), static_cast<int>(board_y), Type::Body, kDimText);
    const float width = area.x + area.width - pad - right;
    for (std::size_t index = 0; index < shown.size(); ++index) {
        const auto& [rank, entry] = shown[index];
        const bool lit = entry == &run;
        // A run below the top five follows a gap.
        if (index == 4 && rank > 5) draw_text("...", static_cast<int>(right), static_cast<int>(board_y - 14.0f), Type::Caption, kDimText);
        const Rectangle box{right - 8.0f, board_y - 4.0f, width + 16.0f, 26.0f};
        if (lit) {
            DrawRectangleRec(box, Fade(style::kAccent, 0.16f));
            DrawRectangleLinesEx(box, 1.0f, style::kAccent);
        }
        draw_text(std::to_string(rank), static_cast<int>(right), static_cast<int>(board_y), Type::Body,
                 rank == 1 ? style::kAccent : style::kBright);
        const std::string name = entry->name + (entry->bot() ? " (bot)" : "");
        const Color ink = entry->bot() ? kDimText : lit ? legible(seat_color(0)) : style::kBright;
        draw_text(fit_text(name, Type::Body, static_cast<int>(width * 0.55f)), static_cast<int>(right + 30.0f),
                 static_cast<int>(board_y + 1.0f), Type::Body, ink);
        const std::string when = format_run(entry->ticks);
        draw_text(when, static_cast<int>(right + width - static_cast<float>(text_width(when, Type::Body))),
                 static_cast<int>(board_y), Type::Body, style::kBright);
        board_y += 32.0f;
    }

    if (hints != nullptr) {
        const int hint_width = text_width(hints, Type::Body);
        draw_text(hints, static_cast<int>(area.x + area.width / 2.0f) - hint_width / 2,
                 static_cast<int>(area.y + area.height + 14.0f), Type::Body, style::kFaint);
    }
}

}  // namespace keyumi::client
