// What plays each seat, as the command line and the menu name it: "human",
// "mouse", "keys", "pad:N", "bot:SKILL", "mlp:PATH", "ladder:NAME", or "idle"
// (options.hpp says what each is). A whole match's worth is one value, so it
// is copied, handed over, and kept in one piece.

#pragma once

#include <array>
#include <string>

#include "keyumi/game_state.hpp"

namespace keyumi::client {

using SeatSpecs = std::array<std::string, kMaxPlayers>;

}  // namespace keyumi::client
