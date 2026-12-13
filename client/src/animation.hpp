// What a sprite sheet holds, and which of its frames a combatant shows.
//
// assets/sprites.txt describes each sheet: a `[player]` section for the
// first outfit, `[player kit=N]` for the others (with `[rival ...]` and
// `[player_blade ...]` beside each), `[player N]` for one seat's own art, and
// a section named after any monster kind. A section lists its animations by name; the game asks for
// names, and a sheet that lacks one falls back to a related one, so art can
// arrive an animation at a time. See assets/sprites.txt for the format.
//
// A pose is a pure function of the game state and the tick (and, for a body
// on the ground, how long ago it fell, which only the client knows), so a
// replay or a rollback redraws exactly what was shown and the client keeps no
// animation state of its own. Animations of something with frame data (a swing, a
// monster's ability, a dash) follow that frame data rather
// than a clock: each phase's frames stretch over that phase's ticks, so the
// frame that shows a blow is the frame the blow can land, whatever the
// ruleset's timing.
//
// Nothing here touches raylib, so it is tested without a window.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "kv_file.hpp"

namespace keyumi::client {

struct AnimSpec {
    std::string name;
    int row = 0;      // first row of this animation in the sheet
    int frames = 1;   // columns, left to right
    float fps = 8.0f; // for animations that loop on a clock
    bool loop = true;
    // Frames given to the startup, active, and recovery phases of an
    // animation that follows frame data. All zero spreads the frames evenly
    // over the whole duration instead.
    int phases[3] = {0, 0, 0};
    // Directions this animation stores, fewer than the sheet's for one in
    // which nothing aims; 0 for the sheet's own.
    int facings = 0;
    // World units the body covers for each frame, which then picks the frame
    // instead of the clock so feet keep pace with the ground; 0 for none.
    float stride = 0.0f;
};

struct SpriteSpec {
    std::string name;
    std::string sheet;  // relative to the assets directory
    int frame_width = 64;
    int frame_height = 64;
    float size = 1.8f;  // world units one frame's width spans
    // Where the body's center sits in a frame, as fractions of its width and
    // height from the top left. Side-view art usually wants it low.
    float anchor_x = 0.5f;
    float anchor_y = 0.5f;
    // 1, 2, 4, or 8 directions, starting east and turning counter-clockwise.
    // With `mirror`, directions that face left are the right-facing rows
    // flipped, and the sheet leaves them out.
    int facings = 8;
    bool mirror = false;
    // Multiply by the seat or monster color, for art drawn in light neutrals.
    bool tint = false;
    // A second sheet in the same layout, drawn over the first and never
    // tinted: the parts that keep their own colors whatever the seat (skin,
    // wood, steel, outlines). Empty for none.
    std::string detail;
    // A third in the same layout, the arrow on an archer's string, drawn over
    // both only while there is an arrow to shoot. Empty for none.
    std::string nocked;
    std::vector<AnimSpec> anims;

    [[nodiscard]] const AnimSpec* find(std::string_view anim) const;
    // Sheet rows an animation spans with the sheet's own facings: one per
    // stored facing.
    [[nodiscard]] int rows_per_anim() const;
    // The rows `anim` spans, which is fewer when it stores fewer facings.
    [[nodiscard]] int rows_for(const AnimSpec& anim) const;
    // The smallest sheet, in pixels, that holds every animation.
    [[nodiscard]] int needed_width() const;
    [[nodiscard]] int needed_height() const;
};

struct SpriteManifest {
    std::vector<SpriteSpec> sprites;
    float pickup_size = 1.0f;
    float floor_tile = 2.0f;
    float wall_tile = 1.0f;
    // Sample textures without smoothing, for pixel art scaled up.
    bool nearest = false;

