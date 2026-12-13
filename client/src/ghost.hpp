// A ghost of the best run, in a trial: a second simulation stepped with the
// best run's inputs, tick for tick with the live one, and only drawn, so the
// trial itself is untouched.

#pragma once

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/replay.hpp"

namespace keyumi::client {

struct Ghost {
    int run = -1;  // the best run it plays, by its index in the log
    bool on = false;
    Replay replay;
    GameConfig config;
    GameState state;
    int tick = 0;
};

}  // namespace keyumi::client
