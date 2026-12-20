// The sandbox's tuning panel: the numbers that decide how the game moves and
// feels, each a slider that changes the rules while the match runs.
//
// A knob is a ruleset field. A player field changes every seat at once and
// takes hold on the next tick; gravity is part of the level, which lives in
// the game state, so it takes hold when the round restarts, which closing the
// panel does. Each slider marks the value the sandbox began with, and Save
// writes only what moved, as a TOML overlay of [players] values that a mode
// or the ruleset can take as it is.

#pragma once

#include <string>
#include <utility>
#include <vector>

#include "controls.hpp"
#include "keyumi/config.hpp"

namespace keyumi::client {

class Tuner {
public:
    struct Result {
        bool closed = false;
        bool restart = false;  // on closing: gravity or the opponent changed
        std::string status;    // a line for the status bar, after a save
    };

    // Opens the panel on `config`, with `baseline` as what each slider marks
    // as where it started, and `opponents` (seat specs, `current` playing now)
    // to pick the other seats from.
    void open(const GameConfig& config, const GameConfig& baseline, std::vector<std::string> opponents,
              const std::string& current);
    [[nodiscard]] bool is_open() const { return open_; }
    // Up and down choose, left and right change (Shift for five steps),
    // Delete puts one back, the mouse drags a slider and the wheel chooses;
    // Tab or Esc closes.
    Result update(const MenuInput& nav, GameConfig& config);
    void draw(const GameConfig& config) const;

    [[nodiscard]] const std::string& opponent() const { return opponents_[static_cast<std::size_t>(opponent_)]; }
    // The simulation's pace in the sandbox, 1 for the real one. Not saved:
    // it is for finding out whether the game wants to be faster.
    [[nodiscard]] double game_speed() const { return game_speed_; }

    // The fields that moved from the baseline, as a TOML overlay; gravity,
    // which maps set, is written as a note of what to change in them.
    [[nodiscard]] std::string overlay(const GameConfig& config) const;
    // Applies a saved overlay over `config`, returning a problem or empty.
    static std::string apply_file(const std::string& path, GameConfig& config);
    // The file Save writes, tuning_path's.
    void save_to(std::string path) { save_path_ = std::move(path); }

private:
    struct Row;
    [[nodiscard]] std::vector<Row> rows() const;

    bool open_ = false;
    GameConfig baseline_;
    std::vector<std::string> opponents_ = {"idle"};
    int opponent_ = 0;
    int opponent_when_opened_ = 0;
    double game_speed_ = 1.0;
    int selected_ = 0;
    int scroll_ = 0;
    int dragging_ = -1;
    std::vector<double> gravity_when_opened_;
    std::string save_path_ = "tuning.toml";
};

// The file a sandbox's tuning is saved to: tuning.toml beside the settings
// file, since a packaged game can write neither beside itself nor in the
// directory it was started from (which is / when opened from the Finder).
std::string tuning_path(const std::string& settings_path);
// The file it is loaded from: that one once saved, else, in a checkout,
// config/tuning.toml, where the sandbox used to keep it.
std::string tuning_source(const std::string& settings_path);

}  // namespace keyumi::client
