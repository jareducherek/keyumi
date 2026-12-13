// Particles, screen shake, and hit flashes, driven by the simulation's
// effect events.
//
// Everything here is presentation only and uses floats freely: nothing feeds
// back into the simulation, so none of it has to be deterministic. Particles
// live in world units so they can be drawn through the seam the same way
// everything else is.

#pragma once

#include <cstdint>
#include <vector>

#include "assets.hpp"
#include "keyumi/world.hpp"
#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "raylib.h"
#include "view.hpp"

namespace keyumi::client {

class SpriteSet;

class Vfx {
public:
    // Looks up the effect strips in sprites/fx. Without them, effects are
    // drawn from shapes alone.
    // `sprites`, when given, pictures what an opened chest held.
    void load(Assets& assets, const SpriteSet* sprites = nullptr);
    // `state`, the match as it stands after the event, says which kind a
    // monster that fell was; without it its body is not left behind.
    void on_event(const FxEvent& event, const GameConfig& config, const GameState* state = nullptr);
    // While the match is `held` for a hit, everything waits but the white
    // flash and the hold itself, so the freeze reads as a blow rather than
    // as the game stalling.
    void update(float seconds, bool held = false);
    // Floating numbers for damage dealt, and a mark where a parry lands.
    void set_callouts(bool damage_numbers, bool parry_marks) {
        damage_numbers_ = damage_numbers;
        parry_marks_ = parry_marks;
    }
    // Comfort: screen shake, the pause a hit holds the match for, and the
    // white flash on a player who is hit, each of which can be turned off.
    void set_comfort(bool shake, bool hit_pauses, bool hit_flashes) {
        shake_on_ = shake;
        hit_pauses_ = hit_pauses;
        hit_flashes_ = hit_flashes;
    }
    void clear();

    // How far the scene is shaken this frame, in art pixels along the
    // screen's axes; the renderer moves it by whole ones.
    [[nodiscard]] Vector2 shake() const { return shake_offset_; }
    // 0 to 1, how strongly `seat` should flash white.
    [[nodiscard]] float flash(int seat) const { return flash_[seat % kMaxPlayers]; }
    // 0 to 1, how flattened `seat` is from landing.
    [[nodiscard]] float squash(int seat) const { return squash_[seat % kMaxPlayers]; }
    // The same for the monster in `slot`: a flash from a hit it lived
    // through, and a squash from landing, negative for the stretch of a jump.
    [[nodiscard]] float monster_flash(int slot) const { return slot < 0 ? 0.0f : monster_flash_[slot % kMaxMonsters]; }
    [[nodiscard]] float monster_squash(int slot) const { return slot < 0 ? 0.0f : monster_squash_[slot % kMaxMonsters]; }

    // A fallen monster's body, thrown along the blow that felled it and
    // fading as its dead animation plays out.
    struct Corpse {
        int kind = 0;
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        angle_t facing = 0;
        float age = 0.0f;
        float life = 0.8f;
        int id = -1;  // combatant id it had, until the blow that felled it arrives
        float feet = 0.0f;  // how far below its centre it stands, in world units
    };
    [[nodiscard]] const std::vector<Corpse>& corpses() const { return corpses_; }
    // How far a fallen player's body has been knocked from where they fell,
    // in world units, and the way the arrow that killed them points, if one
    // did.
    [[nodiscard]] Vector2 knock(int seat) const { return bodies_[seat % kMaxPlayers].offset; }
    [[nodiscard]] bool arrow_in(int seat, float& radians) const {
        const Body& body = bodies_[seat % kMaxPlayers];
        radians = body.arrow_angle;
        return body.arrow;
    }
    // Seconds since `seat` fell, or -1 for a body nobody saw fall (after a
    // seek, say), which the art draws already at rest.
    [[nodiscard]] float fallen_for(int seat) const { return bodies_[seat % kMaxPlayers].age; }
    // Seconds the match should hold still after a hit lands on a player.
    // Holding delays ticks without changing them, so only a client whose
    // match nobody else shares may honour it.
    [[nodiscard]] float hitstop() const { return hitstop_; }

