// Colors shared by the renderer, the HUD, and the particle effects, so a seat
// or a monster reads as the same thing everywhere it appears.

#pragma once

#include <array>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "looks.hpp"
#include "raylib.h"

namespace keyumi::client {

// Cloak colours a seat can wear, in two tiers: six light (sky, marigold,
// rose, pearl, frost, lilac) and six deep (cobalt, ember, crimson, lagoon,
// violet, jade). They are clean and bright where the monsters are earthy or
// dark, and the default looks (looks.cpp) pick eight that stay apart for
// deuteranopia and protanopia too, alternating light and deep seat by seat.
inline constexpr Color kHueColors[kHueCount] = {
    Color{100, 184, 250, 255},  // sky
    Color{255, 196, 36, 255},   // marigold
    Color{246, 132, 182, 255},  // rose
    Color{236, 236, 226, 255},  // pearl
    Color{120, 246, 232, 255},  // frost
    Color{198, 160, 255, 255},  // lilac
    Color{44, 100, 220, 255},   // cobalt
    Color{222, 114, 12, 255},   // ember
    Color{198, 34, 80, 255},    // crimson
    Color{20, 138, 150, 255},   // lagoon
    Color{100, 24, 170, 255},   // violet
    Color{56, 206, 128, 255},   // jade
};

// Monster kinds, by index into GameConfig::monster_kinds. Earthy and muted so
// a monster never looks like a player.
inline constexpr Color kMonsterColors[] = {
    Color{150, 190, 90, 255},   // moss
    Color{200, 140, 80, 255},   // rust
    Color{150, 110, 170, 255},  // dusk
    Color{180, 80, 80, 255},    // blood
    Color{120, 140, 160, 255},  // slate
    Color{190, 170, 110, 255},  // bone
};
inline constexpr int kMonsterColorCount = static_cast<int>(sizeof(kMonsterColors) / sizeof(kMonsterColors[0]));

// The same twelve for the safe palette setting: each moved within its hue and
// tier until every pair stays apart for deuteranopia and protanopia as well as
// for everyone else (the default eight by more again), at some cost to how
// close each stays to its name: sky and lilac, or pearl and frost, which the
// usual twelve leave close for some eyes, come well apart.
inline constexpr Color kSafeHueColors[kHueCount] = {
    Color{137, 198, 255, 255},  // sky
    Color{255, 214, 0, 255},    // marigold
    Color{255, 121, 141, 255},  // rose
    Color{237, 255, 230, 255},  // pearl
    Color{108, 255, 255, 255},  // frost
    Color{146, 141, 255, 255},  // lilac
    Color{94, 100, 213, 255},   // cobalt
    Color{166, 88, 0, 255},     // ember
    Color{159, 23, 71, 255},    // crimson
    Color{0, 153, 113, 255},    // lagoon
    Color{25, 0, 153, 255},     // violet
    Color{115, 218, 187, 255},  // jade
};

// How seats are told apart in what is being drawn: what each seat wears,
// which seats are rivals, and the player's settings for the safe palette and
// a shape for each seat drawn beside its colour (see draw_seat_mark), which
// also shows over every head in a match of three or more however that is set.
// Each thing drawn has its own, made from its own rules: a replay's from the
// replay, the showcase's from the mission it plays, a match's from the match.
struct Presentation {
    std::array<PlayerLook, kMaxPlayers> looks = default_looks();
    // The first rival seat of the rules drawn, or kMaxPlayers for none. A
    // rival wears a look of its own (rival_look) in a shadowy version of its
    // colour, never a seat's.
    int rival_from = kMaxPlayers;
    bool safe_colors = false;
    bool seat_marks = false;

