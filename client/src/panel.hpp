// A small centred panel of choices, for the pause menu and the settings:
// up and down choose, left and right change a value, Enter or A picks, and
// the mouse can point and click.

#pragma once

#include <string>
#include <vector>

#include "controls.hpp"

namespace keyumi::client {

struct PanelRow {
    std::string label;
    std::string value;  // drawn as "<  value  >" when the row can change
    bool enabled = true;
    bool editing = false;  // the value is text being typed, drawn with a caret
    bool fixed = false;    // the value shows, but left and right do not change it
};

struct PanelAction {
    int picked = -1;      // the row picked this frame, or -1
    int change = 0;       // -1 or 1 on the selected row, from left and right
    bool closed = false;  // Esc, B, or Start: leave the panel
};

PanelAction update_panel(const MenuInput& nav, const std::vector<PanelRow>& rows, int& selected);
void draw_panel(const std::string& title, const std::vector<PanelRow>& rows, int selected, const std::string& footer);

}  // namespace keyumi::client
