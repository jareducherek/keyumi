// What every scene shares, handed to each rather than reached for through the
// session: the player's settings, the run log and the boards made from it,
// the bot ladder, the art and the sounds, the effects, the menu's showcase,
// the status line, and this frame's time and menu keys.

#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "assets.hpp"
#include "audio.hpp"
#include "controls.hpp"
#include "ladder.hpp"
#include "raylib.h"
#include "run_log.hpp"
#include "score_service.hpp"
#include "settings.hpp"
#include "showcase.hpp"
#include "sprites.hpp"
#include "theme.hpp"
#include "vfx.hpp"

namespace keyumi::client {

// A line along the bottom of the screen for a few seconds: what was saved,
// what went wrong, what changed.
class StatusLine {
public:
    void say(std::string text, double seconds) {
        text_ = std::move(text);
        left_ = seconds;
    }
    // Adds to what is shown, keeping its time.
    void add(const std::string& more) { text_ += more; }
    void tick(double seconds) {
        if (left_ > 0.0) left_ -= seconds;
    }
    // The line, while it shows; empty once its time is up.
    [[nodiscard]] std::string shown() const { return left_ > 0.0 ? text_ : std::string(); }
    [[nodiscard]] const std::string& text() const { return text_; }

private:
    std::string text_;
    double left_ = 0.0;
};

struct Services {
    explicit Services(std::string assets_root) : assets(std::move(assets_root)) {}

    Settings settings;
    // Every run against the clock, the bots' beside, the score service runs
    // reach the boards through, and every board there is, worked out at
    // startup and again on F2, since each takes a ruleset or two to read.
    RunLog run_log;
    std::optional<LocalScores> scores;
    std::vector<BoardId> boards;
    Ladder ladder;
    std::string ladder_error;
    Assets assets;
    SpriteSet sprites;
    Themes themes;
    const Texture2D* logo = nullptr;
    Vfx vfx;
    Audio audio;
    // Behind the menu: the campaign's missions played by bots, starting from
    // the one this player is up to.
    Showcase showcase;
    StatusLine status;
    // This frame's time and menu keys.
    float frame_seconds = 0.0f;
    MenuInput nav;
};

}  // namespace keyumi::client
