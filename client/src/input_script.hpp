// Scripted input for unattended checks of the menus and panels, which no
// screenshot can reach without keys: --input "30:ESCAPE 40:DOWN 50:ENTER"
// presses Escape on the 30th frame, and so on. Each press is let go a frame
// later. CLICK@X,Y moves the pointer to X,Y (in the window's points) and
// clicks, MOVE@X,Y only moves it, and WHEEL@N turns the wheel N notches.

#pragma once

#include <string>
#include <vector>

namespace keyumi::client {

class InputScript {
public:
    // False, with the bad word in `error`, when `script` does not read.
    bool parse(const std::string& script, std::string& error);
    // Plays what the script has for frame `frame`, and lets go of last frame's presses.
    void play(int frame);
    [[nodiscard]] bool empty() const { return steps_.empty(); }

private:
    struct Step {
        int frame = 0;
        int key = 0;      // a raylib key, or 0
        int button = -1;  // a mouse button to click, or -1
        bool move = false;
        int x = 0;
        int y = 0;
        int wheel = 0;
    };
    std::vector<Step> steps_;
    std::vector<int> held_keys_;
    std::vector<int> held_buttons_;
};

}  // namespace keyumi::client
