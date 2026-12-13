#pragma once

#include <functional>
#include <string>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "palette.hpp"
#include "view.hpp"

namespace keyumi::client {

class SpriteSet;
class Vfx;
struct Theme;

// Everything the renderer draws besides the simulation state itself. Any
// pointer may be null, in which case that layer falls back or is skipped.
struct RenderContext {
    const SpriteSet* sprites = nullptr;
    const Vfx* vfx = nullptr;
    // 0 to 1, how strongly each seat flashes white from a hit it just took.
    float flash[kMaxPlayers] = {};
    // The level's palette and tiles; null draws the standard look.
    const Theme* theme = nullptr;
    // Seats wearing the leader's crown, a bit each: the team ahead on rounds.
    std::uint32_t crowned = 0;
    // How seats are told apart in what is drawn, made from its own rules;
    // null draws in the session's (see palette.hpp).
    const Presentation* presentation = nullptr;
};

// How a link to another machine stands, for the bars beside a seat or a
// lobby member: nothing to show (a seat played here), not measured yet, gone
// quiet, or bars by its round trip.
enum class Signal : std::uint8_t { None, Measuring, Lost, Poor, Fair, Good };
inline Signal signal_for_round_trip(double milliseconds) {
    if (milliseconds < 0.0) return Signal::Measuring;
    return milliseconds <= 90.0 ? Signal::Good : milliseconds <= 180.0 ? Signal::Fair : Signal::Poor;
}

struct HudInfo {
    std::string seat_labels[kMaxPlayers];
    // Online, each seat's link to whoever plays it.
    Signal signal[kMaxPlayers] = {};
    // Controls for human seats; empty for bots, which have none to show.
    std::string controls[kMaxPlayers];
    std::string status;
    std::string banner;      // large centered text, e.g. a countdown
    std::string subbanner;   // smaller line under the banner
    // A count-in under the banner: the number, and how far through its
    // second it is (0 to 1), which it pops in and settles over.
    int count = 0;
    float count_progress = 0.0f;
    // Rounds won, by team. In a free-for-all a team is a seat.
    int team_wins[kMaxPlayers] = {};
    int rounds_to_win = 0;   // zero hides the round pips
    float volume = -1.0f;    // negative hides the volume readout
    bool paused = false;
    // A round or the match is decided: its banner sits on a band dark enough
    // to read over the arena.
    bool settled = false;
    bool debug = false;
    float simulation_ms = 0.0f;
    // A status line over the key hints, and hints that replace the usual
    // ones, for screens such as replay playback.
    std::string footer;
    std::string hints;
    // A warning that stands out, such as a poor connection; empty for none.
    std::string alert;
    // Seconds before a rematch starts from the results, or 0.
    int starting_in = 0;
    // A run against the clock: its time so far, counting up, which takes the
    // clock's place (the time left goes small under it); -1 for none.
    int run_ticks = -1;
    // The last split's gain or loss on the best run's, while it shows: from
    // 1, just made, down to 0.
    std::string split;
    bool split_ahead = false;
    float split_shown = 0.0f;
    // As in RenderContext: the seats as the rules the HUD reads tell them apart.
    const Presentation* presentation = nullptr;
};

// The state to draw `alpha` of the way from one tick to the next, so motion
// is smooth on a display faster than the tick rate. Only positions move, and
// only those of things alive on both ticks of one round that did not jump
// further than they could travel; everything else is the later tick's.
GameState between_ticks(const GameState& previous, const GameState& current, float alpha);

// A seat's own shape, `size` pixels across, so seats differ by more than
// colour: a circle, a square, a triangle, a diamond, a star, a cross, an
// upturned triangle, and a hexagon.
void draw_seat_mark(Vector2 center, float size, int seat, Color color);

// Three bars for a link's quality, about 14 by 12 pixels with their bottom
// left corner at `at`.
void draw_signal(Vector2 at, Signal signal);

void draw_arena(const World& world, const View& view, const RenderContext& context);
// An archer in `look`, standing and facing right, centred on `center` at
// `pixels_per_unit`, for the pickers on the join screen and in the lobby;
// false without the outfit's art.
bool draw_look_preview(const SpriteSet& sprites, const PlayerLook& look, int seat, Vector2 center,
                       float pixels_per_unit);
// A square of `look`'s cloak colour, outlined so it reads on any panel.
void draw_look_swatch(const PlayerLook& look, Rectangle box);

// A small picture of a level inside `box`, for choosing between modes: the
// arena, its walls and ledges, where each seat starts, which edges wrap, and
// which way gravity pulls players.
// In `theme`'s colours when there is one: its back, blocks with a lit top,
// and ledges.
void draw_arena_thumbnail(const GameState& state, const Rectangle& box, const Theme* theme = nullptr);
void draw_match(const GameState& state, const GameConfig& config, const View& view, const RenderContext& context,
                bool debug);

// How the scene sits on the screen beyond its fit: shaken by whole art
// pixels, and closing in on a point for the final blow.
struct Framing {
    Vector2 shake{0.0f, 0.0f};  // art pixels, along the screen's axes
    float close = 0.0f;         // 0 to 1, how far into the close-up
    Vec2 focus;                 // the world point it closes in on
};

// The arena and everything in it, on the art's own grid: drawn into a
// texture at an art pixel to a pixel, then laid on the screen at the whole
// multiple `view` was fitted to, so every art pixel is the same square of
// display pixels however things move. The debug outlines, callouts, and
// health bars go over it afterwards at the screen's resolution. `faint`,
// when given, draws something laid behind the living at a third (the
// trials ghost). Returns where the world landed on the screen, for drawing
// over it; a window too small for the art at its own size gets the scene
// straight, at `view`.
View draw_scene(const GameState& state, const GameConfig& config, const View& view, const RenderContext& context,
                bool debug, const Framing& framing = {}, const std::function<void(const View&)>& faint = {});
// Frees the textures the scene is drawn through; before the window closes.
void release_scene();
void draw_hud(const GameState& state, const GameConfig& config, const View& view, const HudInfo& info);
// How far the HUD reaches into the window from its top and its bottom edge,
// in window units, so the arena can be fitted between them and nothing of it
// hides under the HUD: the seat panels and the clock (with `run_clock`, a
// run's, which carries the time left under it), in PvM the stage lines, the
// way gravity pulls when the level can turn it; and along the bottom the key
// hints, a status line over them (`footer`), and a replay's `timeline`.
View::Bands hud_bands(const GameConfig& config, bool run_clock, bool footer, bool timeline);

// One combatant, drawn exactly as a match draws it (overlays included), for
// previews such as the sprite viewer.
void draw_player_preview(const PlayerState& player, const GameConfig& config, const View& view, int seat,
                         const RenderContext& context, std::uint32_t tick, bool debug);
void draw_monster_preview(const Monster& monster, const GameConfig& config, const View& view,
                          const RenderContext& context, std::uint32_t tick, bool debug);

// What each monster's scripted brain is thinking: its target, the range it
// is trying to hold, the heading it wants, and why each of its abilities was
// or was not picked. Drawn over the match on a hotkey, for tuning.
void draw_brain_overlay(const GameState& state, const GameConfig& config, const View& view);

// True when some team in the match has more than one player, which is when
// the HUD and banners talk about teams rather than players.
[[nodiscard]] bool has_teams(const GameConfig& config);

}  // namespace keyumi::client
