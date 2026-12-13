// The end of a run against the clock: its time first, big, against the
// player's best before it and its place on the board, then its splits
// against that best's, and the board's top five with this run lit in it.

#pragma once

#include "raylib.h"
#include "run_log.hpp"

namespace keyumi::client {

// `before` is the person's best on the board before this run, or null.
// With `headline` the card says what became of the run above its time; a
// mission's result says that itself. `hints` goes under the card.
void draw_run_card(const RunLog& log, const RunRecord& run, const RunRecord* before, Rectangle area, bool headline,
                   const char* hints);

// "1st", "2nd", "11th".
std::string ordinal(int place);

}  // namespace keyumi::client