    // Ground layer (scorch marks, dust) and air layer (sparks, rings), in
    // art pixels: drawn into the scene's texture, or blocks of them at a
    // larger scale. With `within`, a screen rectangle, only what could show
    // inside it is drawn: a copy across a wrapping edge mostly shows nothing.
    void draw(const View& view, bool above, const Rectangle* within = nullptr) const;
    // The callouts, damage numbers and words, drawn over the scene at the
    // screen's resolution, in the pixel font at a whole multiple of its size.
    void draw_text(const View& view) const;

private:
    // An event where it happened, as each kind of effect reads it.
    struct Spot {
        float x = 0.0f;
        float y = 0.0f;
        float direction = 0.0f;  // radians
        float amount = 0.0f;
        Color seat{};            // the colour of whoever it happened to
        int monster_slot = -1;   // the monster it happened to, or -1
    };
    void arrow_event(const FxEvent&, const Spot&, const GameConfig&);
    void blade_event(const FxEvent&, const Spot&, const GameConfig&);
    void body_event(const FxEvent&, const Spot&, const GameConfig&);
    void death_event(const FxEvent&, const Spot&, const GameConfig&, const GameState*);
    void item_event(const FxEvent&, const Spot&, const GameConfig&, const GameState*);
    void monster_event(const FxEvent&, const Spot&, const GameConfig&);
    void world_event(const FxEvent&, const Spot&, const GameConfig&);
    enum class Shape : std::uint8_t { Dot, Spark, Ring, Decal, Anim, Callout, Icon };

    // A strip of square frames, played once over a particle's life.
    struct Strip {
        const Texture2D* texture = nullptr;
        int frames = 1;
    };
    enum Effect : std::uint8_t { kHit, kPuff, kSpawn, kSparkle, kDust, kChest, kEffectCount };

    struct Particle {
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float life = 0.0f;
        float max_life = 1.0f;
        float size = 0.1f;      // world units
        float end_size = 0.0f;  // for rings: the radius it grows to
        float drag = 0.0f;      // fraction of speed lost per second
        float gravity = 0.0f;   // world units per second squared, pulling down the screen
        Color color = WHITE;
        Shape shape = Shape::Dot;
        bool above = true;
        std::uint8_t effect = 0;  // for Anim, and the icon for Icon
        float rotation = 0.0f;    // for Anim, screen degrees
        int number = 0;           // for Callout: damage, or 0 for "PARRY"
    };

    void burst(float x, float y, int count, float direction, float spread, float speed_min, float speed_max,
               float life, float size, Color color, Shape shape, float drag = 3.0f, float gravity = 0.0f);
    // How a monster of this kind comes apart, beyond the puff every one gets.
    void monster_falls(const MonsterRules& kind, float x, float y);
    void ring(float x, float y, float from, float to, float life, Color color, bool above = true);
    // Plays an effect strip at its own size, a pixel of it to an art pixel;
    // false without one.
    bool play(Effect effect, float x, float y, float life, bool above = true, float rotation = 0.0f);
    void callout(float x, float y, int number, Color color);
    // A chest's contents shown over whoever opened it; false without the art.
    bool show_icon(float x, float y, int kind);
    // Shakes the scene: `pixels` is how hard, about the old screen pixels at
    // three times the art's scale, and `direction` (world radians) the way
    // the blow went, which the shake mostly follows; none shakes every way.
    void kick(float pixels, float direction = kNoDirection);
    void hold(float seconds);
    float random(float lo, float hi);
    // Where a body falling at `x` from `feet` comes to rest: the highest top
    // of a block or a ledge under it, or the arena's floor; far below when
    // nothing is there or the level is not known.
    [[nodiscard]] float floor_under(float x, float feet) const;
    // True when the point is inside a block of the level as it is known.
    [[nodiscard]] bool in_block(float x, float y) const;
    // A player's fall, once the blow that caused it says which way it went.
    void burst_death(float x, float y, float direction, Color victim, Color killer);

