#include "list_view.hpp"

#include <algorithm>
#include <cstdlib>

namespace keyumi::client {

int next_fitting(int count, int from, int direction, const RowFits& fits, bool wraps) {
    if (count <= 0) return from;
    int at = from;
    for (int tries = 0; tries < count; ++tries) {
        const int next = at + direction;
        if (!wraps && (next < 0 || next >= count)) return from;
        at = (next % count + count) % count;
        if (!fits || fits(at)) return at;
    }
    return from;
}

void ListView::resize(int count, int fits, int pinned) {
    count_ = std::max(count, 0);
    fits_ = std::max(fits, 1);
    pinned_ = std::clamp(pinned, 0, count_);
    selected_ = count_ == 0 ? 0 : std::clamp(selected_, 0, count_ - 1);
    follow_selection();
}

void ListView::select(int row, const RowFits& fits) {
    if (count_ == 0) {
        selected_ = 0;
        return;
    }
    selected_ = std::clamp(row, 0, count_ - 1);
    // Forward from the row asked for to the first that can be chosen, as a
    // page that opens on a row it cannot choose lands on the next.
    while (fits && !fits(selected_) && selected_ + 1 < count_) ++selected_;
    follow_selection();
}

int ListView::update(const ListInput& input, const RowFits& fits) {
    if (count_ == 0) return -1;
    if (fits && !fits(selected_)) selected_ = next_fitting(count_, selected_, 1, fits, true);
    if (input.step != 0) selected_ = next_fitting(count_, selected_, input.step > 0 ? 1 : -1, fits, wraps_);
    // The wheel steps without going round, so a flick stops at either end.
    for (int notch = 0; notch < std::abs(input.wheel); ++notch) {
        selected_ = next_fitting(count_, selected_, input.wheel > 0 ? -1 : 1, fits, false);
    }
    int picked = -1;
    const bool pointable = input.pointed >= 0 && input.pointed < count_ && (!fits || fits(input.pointed));
    if (pointable && (input.pointer_moved || input.clicked)) selected_ = input.pointed;
    if (pointable && input.clicked) picked = input.pointed;
    if (input.confirm && (!fits || fits(selected_))) picked = selected_;
    follow_selection();
    return picked;
}

int ListView::shown() const { return std::min(fits_, count_); }

int ListView::position(int row) const {
    if (row < 0 || row >= count_) return -1;
    if (row < pinned_) return row;
    const int place = row - scroll_ + pinned_;
    return place >= pinned_ && place < fits_ ? place : -1;
}

int ListView::row_at(int position) const {
    if (position < 0 || position >= fits_) return -1;
    const int row = position < pinned_ ? position : position - pinned_ + scroll_;
    return row < count_ ? row : -1;
}

void ListView::follow_selection() {
    const int below = std::max(fits_ - pinned_, 1);
    const int last_first = std::max(pinned_, count_ - below);
    if (follow_ == Follow::Middle) {
        scroll_ = selected_ - below / 2;
    } else if (selected_ >= pinned_) {
        if (selected_ < scroll_) scroll_ = selected_;
        if (selected_ >= scroll_ + below) scroll_ = selected_ - below + 1;
    }
    scroll_ = std::clamp(scroll_, pinned_, last_first);
}

}  // namespace keyumi::client
