// One list of rows to choose from, for every screen that has one: the menu,
// the panels, the hiscores, the replays, the lobby, and the rest. It keeps
// the selection, skips rows that cannot be chosen, goes round from the last
// row to the first where the list wraps, scrolls to keep the selection on
// screen, and follows the mouse: the row under a moving pointer is chosen, a
// click picks it, and the wheel steps through the rows.
//
// No raylib here, so the logic is tested on its own: the screen finds the row
// under the pointer from its own layout (list_input in ui.hpp does it from
// each row's box) and hands it in with the frame's keys.

#pragma once

#include <cstdint>
#include <functional>

namespace keyumi::client {

// Whether row `index` can be chosen; empty for every row.
using RowFits = std::function<bool(int)>;

// The next index from `from`, a step at a time in `direction` (1 or -1), that
// `fits` accepts, going round past either end when `wraps`. `from` itself
// when nothing else does, or, without wrapping, when the end comes first.
int next_fitting(int count, int from, int direction, const RowFits& fits, bool wraps = true);

// What a list reads in a frame.
struct ListInput {
    int step = 0;          // -1 or 1 from the keys, along the list
    int wheel = 0;         // notches of the wheel this frame, positive toward the top of the list
    int pointed = -1;      // the row under the pointer, or -1
    bool pointer_moved = false;
    bool clicked = false;  // the button went down this frame, over `pointed`
    bool confirm = false;  // Enter or A
};

class ListView {
public:
    // How the rows scroll to keep the selection on screen: just far enough
    // at the edges, or with the selection kept in the middle.
    enum class Follow : std::uint8_t { Edges, Middle };

    explicit ListView(Follow follow = Follow::Edges, bool wraps = true) : follow_(follow), wraps_(wraps) {}

    // How many rows there are, how many fit on screen at once, and how many
    // at the top stay there while the rest scroll under them. Called before
    // each frame's update and drawing, since any of them can change.
    void resize(int count, int fits, int pinned = 0);
    // A frame's input: the keys and the wheel move the selection, skipping
    // rows `fits` refuses; the pointer chooses what it moves over. Returns the
    // row picked, by Enter or a click, or -1.
    int update(const ListInput& input, const RowFits& fits = {});
    // Chooses `row`, or the first row from it on that `fits` accepts.
    void select(int row, const RowFits& fits = {});

    [[nodiscard]] int selected() const { return selected_; }
    [[nodiscard]] int count() const { return count_; }
    // The first row on screen below the pinned ones.
    [[nodiscard]] int scroll() const { return scroll_; }
    // How many places fit on screen, pinned rows included, and how many show
    // a row: as many as fit, or as there are rows when fewer.
    [[nodiscard]] int fits() const { return fits_; }
    [[nodiscard]] int shown() const;
    // Where `row` is on screen, counting places from the top, or -1 when it
    // is scrolled out of sight. A pinned row never scrolls.
    [[nodiscard]] int position(int row) const;
    // The row at place `position` on screen, or -1.
    [[nodiscard]] int row_at(int position) const;
    [[nodiscard]] bool more_above() const { return scroll_ > pinned_; }
    [[nodiscard]] bool more_below() const { return scroll_ + fits_ - pinned_ < count_; }

private:
    void follow_selection();

    Follow follow_;
    bool wraps_;
    int count_ = 0;
    int fits_ = 1;
    int pinned_ = 0;
    int selected_ = 0;
    int scroll_ = 0;
};

}  // namespace keyumi::client
