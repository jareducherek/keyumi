#include "looks.hpp"

#include <array>

namespace keyumi::client {
namespace {

// Seats in order: light and deep tiers in turn (sky, crimson, marigold,
// violet, pearl, ember, rose, cobalt), picked so that all eight stay apart
// for deuteranopia and protanopia as well as for everyone else. The two seats
// that share an outfit (0 and 5, 1 and 6, 2 and 7) are among the furthest
// apart in colour.
constexpr std::array<int, kMaxPlayers> kDefaultHues = {0, 8, 1, 10, 3, 7, 2, 6};

// A rival is masked whatever it wears; these spread a party's rivals over
// different outfits and different shadows.
constexpr std::array<int, kKitCount> kRivalKits = {0, 3, 1, 4, 2};
constexpr std::array<int, kKitCount> kRivalHues = {10, 8, 9, 6, 7};

constexpr std::array<const char*, kKitCount> kKitNames = {"hooded", "ranger", "horned", "wanderer", "plumed"};
constexpr std::array<const char*, kHueCount> kHueNames = {
    "sky", "marigold", "rose", "pearl", "frost", "lilac", "cobalt", "ember", "crimson", "lagoon", "violet", "jade",
};

int wrapped(int value, int count) { return ((value % count) + count) % count; }

}  // namespace

PlayerLook default_look(int seat) {
    const int index = wrapped(seat, kMaxPlayers);
    // Outfits go round in order, so neighbouring seats differ in shape as
    // well as colour.
    return PlayerLook{index % kKitCount, kDefaultHues[static_cast<std::size_t>(index)]};
}

std::array<PlayerLook, kMaxPlayers> default_looks() {
    std::array<PlayerLook, kMaxPlayers> looks{};
    for (int seat = 0; seat < kMaxPlayers; ++seat) looks[static_cast<std::size_t>(seat)] = default_look(seat);
    return looks;
}

PlayerLook rival_look(int index) {
    const auto slot = static_cast<std::size_t>(wrapped(index, kKitCount));
    return PlayerLook{kRivalKits[slot], kRivalHues[slot]};
}

std::string kit_name(int kit) { return kKitNames[static_cast<std::size_t>(wrapped(kit, kKitCount))]; }

std::string hue_name(int hue) { return kHueNames[static_cast<std::size_t>(wrapped(hue, kHueCount))]; }

}  // namespace keyumi::client
