// The deterministic tick.
//
// simulate_tick is the single entry point that advances a match. Given the same
// state, config, and inputs it produces the same next state on every platform,
// because every operation inside is integer arithmetic over fixed.hpp.

#pragma once

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/world.hpp"

namespace keyumi {

// Advances `state` by exactly one frame. `inputs` must have kMaxPlayers
// entries; seats past GameConfig::player_count are ignored. `monster_inputs`
// has kMaxMonsters entries, one per monster slot, and carries out what each
// monster's brain decided; free slots ignore theirs. Calling this on a
// finished match is a no-op.
//
// Brains run outside the tick, on whoever hosts the match, so a trained
// policy can drive a monster as easily as a scripted behavior and the
// simulation never knows which. For local play, the three-argument overload
// asks the built-in scripted brains (brains.hpp) first.
//
// Phase order within a tick, fixed because changing it changes outcomes:
//   1. clear per-tick events, record which buttons went down this frame, and
//      carry out any world events scheduled for this tick, so the whole tick
//      plays in the changed level
//   2. advance player timers (cooldowns, ammo regen, sword phases, dash)
//   3. apply movement input and jumps, add gravity, integrate, then resolve
//      the arena edge, interior walls, and one-way platforms
//   4. monsters: carry out their brains' inputs - advance ability phases,
//      land or launch abilities, start new ones, then move by locomotion
//   5. stomps: a player coming down on a head kills it or bounces off it;
//      then separate overlapping bodies, players and monsters alike
//   6. collect, expire, and spawn pickups
//   7. start or continue player actions (swing, bow draw and release, dash)
//   8. run the stage director: spawn waves, clear stages, restore players
//   9. integrate arrows under gravity, with swept collision against interior
//      walls, players, and monsters, then arena-edge bounces and wrapping;
//      explosive arrows burst on any contact
//  10. resolve live sword arcs: deflect arrows, then hit bodies
//  11. evaluate round-end conditions
void simulate_tick(GameState& state, const GameConfig& config, const PlayerInput* inputs,
                   const MonsterInput* monster_inputs);

// Local play: the built-in scripted brains decide for every monster, then the
// tick runs. Equivalent to think_monsters followed by the four-argument form.
void simulate_tick(GameState& state, const GameConfig& config, const PlayerInput* inputs);

// Converts a per-second quantity into the amount applied in one tick.
constexpr fx per_tick(fx per_second) { return fx_div(per_second, fx_from_int(kTickRate)); }
constexpr Vec2 per_tick(const Vec2& per_second) { return {per_tick(per_second.x), per_tick(per_second.y)}; }

// ---------------------------------------------------------------------------
// Level geometry
// ---------------------------------------------------------------------------
//
// Topology and the wall and platform lists live in the World (world.hpp),
// which is part of the game state, so these queries take the level as it
// stands this tick rather than as the ruleset started it.

// Where `seat` starts: the listed spawn point if there is one, otherwise a
// place on a circle of diameter spawn_separation, evenly spaced and starting
// from the left.
Vec2 spawn_point(const GameConfig& config, int seat);

// True if a circle of `radius`, or a shape, at `position` overlaps any
// interior wall.
bool overlaps_wall(const Vec2& position, fx radius, const World& world);
bool overlaps_wall(const Vec2& position, const Shape& shape, const World& world);

// True if the straight segment between the two points, grown by `radius`,
// crosses an interior wall. Exposed for the scripted bot's line of sight.
bool wall_blocks(const Vec2& from, const Vec2& to, fx radius, const World& world);

// How far a ray from `origin` along `direction` (a unit vector) travels before
// meeting an interior wall, a solid arena edge, or a platform, capped at
// `range`. This is the exact definition of the observation's wall sensors,
// which compute the same distances in bulk and are tested against it.
fx ray_distance(const Vec2& origin, const Vec2& direction, fx range, const World& world);

// ---------------------------------------------------------------------------
// Changing the level
// ---------------------------------------------------------------------------

// Carries out one world action on `state`'s world, the way a scheduled event
// does and a lever or a zone would, and reports it as a WorldChanged effect.
// An action naming a wall or platform the world does not have does nothing.
void apply_world_event(GameState& state, const WorldEvent& event);

// Ticks from `tick` until `event` next fires, zero if it fires on `tick`
// itself, or -1 if it never fires again.
int ticks_until(const WorldEvent& event, std::uint32_t tick);

// The scheduled world event that fires soonest from `tick`, the earlier
// listed one on a tie, or -1 when none is left. `ticks` receives how soon.
int next_world_event(const GameConfig& config, std::uint32_t tick, int& ticks);

// ---------------------------------------------------------------------------
// Combatants
// ---------------------------------------------------------------------------

// The team of a combatant id: a player's team from the config, or
// kTeamMonsters for any monster.
int combatant_team(const GameConfig& config, int id);

// True if `attacker` is allowed to damage `victim` at all: never itself,
// always an opposing team, and a teammate only with friendly fire on.
bool can_hurt(const GameConfig& config, int attacker, int victim);

// True if this player can open the chest: a shield's or wings' only without
// them already, anything else only with a bow to use it.
bool can_open(const Pickup& chest, const PlayerState& player, const PlayerRules& rules);

// Arrows a seat has to its name: its quiver and, under bow_regen, its
// arrows still in the air, so a refilling quiver never makes more than
// bow_max_ammo at once.
int arrows_held(const GameState& state, const GameConfig& config, int seat);

// Monsters currently on the field.
int monsters_alive(const GameState& state);

// Monsters of `kind` on the field that the monster in slot `summoner`
// brought in: what a summon's cap counts, for the tick and the brains alike.
int summons_alive(const GameState& state, int summoner, int kind);

// True if a body of `shape` at `target` overlaps the swing arc of `rules`
// centered on `origin`. Exposed for the renderer's debug overlay so it draws
// exactly what the simulation tests.
bool sword_arc_contains(const Vec2& origin, angle_t facing, const PlayerRules& rules, const World& world,
                        const Vec2& target, const Shape& shape);

// Shortest distance from `point` to the segment `from`-`to`, as Q32.32. Used
// for swept arrow collision; exposed because the arrow tests check it directly.
std::int64_t distance_sq_point_segment(const Vec2& point, const Vec2& from, const Vec2& to);

}  // namespace keyumi
