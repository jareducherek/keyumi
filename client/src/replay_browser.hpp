// The replay browser: the replays folder, newest first, to watch again,
// star to keep, or throw away.
//
// A replay of a run against the clock is found by its run in the log, so
// the list says what it was, how long it took, and where it stands without
// opening the file; other replays, a versus match, are opened as they come
// into view. The list can be narrowed to the runs, one group of boards, the
// versus matches, or the starred, and says how much of its budget the
// folder uses.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "controls.hpp"
#include "list_view.hpp"
#include "replay_store.hpp"
#include "run_log.hpp"

namespace keyumi::client {

class ReplayBrowser {
public:
    enum class Result : std::uint8_t { Stay, Play, Board, Back };

    // `log` names the runs the replays are of; `budget` is the folder's most.
    void open(const std::string& directory, const RunLog* log = nullptr, std::uintmax_t budget = 0);
    Result update(const MenuInput& nav);
    // The file to play after update() says Play.
    [[nodiscard]] const std::string& chosen() const { return chosen_; }
    // The board to open after update() says Board.
    [[nodiscard]] const std::string& board() const { return board_; }
    // What the folder holds, as the browser last counted it: on opening, and
    // after each replay deleted.
    [[nodiscard]] ReplayUsage usage() const { return ReplayUsage{used_, static_cast<int>(entries_.size())}; }
    void draw(const std::string& status) const;

private:
    enum class Filter : std::uint8_t { All, Runs, Trials, Campaign, Survival, Versus, Starred };
    static constexpr int kFilters = 7;

    struct Entry {
        std::string path;
        std::string name;  // the file's name, as runs and stars know it
        std::string mode;
        std::string when;
        std::uintmax_t bytes = 0;
        const RunRecord* run = nullptr;
        bool starred = false;
        // A versus match's, read from the file when first shown.
        bool read = false;
        int players = 0;
        int rounds = 0;
        double seconds = 0.0;
        std::string winners;  // round by round, "P1 P2 -" with - for a draw
        std::string problem;  // why it will not play
    };

    [[nodiscard]] bool shown(const Entry& entry) const;
    [[nodiscard]] std::vector<int> visible() const;
    static void read_details(Entry& entry);

    std::string directory_;
    const RunLog* log_ = nullptr;
    std::uintmax_t budget_ = 0;
    std::uintmax_t used_ = 0;
    mutable std::vector<Entry> entries_;
    Filter filter_ = Filter::All;
    // The entry chosen, within the visible ones, kept in the middle as the
    // list scrolls.
    ListView list_{ListView::Follow::Middle};
    bool confirming_ = false;  // asked whether to delete the selected one
    std::string chosen_;
    std::string board_;
    std::string message_;
};

}  // namespace keyumi::client
