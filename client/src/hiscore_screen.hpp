// The hiscores screen: an index of every board, grouped Trials, Campaign,
// and Survival, each with the player's best, place, tries, and the bots'
// best as par, and a sum of bests for the group; then a board's own page,
// its times for everyone, the player, or the bots, the player's runs on it,
// and the best splits, with Enter on a time to watch it.

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "controls.hpp"
#include "list_view.hpp"
#include "run_log.hpp"

namespace keyumi::client {

class HiscoreScreen {
public:
    enum class Result : std::uint8_t { Stay, Play, Back };

    // Opens on the index, at the board named `key` if there is one; with
    // `page`, on that board's own page.
    void open(std::vector<BoardId> boards, const std::string& key = "", bool page = false);
    Result update(const MenuInput& nav, const RunLog& log);
    void draw(const RunLog& log, const std::string& status) const;
    // The replay to play after update() says Play.
    [[nodiscard]] const std::string& chosen() const { return chosen_; }

private:
    enum class Group : std::uint8_t { Trials, Campaign, Survival };
    static constexpr int kGroups = 3;

    [[nodiscard]] std::vector<int> boards_in(int group) const;
    void draw_index(const RunLog& log) const;
    void draw_board(const RunLog& log) const;

    void open_board(int board);

    std::vector<BoardId> boards_;
    std::vector<int> group_of_;  // by board
    int group_ = 0;
    // The row chosen in each group, kept in the middle of the screen as the
    // index scrolls.
    std::array<ListView, kGroups> rows_{ListView(ListView::Follow::Middle), ListView(ListView::Follow::Middle),
                                        ListView(ListView::Follow::Middle)};
    bool on_board_ = false;  // on a board's page, rather than the index
    int board_ = 0;
    Showing showing_ = Showing::Everyone;
    ListView times_;  // the time chosen on a board's page
    std::string chosen_;
    std::string message_;
};

}  // namespace keyumi::client