    // `config`'s rivals, wearing `looks`, in the palette and shapes of `settings_from`.
    static Presentation of(const GameConfig& config, const std::array<PlayerLook, kMaxPlayers>& looks,
                           const Presentation& settings_from) {
        Presentation shown = settings_from;
        shown.looks = looks;
        shown.rival_from = config.rivals() > 0 ? config.party_size() : kMaxPlayers;
        return shown;
    }
};

namespace detail {
// The session's own, and the one installed by a drawing in progress.
inline Presentation session_presentation{};
inline const Presentation* drawn_presentation = nullptr;
}  // namespace detail

// The presentation colours and looks are read in: the one installed for what
// is being drawn (PresentationScope), or the session's between drawings.
inline const Presentation& presentation() {
    return detail::drawn_presentation != nullptr ? *detail::drawn_presentation : detail::session_presentation;
}
// The session's: the menu's mode and the match in play, in the player's settings.
inline void set_session_presentation(const Presentation& shown) { detail::session_presentation = shown; }
inline const Presentation& session_presentation() { return detail::session_presentation; }

// Installs `shown` for as long as it lives, if it is not null: a drawing of
// something with its own rules, or the effects of its events.
class PresentationScope {
public:
    explicit PresentationScope(const Presentation* shown) : previous_(detail::drawn_presentation) {
        if (shown != nullptr) detail::drawn_presentation = shown;
    }
    ~PresentationScope() { detail::drawn_presentation = previous_; }
    PresentationScope(const PresentationScope&) = delete;
    PresentationScope& operator=(const PresentationScope&) = delete;

private:
    const Presentation* previous_;
};

inline int seat_index(int seat) { return ((seat % kMaxPlayers) + kMaxPlayers) % kMaxPlayers; }

inline bool is_rival_seat(int seat) { return seat_index(seat) >= presentation().rival_from; }

// What the archer in `seat` wears: its look, or a rival's.
inline PlayerLook seat_look(int seat) {
    const Presentation& shown = presentation();
    const int index = seat_index(seat);
    if (index >= shown.rival_from) return rival_look(index - shown.rival_from);
    return shown.looks[static_cast<std::size_t>(index)];
}

inline Color hue_color(int hue) {
    const int index = ((hue % kHueCount) + kHueCount) % kHueCount;
    return presentation().safe_colors ? kSafeHueColors[index] : kHueColors[index];
}

// A rival's version of a hue: most of the way to a cold dusk, so it reads as
// a shadow of an archer, never as a seat, and the mask over its face does the rest.
inline Color rival_color(int hue) {
    const Color base = hue_color(hue);
    const auto shade = [](unsigned char channel, int dusk) {
        return static_cast<unsigned char>((static_cast<int>(channel) * 3 + dusk * 4) / 7);
    };
    return Color{shade(base.r, 60), shade(base.g, 52), shade(base.b, 90), 255};
}

inline Color seat_color(int seat) {
    const PlayerLook look = seat_look(seat);
    return is_rival_seat(seat) ? rival_color(look.hue) : hue_color(look.hue);
}

// `color` lightened as far as it needs to read as text on the dark panels:
// a deep hue (violet, cobalt, crimson) keeps its hue and gains light, and a
// light one is left as it is.
inline Color legible(Color color) {
    constexpr float kLeast = 168.0f;  // the least brightness text is drawn at
    const float bright = 0.299f * static_cast<float>(color.r) + 0.587f * static_cast<float>(color.g) +
                         0.114f * static_cast<float>(color.b);
    if (bright >= kLeast) return color;
    const float amount = (kLeast - bright) / (255.0f - bright);
    const auto lift = [amount](unsigned char channel) {
        return static_cast<unsigned char>(static_cast<float>(channel) + (255.0f - static_cast<float>(channel)) * amount);
    };
    return Color{lift(color.r), lift(color.g), lift(color.b), color.a};
}

inline Color monster_color(int kind) { return kMonsterColors[((kind % kMonsterColorCount) + kMonsterColorCount) % kMonsterColorCount]; }

// The color of any combatant id: a player's seat color, or its kind's color
// for a monster slot. A freed monster slot keeps the kind it last held.
inline Color combatant_color(const GameState& state, int id) {
    if (id < kMaxPlayers) return seat_color(id);
    const int slot = id - kMonsterIdBase;
    if (slot < 0 || slot >= kMaxMonsters) return monster_color(0);
    return monster_color(state.monsters[slot].kind);
}

// Without the state, a monster's color is a generic one.
inline Color combatant_color(int id) { return id < kMaxPlayers ? seat_color(id) : Color{170, 120, 90, 255}; }

}  // namespace keyumi::client
