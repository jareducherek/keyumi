// The sprite viewer: every sheet in assets/sprites.txt, every animation the
// game can ask it for, and every facing, playing side by side.
//
// Each preview is a combatant put into the state that animation stands for
// (mid-swing, winding up an ability, falling) and drawn by the same functions
// a match uses, attack overlays included, so what it shows is what the game
// will show. Timed animations run through their real frame data: a claw's
// windup lasts as long as the bestiary says it does.
//
// The list marks animations a sheet lacks and what the game falls back to,
// and the panel lists every problem with the files. Saving a sheet or
// sprites.txt shows up at once, like everywhere else in the client.
//
//   Up/Down   sprite              Left/Right  animation
//   Q/E       turn                R           spin through the facings
//   Space     pause               [ ]         one tick back or forward
//   , .       slower, faster      + - 0       zoom, and reset it
//   H         hitbox and anchor   B           background
//   T         tint color          Esc         leave
//
// Each outfit is listed with its rival and its bow-less sheet, drawn as a seat
// wearing it would be.

#pragma once

#include <string>
#include <vector>

#include "animation.hpp"
#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "renderer.hpp"
#include "sprites.hpp"

namespace keyumi::client {

class SpriteViewer {
public:
    // `bestiary` supplies the player rules, the monster kinds, and their
    // abilities' frame data.
    void open(const GameConfig& bestiary);

    // Reads the viewer's keys and advances its clock. False when Escape
    // asks to leave.
    bool update(float seconds, const SpriteSet& sprites);
    void draw(const SpriteSet& sprites) const;

    // For unattended screenshots: pick a sprite and animation by name, from
    // the next update on.
    void select(const std::string& sprite, const std::string& anim);

private:
    struct Actor {
        std::string label;
        bool player = true;
        int seat = 0;
        int kind = -1;        // monster kind index; -1 for a sheet that matches no kind
        bool orphan = false;  // a section named after no player seat or monster kind
        // For an outfit's sections: which outfit, and whether it is a rival's
        // or the one with no bow. A seat's own `[player N]` has kit -1.
        int kit = -1;
        bool rival = false;
        bool blade = false;
    };

    // One preview: the combatant, and where its timeline is.
    struct Preview {
        PlayerState player;
        Monster monster;
        std::string phase;
    };

    void rebuild_actors(const SpriteSet& sprites);
    [[nodiscard]] std::vector<WantedAnim> wanted_for(const Actor& actor) const;
    [[nodiscard]] const SpriteSpec* sprite_for(const SpriteSet& sprites, const Actor& actor) const;
    [[nodiscard]] Preview preview(const Actor& actor, const WantedAnim& wanted, int tick, angle_t facing) const;
    void draw_actor(const SpriteSet& sprites, const Actor& actor, const Preview& shown, Vector2 center,
                    float pixels_per_unit, bool debug) const;
    [[nodiscard]] angle_t facing() const;
    [[nodiscard]] int tick() const { return static_cast<int>(clock_); }

    GameConfig config_;
    GameConfig blade_config_;  // the same, with no bow for anyone
    std::vector<Actor> actors_;
    std::vector<std::string> notes_;  // problems only the viewer can see
    int actor_ = 0;
    int state_ = 0;
    int facing_ = 0;  // eighths of a turn from east
    bool spin_ = false;
    bool paused_ = false;
    bool hitboxes_ = true;
    int background_ = 0;
    int tint_ = 0;
    float speed_ = 1.0f;
    float zoom_ = 1.0f;
    double clock_ = 0.0;  // ticks
    double spin_clock_ = 0.0;
    std::string pick_sprite_;
    std::string pick_anim_;
};

}  // namespace keyumi::client
