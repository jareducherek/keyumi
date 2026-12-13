#include "campaign_screen.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "palette.hpp"
#include "raylib.h"
#include "renderer.hpp"
#include "run_log.hpp"
#include "ui.hpp"

namespace keyumi::client {
namespace {

// Behind a mission unlocked: the accent, deep in shadow.
constexpr Color kUnlockShade{40, 34, 18, 255};

}  // namespace

void draw_mission_brief(const Mission& mission, int number, int stages, float shown) {
    const int width = ui_width();
    const auto alpha = static_cast<unsigned char>(std::clamp(shown, 0.0f, 1.0f) * 255.0f);
    const auto faded = [&](Color color) { return Color{color.r, color.g, color.b, static_cast<unsigned char>(color.a * alpha / 255)}; };
    const int card_width = std::min(680, width - 80);
    const int left = (width - card_width) / 2;
    const std::vector<std::string> lines = wrap_text(mission.brief, Type::Body, card_width - 48);
    const int card_height = 104 + static_cast<int>(lines.size()) * 24;
    const int top = 60;
    DrawRectangle(left, top, card_width, card_height, faded(style::kCard));
    DrawRectangle(left, top, 6, card_height, faded(style::kAccent));
    char heading[64];
    std::snprintf(heading, sizeof(heading), "MISSION %d   %d STAGE%s", number, stages, stages == 1 ? "" : "S");
    draw_text(heading, left + 24, top + 16, Type::Body, faded(style::kAccent));
    draw_text(fit_text(mission.title, Type::Heading, card_width - 48), left + 24, top + 38, Type::Heading, faded(style::kBright));
    int y = top + 86;
    for (const std::string& line : lines) {
        draw_text(line, left + 24, y, Type::Body, faded(style::kSoft));
        y += 24;
    }
}

void MissionResult::open(bool won, bool has_next, int ticks, int deaths, const MissionRecord& record,
                         const std::string& unlocked, double now) {
    won_ = won;
    has_next_ = has_next;
    ticks_ = ticks;
    deaths_ = deaths;
    record_ = record;
    unlocked_ = unlocked;
    opened_at_ = now;
    list_.resize(static_cast<int>(choices().size()), static_cast<int>(choices().size()));
    list_.select(0);
}

std::vector<MissionResult::Choice> MissionResult::choices() const {
    if (won_ && has_next_) return {Choice::Next, Choice::Retry, Choice::Campaign};
    return {Choice::Retry, Choice::Campaign};
}

namespace {

const char* choice_label(MissionResult::Choice choice) {
    switch (choice) {
        case MissionResult::Choice::Next: return "Next mission";
        case MissionResult::Choice::Retry: return "Retry";
        case MissionResult::Choice::Campaign: return "Back to the menu";
        case MissionResult::Choice::None: break;
    }
    return "";
}

Rectangle choice_box(int index, int count) {
    const float width = std::min(250.0f, (static_cast<float>(ui_width()) - 80.0f) / static_cast<float>(count) - 12.0f);
    const float total = width * static_cast<float>(count) + 16.0f * static_cast<float>(count - 1);
    const float left = (static_cast<float>(ui_width()) - total) / 2.0f;
    return Rectangle{left + static_cast<float>(index) * (width + 16.0f), static_cast<float>(ui_height()) - 112.0f, width,
                     44.0f};
}

}  // namespace

MissionResult::Choice MissionResult::update(const MenuInput& nav) {
    const std::vector<Choice> list = choices();
    const int count = static_cast<int>(list.size());
    list_.resize(count, count);
    // Side by side, so left and right choose, and up and down too.
    MenuInput keys = nav;
    keys.left = nav.left || nav.up;
    keys.right = nav.right || nav.down;
    keys.confirm = nav.confirm || nav.pad_start;
    const int picked =
        list_.update(list_input(keys, list_, [count](int place) { return choice_box(place, count); }, true));
    if (nav.back) return Choice::Campaign;
    if (IsKeyPressed(KEY_R)) return Choice::Retry;
    if (picked >= 0) return list[static_cast<std::size_t>(picked)];
    return Choice::None;
}

void MissionResult::draw(const Mission& mission, int number, double now) const {
    const int width = ui_width();
    const Color gold = style::kAccent;
    const Color dim = style::kDim;
    style::band(48, 192, 190);
    const char* headline = won_ ? "MISSION CLEARED" : "MISSION FAILED";
    draw_text(headline, width / 2 - text_width(headline, Type::Title) / 2 + 3, 67, Type::Title, style::kShadow);
    style::centered(headline, 64, Type::Title, won_ ? gold : style::kWarn);
    char heading[96];
    std::snprintf(heading, sizeof(heading), "Mission %d: %s", number, mission.title.c_str());
    style::centered(heading, 122, Type::Label, style::kBright);

    char detail[160];
    if (won_) {
        // No best is told when there is none, as after a bot's clear.
        const bool best = record_.best_ticks == ticks_;
        const std::string against = record_.best_ticks <= 0 ? ""
                                    : best                  ? "   a new best time"
                                                            : "   best " + format_run(record_.best_ticks);
        std::snprintf(detail, sizeof(detail), "cleared in %s with %d fall%s%s", format_run(ticks_).c_str(), deaths_,
                      deaths_ == 1 ? "" : "s", against.c_str());
    } else {
        std::snprintf(detail, sizeof(detail), "attempt %d   lasted %s", record_.attempts, format_run(ticks_).c_str());
    }
    style::centered(detail, 156, Type::Body, dim);

    // A first clear opens the next mission: its name grows in, in gold.
    if (!unlocked_.empty()) {
        const float age = static_cast<float>(now - opened_at_);
        const float grow = std::clamp((age - 0.4f) / 0.5f, 0.0f, 1.0f);
        const float settle = grow < 1.0f ? grow * (2.0f - grow) : 1.0f;
        const float pulse = 1.0f + 0.06f * std::sin(age * 4.0f) * std::exp(-age * 0.8f);
        const float grown = std::max(settle * pulse, 0.1f);
        const std::string text = "UNLOCKED   " + unlocked_;
        const auto alpha = static_cast<unsigned char>(255.0f * settle);
        const int wide = text_width(text, Type::Label, grown);
        const int size = static_cast<int>(static_cast<float>(text_height(Type::Label)) * grown);
        const int y = 210 - size / 2;
        DrawRectangle(width / 2 - wide / 2 - 18, y - 8, wide + 36, size + 16, style::alpha(kUnlockShade, static_cast<unsigned char>(alpha * 3 / 4)));
        DrawRectangleLines(width / 2 - wide / 2 - 18, y - 8, wide + 36, size + 16, style::alpha(gold, alpha));
        draw_text(text, Vector2{static_cast<float>(width / 2 - wide / 2), static_cast<float>(y)}, Type::Label,
                  style::alpha(gold, alpha), grown);
    }

    const std::vector<Choice> list = choices();
    const int count = static_cast<int>(list.size());
    for (int index = 0; index < count; ++index) {
        const Rectangle box = choice_box(index, count);
        const bool chosen = index == list_.selected();
        style::row(box, chosen);
        const char* label = choice_label(list[static_cast<std::size_t>(index)]);
        draw_text(label, static_cast<int>(box.x + box.width / 2) - text_width(label, Type::Label) / 2, static_cast<int>(box.y) + 12,
                 Type::Label, style::kBright);
    }
    style::centered("Left and right to choose   Enter or A to pick   R to retry   Esc or B for the menu",
             ui_height() - 52, Type::Body, style::kFaint);
}

std::string format_ticks(int ticks) {
    const int seconds = ticks / kTickRate;
    char text[32];
    std::snprintf(text, sizeof(text), "%d:%02d", seconds / 60, seconds % 60);
    return text;
}

}  // namespace keyumi::client
