#include "help.hpp"

#include <algorithm>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "controls.hpp"
#include "raylib.h"
#include "ui.hpp"

namespace keyumi::client {
namespace {

std::string keys_for(int up, int left, int down, int right) {
    if (up == KEY_W && left == KEY_A && down == KEY_S && right == KEY_D) return "WASD";
    if (up == KEY_UP && left == KEY_LEFT && down == KEY_DOWN && right == KEY_RIGHT) return "arrows";
    return key_label(up) + " " + key_label(left) + " " + key_label(down) + " " + key_label(right);
}

}  // namespace

void draw_help() {
    const int width = ui_width();
    const int height = ui_height();
    style::veil(225);
    const Color dim = style::kDim;
    const Color heading = style::kSoft;
    style::centered("HOW TO PLAY", 30, Type::Title, style::kBright);

    // The controls, one column per way of playing.
    const KeyLayout& mouse = key_layout(Binding::MouseKeyboard);
    const KeyLayout& arrows = key_layout(Binding::Keyboard);
    const int table = std::min(900, width - 60);
    const int left = (width - table) / 2;
    const int columns[4] = {left, left + table * 22 / 100, left + table * 48 / 100, left + table * 74 / 100};
    int y = 96;
    const char* titles[4] = {"", "mouse and keyboard", "arrow keys", "gamepad"};
    for (int column = 1; column < 4; ++column) draw_text(titles[column], columns[column], y, Type::Body, heading);
    y += 26;
    const std::string rows[][4] = {
        {"move", keys_for(mouse.up, mouse.left, mouse.down, mouse.right),
         keys_for(arrows.up, arrows.left, arrows.down, arrows.right), "left stick"},
        {"aim", "the mouse", "nearest enemy", "right stick"},
        {"swing", key_label(mouse.swing), key_label(arrows.swing), "RB"},
        {"shoot", key_label(mouse.shoot), key_label(arrows.shoot), "LB"},
        {"jump", key_label(mouse.jump), key_label(arrows.jump), "A"},
        {"dash", key_label(mouse.dash), key_label(arrows.dash), "B"},
        {"menu", "Esc", "Esc", "Start"},
    };
    for (const auto& row : rows) {
        draw_text(row[0], columns[0], y, Type::Body, dim);
        for (int column = 1; column < 4; ++column) {
            const std::string text = fit_text(row[column], Type::Body, table * 25 / 100);
            draw_text(text, columns[column], y, Type::Body, style::kBright);
        }
        y += 26;
    }

    // The rules that are not obvious from the screen.
    y += 18;
    // One literal a rule: adjacent literals in an array read as a missing comma.
    const char* rules[] = {
        "One hit and you are down: an arrow, a blade, a burst, a stomp, or a monster. A shield takes one hit for you, then pops.",
        "Shoot fires at once, with a short wait before the next. Your arrows are the pips over your head, and they do not come back: pick them up where they stuck, or where someone fell.",
        "Dash into an arrow as it reaches you to catch it and keep it. The start of a dash is untouchable, so a late dash goes through a shot.",
        "Land on a head to stomp it, with your dash back; jump as you land to go off it higher. Land on someone dashing or charging and you bounce off each other, both unhurt. Down in the air falls fast; against a wall you slide, and jump kicks you off it.",
        "Hold jump to go higher; down and jump drops through a ledge. In the air the dash is another jump, any of eight ways, back when you land or kick off a wall.",
        "Dash and jump together along the ground, in either order, to dash-jump: higher, and carrying the dash's speed.",
        "Swing the sword up close. A swing that meets an arrow takes it into your quiver; with the quiver full it knocks the arrow back toward whoever shot it.",
        "Chests drop in now and then: touch one for arrows, a shield, wings (jump in the air to fly), or ricochet or bomb arrows. Two arrows that meet in the air knock each other down.",
        "A dashed edge wraps: fall through a gap in the floor and come in through the roof.",
        "A big monster rocks back when hit, cutting off its swing; one that charges into a wall is dazed for a moment.",
        "A warning at the top of the screen means the level is about to change: gravity turns, or a wall moves.",
    };
    // In one column when they fit above the footer, otherwise in two side
    // by side, and in smaller type if even two run past it.
    const int footer = height - 52;
    struct Layout {
        Type type = Type::Body;
        int size = 16;  // the line's height
        int columns = 1;
        int width = 0;
        std::vector<std::vector<std::string>> lines;
        int split = 0;  // the first rule in the second column
    };
    const auto lay_out = [&](Type type, int columns) {
        Layout layout;
        layout.type = type;
        const int size = text_height(type);
        layout.size = size;
        layout.columns = columns;
        layout.width = columns == 1 ? table : (table - 40) / 2;
        int total = 0;
        for (const char* rule : rules) {
            layout.lines.push_back(wrap_text(rule, type, layout.width));
            total += static_cast<int>(layout.lines.back().size()) * (size + 4) + 6;
        }
        // The second column starts at the first rule past half the height.
        int tallest = total;
        layout.split = static_cast<int>(layout.lines.size());
        if (columns == 2) {
            int first = 0;
            for (std::size_t index = 0; index < layout.lines.size(); ++index) {
                const int rule_height = static_cast<int>(layout.lines[index].size()) * (size + 4) + 6;
                if (first + rule_height / 2 > total / 2) {
                    layout.split = static_cast<int>(index);
                    break;
                }
                first += rule_height;
            }
            tallest = std::max(first, total - first);
        }
        return std::pair<Layout, bool>{layout, y + tallest <= footer};
    };
    Layout layout;
    bool fits = false;
    for (const auto& [type, across] : {std::pair{Type::Body, 1}, std::pair{Type::Body, 2}, std::pair{Type::Caption, 2}}) {
        std::tie(layout, fits) = lay_out(type, across);
        if (fits) break;
    }
    const int top = y;
    for (std::size_t index = 0; index < layout.lines.size(); ++index) {
        const bool second = static_cast<int>(index) >= layout.split;
        if (static_cast<int>(index) == layout.split) y = top;
        const int x = second ? left + layout.width + 40 : left;
        for (const std::string& line : layout.lines[index]) {
            if (y + layout.size <= footer + 12) draw_text(line, x, y, layout.type, style::kBright);
            y += layout.size + 4;
        }
        y += 6;
    }
    style::centered("Esc, B, or Enter to close", height - 36, Type::Body, style::kFaint);
}

}  // namespace keyumi::client