    static constexpr float kNoDirection = 1000.0f;

    std::vector<Particle> particles_;
    // Trauma, 0 to 1, of which the shake is the square: a light knock barely
    // moves the scene and a heavy one throws it. It follows smooth noise
    // sampled at a fixed rate, so it moves the same on every display.
    float trauma_ = 0.0f;
    Vector2 shake_axis_{1.0f, 0.0f};
    float shake_bias_ = 0.0f;  // 0 every way, toward 1 along the axis
    float noise_clock_ = 0.0f;
    Vector2 noise_from_{0.0f, 0.0f};
    Vector2 noise_to_{0.0f, 0.0f};
    float hitstop_ = 0.0f;
    Vector2 shake_offset_{0.0f, 0.0f};
    // A player who fell this frame, waiting for the blow's direction.
    struct Fall {
        int seat = -1;
        float x = 0.0f;
        float y = 0.0f;
        float direction = kNoDirection;  // from the killer, when the state says where they were
        Color killer = WHITE;
    };
    std::vector<Fall> falls_;
    float flash_[kMaxPlayers] = {};
    float squash_[kMaxPlayers] = {};
    float monster_flash_[kMaxMonsters] = {};
    float monster_squash_[kMaxMonsters] = {};
    std::vector<Corpse> corpses_;
    // A fallen player's body: knocked along the blow that felled it, and
    // carrying the arrow that did, if one did.
    struct Body {
        Vector2 offset{0.0f, 0.0f};
        Vector2 velocity{0.0f, 0.0f};
        bool fresh = false;  // fell this frame; the blow's direction comes next
        bool arrow = false;
        float arrow_angle = 0.0f;
        float age = -1.0f;  // seconds since it fell, -1 when unseen
    };
    Body bodies_[kMaxPlayers] = {};
    void knock_body(int seat, float direction, bool arrow);
    std::uint32_t seed_ = 0x9e3779b9u;
    Strip strips_[kEffectCount];
    const SpriteSet* sprites_ = nullptr;
    // The level as the last event left it, for bodies to come to rest on.
    World world_{};
    bool world_known_ = false;
    bool damage_numbers_ = true;
    bool parry_marks_ = true;
    bool shake_on_ = true;
    bool hit_pauses_ = true;
    bool hit_flashes_ = true;
};

// Free functions so the renderer can draw a layer through a shifted view.
void draw_vfx_below(const Vfx& vfx, const View& view, const Rectangle* within = nullptr);
void draw_vfx_above(const Vfx& vfx, const View& view, const Rectangle* within = nullptr);

// ---- Shapes on the art grid -------------------------------------------------
//
// For effects and overlays drawn into the scene's texture, where a pixel is
// an art pixel: squares, lines, and circles one pixel wide, with no
// smoothing, so they sit with the sprites around them. `unit` is the screen
// pixels to an art pixel (1 in the scene's texture), and every position
// lands on a whole one.

// A square `size` art pixels across, centred on `at`.
void pixel_dot(Vector2 at, int size, Color color, float unit = 1.0f);
void pixel_line(Vector2 from, Vector2 to, Color color, float unit = 1.0f);
// A ring one art pixel wide, `radius` screen pixels out.
void pixel_circle(Vector2 center, float radius, Color color, float unit = 1.0f);
void pixel_disc(Vector2 center, float radius, Color color, float unit = 1.0f);
// The part of a ring from `from` to `to` degrees counter-clockwise from +x,
// as world angles run, between radii `inner` and `outer`.
void pixel_arc(Vector2 center, float inner, float outer, float from, float to, Color color, float unit = 1.0f);
// `color` in four steps as something fades from `t` 1 to 0: a light flash,
// itself, darker, then faint, rather than a smooth fade.
Color ramp(Color color, float t);

}  // namespace keyumi::client
