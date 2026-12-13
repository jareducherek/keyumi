// Shared between the files that make up the tick. Nothing outside core/src
// includes this: the public surface is simulation.hpp.
//
//   simulation.cpp  the tick order and round-end rules
//   level.cpp       walls, platforms, arena edges, spawn points, gravity
//   movement.cpp    player timers, steering, jump, dash, body separation
//   combat.cpp      damage, arrows, explosions, swords, pickups
//   monsters.cpp    monster locomotion and abilities, carrying out MonsterInput
//   stages.cpp      the PvM stage director: waves, spawn groups, intermissions
//   brains.cpp      the built-in scripted brains, which run outside the tick

#pragma once

#include "keyumi/simulation.hpp"

// The tick never turns a double into a number at run time. A constant goes
// through fx_lit, which only compiles for one known at compile time, and a
// tuning value arrives already converted, by the config reader.
#if defined(__GNUC__)
#pragma GCC poison fx_from_double fx_from_double_saturating
#endif

namespace keyumi::detail {

// ---- Gameplay constants ------------------------------------------------------
//
// Numbers that shape play but are not in the ruleset. Moving any of them into
// GameConfig changes every ruleset hash, which retires every replay and the
// ladder's ratings, so that waits for a batch of rule changes; until then
// they are named here, once, rather than written out where they are used.

// A unit vector counts as lying along an axis, or a contact normal as facing
// a direction, past this: a little under cos 45 degrees. Standing, touching a
// wall beside, and a ledge catching a fall under turned gravity all use it.
inline constexpr fx kAxisAligned = fx_lit(0.7);

// What a pair of chests holds, out of ten draws: a quiver three times, a
// shield twice, wings once, and special arrows the rest.
inline constexpr std::uint32_t kChestQuiverWeight = 3;
inline constexpr std::uint32_t kChestShieldWeight = 2;
inline constexpr std::uint32_t kChestWingsWeight = 1;
inline constexpr std::uint32_t kChestArrowsWeight = 4;
inline constexpr std::uint32_t kChestWeightTotal =
    kChestQuiverWeight + kChestShieldWeight + kChestWingsWeight + kChestArrowsWeight;

// Arrows thrown loose fan out a third of a quarter turn apart, up against
// gravity: a fallen player's quiver at one speed, an opened quiver chest's
// three at a little more.
inline constexpr angle_t kSpillFan = kAngleQuarter / 3;
inline constexpr fx kSpillSpeed = fx_from_int(6);
inline constexpr fx kChestSpillSpeed = fx_from_int(7);

// A loose arrow on the ground keeps three quarters of its speed each tick
// and stops once it is down to a quarter of a unit a second.
inline constexpr fx kLooseArrowFriction = kFxOne * 3 / 4;
inline constexpr fx kLooseArrowRestSpeed = kFxOne / 4;

// Two arrows meet when their paths come within both radii and this much
// more, and each is knocked back by this share of its speed and popped up.
inline constexpr fx kClashSlack = fx_lit(0.1);
inline constexpr fx kClashRecoil = fx_lit(0.15);
inline constexpr fx kClashPop = fx_from_int(5);

// A stomp lands from a hair above the head, plus the frames it allows for,
// and only over the head: within this share of the two bodies' widths.
inline constexpr fx kStompSlack = kFxOne / 16;
inline constexpr fx kStompWidthShare = fx_lit(0.8);
// Coming down on someone dashing or charging throws them down along gravity
// at this speed, as it throws the stomper up.
inline constexpr fx kHeadClashKnock = fx_from_int(8);

// A monster's touch hurts at most once a second.
inline constexpr int kContactCooldown = kTickRate;
// Long enough for a monster to fall clear of the ledge it stood on.
inline constexpr int kMonsterDropFrames = 12;

// A lunge counts as blocked, and ends dazed, when it meant to go at least
// kLungeMinStep this tick and got less than 3/10 of the way.
inline constexpr fx kLungeMinStep = fx_lit(0.02);
inline constexpr int kLungeBlockedNumerator = 3;
inline constexpr int kLungeBlockedDenominator = 10;

// ---- Effects ---------------------------------------------------------------

void emit_fx(GameState& state, FxKind kind, int source, const Vec2& position, angle_t direction = 0,
             std::int32_t amount = 0, int detail = 0);

// ---- Geometry --------------------------------------------------------------

Vec2 closest_point_on_segment(const Vec2& point, const Vec2& from, const Vec2& to);

struct WallHit {
    fx t = kFxOne;  // fraction of the step travelled before contact
    int axis = 0;   // 0 for an x face, 1 for a y face
    const WallBox* box = nullptr;
};

// The earliest interior wall a moving circle meets during `step`.
bool first_wall_hit(const Vec2& from, const Vec2& step, fx radius, const World& world, WallHit& hit);

struct Contact {
    bool grounded = false;     // resting against what gravity pulls toward
    bool on_platform = false;  // and that thing is a one-way platform
    int side = 0;              // a wall or solid edge against it across gravity, as PlayerState::wall_side
};

// Resolves a moving body against the arena edges, interior walls, and, when
// `platforms` is set, one-way platforms. `previous` is where it stood before
// this tick's integration, which is what tells a landing from a pass-through.
// `falls` says whether gravity acts on this body, which is all "grounded"
// means anything for. `beside` asks for Contact::side too, which only players
// use and which costs two more passes over the walls.
Contact resolve_body(Vec2& position, Vec2& velocity, const Vec2& previous, const Shape& shape, bool falls,
                     bool platforms, bool beside, const World& world);

// Adds one tick of gravity along the world's gravity at `magnitude`, capping
// only the falling component at its terminal speed.
void apply_gravity(Vec2& velocity, fx magnitude, const World& world);
// The same with its own cap on falling, 0 for the world's.
void apply_gravity(Vec2& velocity, fx magnitude, const World& world, fx terminal);

// Carries out the world events scheduled for this tick, in the order listed.
void update_world(GameState& state, const GameConfig& config);

// A random spot clear of walls, at least `clearance` from every living
// player, inside the arena margins. Returns false if eight tries all failed.
bool find_clear_spot(GameState& state, const GameConfig& config, fx radius, fx clearance, Vec2& spot);

// ---- Combatants --------------------------------------------------------------

constexpr bool is_monster_id(int id) { return id >= kMonsterIdBase; }
constexpr int monster_id(int slot) { return kMonsterIdBase + slot; }

// Where a living, targetable combatant is and its hitbox. False for the
// dead, the absent, and free monster slots.
bool combatant_body(const GameState& state, const GameConfig& config, int id, Vec2& position, Shape& shape);

// True in the first dash_catch frames of a player's dash, with room in the
// quiver for this arrow.
bool can_catch(const GameState& state, const GameConfig& config, int id, const Arrow& arrow);

// True in the first dash_invulnerable frames of a player's dash.
bool is_invulnerable(const GameState& state, const GameConfig& config, int id);

// A player dashing, or a monster in the active frames of a lunge: landed on,
// either is thrown off unhurt rather than stomped.
bool charging(const GameState& state, const GameConfig& config, int id);

// Deals `amount` to `victim` on behalf of `attacker` and returns what landed.
// Credits damage, kills, and death effects, and spills a fallen player's
// quiver; ignores the dead. `blow`, when given, is the way the hit travelled,
// which a monster that lives through it is thrown along.
std::int32_t apply_damage(GameState& state, const GameConfig& config, int attacker, int victim, std::int32_t amount,
                          const Vec2* blow = nullptr);

// ---- Players -----------------------------------------------------------------

void advance_player_timers(GameState& state, const GameConfig& config, int seat);
void move_player(GameState& state, const GameConfig& config, int seat, const PlayerInput& input,
                 std::uint8_t pressed);
void start_player_actions(GameState& state, const GameConfig& config, int seat, const PlayerInput& input,
                          std::uint8_t pressed);
// A falling player whose feet come down on a head: a player or a monster
// that dies to it is killed, and the stomper bounces up off it. Someone
// dashing or charging is thrown off instead, and neither is hurt.
void resolve_stomps(GameState& state, const GameConfig& config);
// Whether `seat`'s feet are on `id`'s head, or will be by the next frame, so
// a stomp is about to read the landing.
bool landing_on_head(const GameState& state, const GameConfig& config, int seat, int id);
void separate_bodies(GameState& state, const GameConfig& config);

// ---- Projectiles and blades ----------------------------------------------------

// Puts an arrow in flight. Returns null when the pool is exhausted, in which
// case the shot is dropped.
Arrow* launch_arrow(GameState& state, const GameConfig& config, int owner, const Vec2& position, angle_t direction,
                    fx speed, std::int32_t damage, ArrowKind kind);

void advance_arrows(GameState& state, const GameConfig& config);
void resolve_swords(GameState& state, const GameConfig& config);
// Arrows lying about go to whoever walks through them with room for them,
// then special-arrow pickups come and go.
void update_pickups(GameState& state, const GameConfig& config);
// Drops every arrow a player holds, loose, where they stand, or under
// bow_regen just empties the quiver.
void spill_quiver(GameState& state, const GameConfig& config, int seat);

// ---- PvM -----------------------------------------------------------------------

void update_stage(GameState& state, const GameConfig& config);
// Carries out each monster's input: abilities, then locomotion.
void update_monsters(GameState& state, const GameConfig& config, const MonsterInput* inputs);
// Brings in one monster of `kind` near `at`, as a summon or a stage spawn.
// Returns its slot, or -1 when the pool is full.
int place_monster(GameState& state, const GameConfig& config, int kind, const Vec2& at, std::uint8_t wave,
                  std::uint8_t summoner);
// A hit the monster in `slot` lived through, from `attacker`: by its kind's
// rules it is staggered out of what it was doing and thrown along `blow`
// (any length), or away from the attacker without one.
void hurt_monster(GameState& state, const GameConfig& config, int slot, int attacker, const Vec2* blow);
// Cuts the lunge the monster in `slot` is making short, into its recovery.
void stop_lunge(GameState& state, const GameConfig& config, int slot);

}  // namespace keyumi::detail