    [[nodiscard]] const SpriteSpec* find(std::string_view name) const;
    // The sheet a seat's archer is drawn from: its own `[player N]` when there
    // is one, else the outfit `kit`'s (`[player]` for the first, `[player
    // kit=N]` for the rest), as a rival in it or with no bow when asked, else
    // the plain archer in it, else the first outfit.
    [[nodiscard]] const SpriteSpec* player(int seat, int kit, bool rival = false, bool blade = false) const;
    // The same for the outfit the seat wears by default (default_look).
    [[nodiscard]] const SpriteSpec* player(int seat) const;
};

// Fills `manifest` from the parsed file, noting anything it had to ignore.
void parse_sprite_manifest(const std::vector<KvSection>& sections, SpriteManifest& manifest,
                           std::vector<std::string>& warnings);

struct FacingCell {
    int row = 0;        // offset within an animation's rows
    bool flip = false;  // draw mirrored left to right
};

// The stored direction nearest `angle`, and whether to mirror it.
[[nodiscard]] FacingCell facing_cell(const SpriteSpec& sprite, angle_t angle);
// The same within `anim`, which may store fewer directions than the sheet.
// It mirrors exactly when the sheet's own facings would, so an animation of
// one row turns with the rest of the sheet.
[[nodiscard]] FacingCell facing_cell(const SpriteSpec& sprite, const AnimSpec& anim, angle_t angle);
// The direction each stored row faces, for labels and previews.
[[nodiscard]] angle_t facing_angle(const SpriteSpec& sprite, int stored_row);

// What to draw: an animation, a frame of it, and a facing. `anim` is null
// when the sheet has nothing for the state, which means drawing the
// primitive instead.
struct Pose {
    const AnimSpec* anim = nullptr;
    int frame = 0;
    angle_t facing = 0;
    // The name the game asked for, which differs from anim->name when it
    // fell back to a related animation.
    std::string_view wanted;
};

// The frame of a looping animation at `tick`.
[[nodiscard]] int clock_frame(const AnimSpec& anim, std::uint32_t tick);
// The frame `elapsed` ticks into phase `phase` (0 startup, 1 active, 2
// recovery) of a sequence whose phases last `lengths` ticks.
[[nodiscard]] int phased_frame(const AnimSpec& anim, const std::int32_t (&lengths)[3], int phase, int elapsed);
// The frame `elapsed` ticks into something lasting `duration` ticks.
[[nodiscard]] int progress_frame(const AnimSpec& anim, int elapsed, int duration);
// The frame of an animation with a stride, `distance` world units along the
// way the figure faces; negative distances run it backward.
[[nodiscard]] int stride_frame(const AnimSpec& anim, fx distance);

// How long a fallen player's body takes to come to rest, in ticks.
inline constexpr int kPlayerFallTicks = kTickRate / 2;

// `tick` is the clock loops run on; a caller adds a different offset for each
// figure so that a crowd does not breathe in step. `dead_ticks` is how long
// ago a fallen player fell, or -1 when nobody saw it, which rests on the last
// frame.
[[nodiscard]] Pose player_pose(const SpriteSpec& sprite, const PlayerState& player, const PlayerRules& rules,
                               const World& world, std::uint32_t tick, int dead_ticks = -1);
[[nodiscard]] Pose monster_pose(const SpriteSpec& sprite, const Monster& monster, const GameConfig& config,
                                const World& world, std::uint32_t tick);
// A monster's body after it falls, `elapsed` of `duration` ticks through its
// dead animation (or hurt, or idle, without one). The game keeps no corpses;
// the client draws one from the death effect.
[[nodiscard]] Pose monster_dead_pose(const SpriteSpec& sprite, int elapsed, int duration);

// The states a player or monster can ask a sheet for, in the order the
// sprite viewer lists them, with the names each one falls back to.
struct WantedAnim {
    std::string name;
    std::vector<std::string> fallbacks;
    // How many of the name and its fallbacks, from the front, follow frame
    // data. A swing that falls back to idle plays idle on its clock.
    int timed = 0;
};
[[nodiscard]] std::vector<WantedAnim> player_anims();
[[nodiscard]] std::vector<WantedAnim> monster_anims(const MonsterRules& kind, const GameConfig& config);
// The first of `wanted` and its fallbacks that `sprite` has, and whether
// that one follows frame data.
[[nodiscard]] const AnimSpec* resolve(const SpriteSpec& sprite, const WantedAnim& wanted, bool* timed = nullptr);

}  // namespace keyumi::client
