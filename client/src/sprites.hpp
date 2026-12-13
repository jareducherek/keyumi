// Sprite sheets, drawn by the pose animation.hpp picks for each combatant.
//
// The sheets and their layout come from assets/sprites.txt, which `refresh`
// watches along with every sheet it names: saving either while the client is
// running shows the change on the next frame. Every draw call returns false
// when there is no usable sheet, which is the caller's cue to draw the
// primitive instead.

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "animation.hpp"
#include "assets.hpp"
#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "raylib.h"
#include "view.hpp"

namespace keyumi::client {

class SpriteSet {
public:
    // Reads assets/sprites.txt and looks up every sheet it names.
    void load(Assets& assets);
    // Reloads when sprites.txt or any texture changed on disk, or a missing
    // one appeared. True when it did.
    bool refresh(Assets& assets);

    [[nodiscard]] const SpriteManifest& manifest() const { return manifest_; }
    // Everything wrong with the files as of the last load, one line each.
    [[nodiscard]] const std::vector<std::string>& warnings() const { return warnings_; }

    // The sprite to draw for a seat or a monster kind, or null when there is
    // none or its sheet did not load. A seat wears its look's outfit, a rival
    // its own in it, and `blade` asks for the outfit with no bow.
    [[nodiscard]] const SpriteSpec* player_sprite(int seat, bool blade = false) const;
    [[nodiscard]] const SpriteSpec* monster_sprite(const MonsterRules& kind) const;

    // `squash`, 0 to 1, flattens the figure onto its feet, as after landing.
    // `dead_ticks` is how long ago a fallen player fell, -1 when unknown (see
    // player_pose).
    bool draw_player(const PlayerState& player, const PlayerRules& rules, const World& world, const View& view,
                     int seat, std::uint32_t tick, Color seat_color, float flash, float squash = 0.0f,
                     int dead_ticks = -1) const;
    // `flash`, 0 to 1, whitens it after a hit; `squash` flattens it onto its
    // feet as after landing, and below zero stretches it as in a jump.
    bool draw_monster(const Monster& monster, const GameConfig& config, const World& world, Vector2 center,
                      float pixels_per_unit, std::uint32_t tick, Color kind_color, float alpha = 1.0f,
                      float flash = 0.0f, float squash = 0.0f) const;
    // A fallen monster's body, `elapsed` of `duration` ticks into its fall.
    bool draw_corpse(const MonsterRules& kind, angle_t facing, Vector2 center, float pixels_per_unit, int elapsed,
                     int duration, Color kind_color, float alpha) const;
    // One frame of a sheet, for previews. `tint` applies only to tinted sprites;
    // `nocked` draws the arrow on the string, for a sheet that has one.
    void draw_frame(const SpriteSpec& sprite, const AnimSpec& anim, int frame, angle_t facing, Vector2 center,
                    float pixels_per_unit, Color tint, float flash = 0.0f, Vector2 stretch = {1.0f, 1.0f},
                    float alpha = 1.0f, bool nocked = false) const;

    // An arrow at 14 art pixels a unit: its shaft and fletching in a light
    // tint of `owner_color`, its head untinted so its kind always reads.
    bool draw_arrow(const Arrow& arrow, const View& view, Color owner_color) const;
    bool draw_pickup(ArrowKind kind, Vector2 center, float pixels_per_unit, float bob) const;
    // The icon for what an opened chest held, `contents` as a PickupTaken
    // event's detail gives it (an arrow kind, then a shield, a quiver, and
    // wings), `size` pixels across.
    bool draw_pickup_icon(int contents, Vector2 center, float size, float alpha = 1.0f) const;
    // Pixels across that icon, 0 when there is none.
    [[nodiscard]] int pickup_icon_pixels(int contents) const;
    // A closed chest standing on `bottom`, rocked `tilt` degrees.
    bool draw_chest(Vector2 bottom, float pixels_per_unit, float tilt) const;
    bool draw_floor(Rectangle arena, float pixels_per_unit) const;
    // The bubble around a shielded player, `diameter` pixels across.
    bool draw_shield(Vector2 center, float diameter, float alpha) const;
    bool draw_wall(Rectangle box, float pixels_per_unit) const;

private:
    [[nodiscard]] const Texture2D* sheet_of(const SpriteSpec& sprite) const;

    SpriteManifest manifest_;
    std::vector<const Texture2D*> sheets_;  // parallel to manifest_.sprites
    std::vector<const Texture2D*> details_;  // the same, null where there is none
    std::vector<const Texture2D*> nockeds_;  // the arrow on the string, the same
    std::vector<std::string> warnings_;
    std::filesystem::file_time_type manifest_time_{};
    const Texture2D* arrows_[kArrowKindCount] = {};
    const Texture2D* arrow_heads_[kArrowKindCount] = {};
    // Every kind of arrow, then a shield, a quiver, and wings.
    static constexpr int kPickupIcons = kArrowKindCount + 3;
    const Texture2D* pickups_[kPickupIcons] = {};
    const Texture2D* floor_ = nullptr;
    const Texture2D* wall_ = nullptr;
    const Texture2D* shield_ = nullptr;
    const Texture2D* chest_ = nullptr;
};

}  // namespace keyumi::client
