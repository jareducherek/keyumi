// What is worked out again after the menu's choices change, and in what
// order. Everything the menu shows follows from a few choices: the mode, its
// setup (arena, seats, goal, variant), the mission, and the bots. Each change
// starts the chain at its own step and runs what follows it from there, in
// one fixed order, so the rules are never read without the ladder being
// checked against them, the bots chosen for them, and the menu rebuilt.
//
// No raylib here: App runs the steps (App::refresh_after), and the order is
// tested on its own.

#pragma once

#include <array>
#include <cstdint>

namespace keyumi::client {

enum class Change : std::uint8_t {
    Mode,     // another mode: its remembered setup first, then everything after
    Setup,    // the arena, seats, goal, or variant
    Mission,  // another mission in the campaign
    Bots,     // another bot for the seats nobody here takes
    Players,  // who is here changed, which can change the seats
    Online,   // back from a lobby, whose rules were the host's: this machine's own again
    Files,    // the files read again (F2): the rules, and the boards made from them
    // A mode or mission asked for on the command line as the session starts,
    // set up already: not remembered, since the flags are for this run.
    Startup,
};

enum class Step : std::uint8_t {
    RecallSetup,    // the mode's setup as it was last left
    LoadRules,      // the ruleset, with the setup over it
    CheckLadder,    // which bot tiers were trained on other rules
    FollowMode,     // the match's rival and the name its replays go under
    ChooseBots,     // the bots these rules can be played with
    Remember,       // the player's choices for this mode, for next time
    RebuildBoards,  // every hiscore board, made from the files
    RebuildMenu,    // the rows, which say all of the above
    ResetBackdrop,  // the empty arena behind the menu, and its effects
};

inline constexpr std::array<Step, 9> kRefreshOrder = {
    Step::RecallSetup, Step::LoadRules,     Step::CheckLadder, Step::FollowMode,    Step::ChooseBots,
    Step::Remember,    Step::RebuildBoards, Step::RebuildMenu, Step::ResetBackdrop,
};

// Whether `change` runs `step`.
constexpr bool refresh_runs(Change change, Step step) {
    // Where the chain starts: each step after it depends on the one before.
    const Step first = change == Change::Mode   ? Step::RecallSetup
                       : change == Change::Bots ? Step::Remember
                                                : Step::LoadRules;
    if (static_cast<int>(step) < static_cast<int>(first)) return false;
    switch (step) {
        // Only the player's own choices are remembered, not what follows from
        // others joining, a lobby, or the files.
        case Step::Remember:
            return change == Change::Mode || change == Change::Setup || change == Change::Mission ||
                   change == Change::Bots;
        case Step::RebuildBoards: return change == Change::Files;
        // A bot shows nowhere behind the menu.
        case Step::ResetBackdrop: return change != Change::Bots;
        default: return true;
    }
}

// Whether the bots are chosen again as the mode was left (its remembered
// bot) rather than keeping the one chosen now.
constexpr bool refresh_recalls_bots(Change change) { return change == Change::Mode || change == Change::Startup; }

// How the rules' status line reads after `change`: always for the files read
// again, where the line is the point; only a problem otherwise, since a clean
// load needs no news; and never back from a lobby, whose own news is shown.
enum class RulesNews : std::uint8_t { Always, Problems, Never };
constexpr RulesNews refresh_news(Change change) {
    return change == Change::Files ? RulesNews::Always : change == Change::Online ? RulesNews::Never : RulesNews::Problems;
}

}  // namespace keyumi::client
