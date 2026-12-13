// What each seat looks like: which outfit its archer wears and the colour of
// its cloak. Purely presentation: the simulation, replays, and the network's
// checksums never see it, so a player may change it whenever they like, and
// two machines may even disagree about it without the match noticing.
//
// The art for each outfit is its own sheet in assets/sprites.txt, [player]
// for the first and [player kit=N] for the rest; the cloak colours are a
// table in palette.hpp. Rivals, the bots that play with a player's moves in
// the quest, wear looks of their own (see rival_look).

#pragma once

#include <array>
#include <string>

#include "keyumi/config.hpp"

namespace keyumi::client {

struct PlayerLook {
    int kit = 0;  // which outfit, 0 to kKitCount - 1
    int hue = 0;  // which cloak colour, 0 to kHueCount - 1
    bool operator==(const PlayerLook&) const = default;
};

// Outfits a player can pick, and cloak colours.
inline constexpr int kKitCount = 5;
inline constexpr int kHueCount = 12;

// A seat nobody has chosen for: each seat a different outfit and a colour
// far from the others', so even eight players at a glance, and players who
// cannot tell some colours apart, see eight different archers.
PlayerLook default_look(int seat);

// The look a rival seat wears: rival `index` counts rivals from 0.
PlayerLook rival_look(int index);

// Every seat in its own look, as a match nobody chose for wears them.
std::array<PlayerLook, kMaxPlayers> default_looks();

// Names for the pickers.
std::string kit_name(int kit);
std::string hue_name(int hue);

}  // namespace keyumi::client
