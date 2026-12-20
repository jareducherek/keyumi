#include "panel.hpp"

#include <algorithm>
#include <cmath>

#include "palette.hpp"
#include "raylib.h"
#include "ui.hpp"

namespace keyumi::client {
namespace {

constexpr float kTitleHeight = 70.0f;
// Room at the bottom of every panel for its footer line, inside its frame,
// so the line never runs into the key hints under a tall panel.
constexpr float kFooterHeight = 22.0f;

// The panel keeps clear of the window's top edge and of the key hints along
// its bottom (style::hints), whatever screen is under it.
constexpr float kTopRoom = 16.0f;
constexpr float kHintsRoom = 46.0f;

// Rows shrink to fit a long panel in a short window.
float row_height(int count) {
    const float room =
        static_cast<float>(ui_height()) - kTopRoom - kHintsRoom - kTitleHeight - 24.0f - kFooterHeight;
    return std::clamp(room / static_cast<float>(std::max(count, 1)), 30.0f, 46.0f);
}

Rectangle panel_box(int count) {
    const float width = std::min(460.0f, static_cast<float>(ui_width()) - 60.0f);
    const float height = kTitleHeight + row_height(count) * static_cast<float>(count) + 24.0f + kFooterHeight;
    const float room = static_cast<float>(ui_height()) - kTopRoom - kHintsRoom;
    return Rectangle{(static_cast<float>(ui_width()) - width) / 2.0f, kTopRoom + std::max((room - height) / 2.0f, 0.0f),
                     width, height};
}

Rectangle row_box(int index, int count) {
    const Rectangle box = panel_box(count);
    const float height = row_height(count);
    return Rectangle{box.x + 16.0f, box.y + kTitleHeight + height * static_cast<float>(index), box.width - 32.0f,
                     height - 6.0f};
}

}  // namespace

PanelAction update_panel(const MenuInput& nav, const std::vector<PanelRow>& rows, int& selected) {
    PanelAction action;
    const int count = static_cast<int>(rows.size());
    if (count == 0) return action;
    // Every row fits, the rows shrinking to make room, so the list never scrolls.
    ListView list;
    list.resize(count, count);
    list.select(selected);
    const ListInput input = list_input(nav, list, [&](int place) { return row_box(place, count); });
    const int picked = list.update(input, [&](int row) { return rows[static_cast<std::size_t>(row)].enabled; });
    selected = list.selected();

    const PanelRow& row = rows[static_cast<std::size_t>(selected)];
    if (!row.value.empty() && !row.editing && !row.fixed) action.change = (nav.right ? 1 : 0) - (nav.left ? 1 : 0);
    // A click on the chosen row's arrow is a step that way, over the keys.
    if (input.clicked && input.pointed == selected && !row.value.empty() && !row.editing && !row.fixed) {
        const Rectangle line = row_box(selected, count);
        const int room = static_cast<int>(line.width) - 48 - text_width(row.label, Type::Label) -
                         text_width("<    >", Type::Label);
        const std::string fitted = fit_text(row.value, Type::Label, std::max(room, 0));
        const float start = line.x + line.width - 16.0f -
                            static_cast<float>(text_width("<  " + fitted + "  >", Type::Label));
        const int step = arrow_pointed(start, line.y, line.height, fitted, Type::Label);
        if (step != 0) action.change = step;
    }
    // Start closes rather than picks, so it toggles the panel like a pause button.
    if (nav.back || nav.pad_start) {
        action.closed = true;
    } else {
        action.picked = picked;
    }
    return action;
}

void draw_panel(const std::string& title, const std::vector<PanelRow>& rows, int selected, const std::string& footer) {
    const int count = static_cast<int>(rows.size());
    style::veil(150);
    const Rectangle box = panel_box(count);
    style::frame(box);
    draw_text(title, static_cast<int>(box.x + box.width / 2.0f) - text_width(title, Type::Heading) / 2,
             static_cast<int>(box.y) + 20, Type::Heading, style::kBright);

    for (int index = 0; index < count; ++index) {
        const PanelRow& row = rows[static_cast<std::size_t>(index)];
        const Rectangle line = row_box(index, count);
        const bool chosen = index == selected;
        style::row(line, chosen, row.enabled);
        const Color text = row.enabled ? style::kText : style::kDisabled;
        const int text_y = static_cast<int>(line.y + line.height / 2.0f) - 10;
        draw_text(row.label, static_cast<int>(line.x) + 16, text_y, Type::Label, text);
        if (row.editing) {
            // Text being typed: left-aligned after the label, with a caret.
            const bool caret = chosen && std::fmod(GetTime(), 1.0) < 0.5;
            const std::string value = fit_text(row.value, Type::Label, static_cast<int>(line.width) - 170) + (caret ? "_" : "");
            draw_text(value, static_cast<int>(line.x) + 140, text_y, Type::Label, style::kBright);
        } else if (!row.value.empty()) {
            // The value has what the label leaves of the row, arrows and all.
            const bool arrows = chosen && !row.fixed;
            const int room = static_cast<int>(line.width) - 48 - text_width(row.label, Type::Label) -
                             (arrows ? text_width("<    >", Type::Label) : 0);
            const std::string fitted = fit_text(row.value, Type::Label, std::max(room, 0));
            if (arrows) {
                const float start = line.x + line.width - 16.0f -
                                    static_cast<float>(text_width("<  " + fitted + "  >", Type::Label));
                draw_arrow_text(start, text_y, line.y, line.height, fitted, Type::Label, text);
            } else {
                draw_text(fitted, static_cast<int>(line.x + line.width) - 16 - text_width(fitted, Type::Label), text_y,
                         Type::Label, text);
            }
        }
    }
    if (!footer.empty()) {
        const std::string fitted = fit_text(footer, Type::Caption, static_cast<int>(box.width) - 24);
        draw_text(fitted, static_cast<int>(box.x + box.width / 2.0f) - text_width(fitted, Type::Caption) / 2,
                 static_cast<int>(box.y + box.height - kFooterHeight) - 6, Type::Caption, style::kDim);
    }
}

}  // namespace keyumi::client
