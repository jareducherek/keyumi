// Tunable ruleset.
//
// Every number that shapes how a match plays lives here and nowhere else. A
// ruleset has five layers, all held in one trivially copyable GameConfig so it
// can be handed to the simulation by reference and copied into a batch:
//
//   match and level   arena, gravity, arrows in flight, pickups, stage pacing
//   players           one PlayerRules per seat: hitbox, loadout, movement, sword, bow
//   abilities         named attacks monsters use: melee, projectile, lunge, slam, summon
//   monsters          named archetypes: hitbox, locomotion, brain, abilities
//   stages            waves of monsters, cleared one after another
//
// plus the level: the arena, gravity, and fixed-capacity geometry (walls,
// one-way platforms, spawn points, world events), which maps fill in.
//
// The defaults below are the compiled-in baseline; config/ruleset.toml and the
// mode files in config/modes override any subset of them at runtime, and the
// client reloads them on a hotkey so values can be tuned without recompiling.
// The level (arena, wrapping, gravity, and geometry) comes from a map file in
// config/maps; see map.hpp.
//
// This header is the ruleset as the simulation sees it: plain numbers in a
// trivially copyable struct, with nothing to read or write a file, so the
// tick's files compile without strings or containers. Reading, writing, and
// checking rulesets, and the field tables that drive all three, are in
// config_io.hpp.
//
// Fields are declared once per layer in an X-macro and expanded into the
// struct, the parse table, and the Python bindings. Declaring them twice would
// eventually drift, and a field silently missing from the parse table looks
// exactly like a typo in the config file.
//
// Units: distances in world units, speeds in units per second, durations in
// ticks (frames at 60 Hz, the usual way to talk about startup and recovery),
// angles in degrees in the config file. Speeds stay per-second in storage and
// are divided by the tick rate where they are used.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

#include "keyumi/fixed.hpp"
#include "keyumi/shape.hpp"

namespace keyumi {

inline constexpr int kTickRate = 60;

// Capacities. GameState and GameConfig are fixed-size so a snapshot is a
// memcpy; the runtime counts (player_count, wall_count, ...) say how much of
// each is in use.
inline constexpr int kMaxPlayers = 8;
inline constexpr int kMaxMonsters = 32;
inline constexpr int kMaxArrows = 128;
inline constexpr int kMaxWalls = 32;
inline constexpr int kMaxPlatforms = 24;
inline constexpr int kMaxWorldEvents = 16;
inline constexpr int kMaxMonsterKinds = 24;
inline constexpr int kMaxAbilities = 32;
inline constexpr int kMaxMonsterAbilities = 4;  // ability slots per monster kind
inline constexpr int kMaxMonsterSpawns = 24;
inline constexpr int kMaxSpawnGroups = 8;
inline constexpr int kMaxStages = 12;
inline constexpr int kMaxStageEntries = 16;
inline constexpr int kMaxStageWaves = 8;
inline constexpr int kNameLength = 16;

// Everything that can deal or take damage has a combatant id: players are
// their seat, monster slot i is kMonsterIdBase + i. Arrows record their owner
// this way, and a swing remembers what it hit as a bitmask over these ids.
inline constexpr int kMonsterIdBase = kMaxPlayers;
inline constexpr int kMaxCombatants = kMaxPlayers + kMaxMonsters;
static_assert(kMaxCombatants <= 64, "swing hit masks are 64 bits wide");
static_assert(kMaxCombatants <= 255, "arrow owners are stored in a byte");

// Player teams are 0 to kMaxPlayers - 1. Monsters share one team of their own.
inline constexpr int kTeamMonsters = kMaxPlayers;

// Degrees to binary radians, for readable defaults below.
constexpr angle_t deg(double degrees) {
    return static_cast<angle_t>(static_cast<std::int64_t>(degrees * (65536.0 / 360.0) + 0.5) & 0xFFFF);
}

enum class FieldKind : std::uint8_t {
    Distance,  // world units        -> fx
    Speed,     // units per second   -> fx
    Ticks,     // frames at 60 Hz    -> int32
    Count,     // plain integer      -> int32
    Degrees,   // degrees            -> angle_t
    Scale,     // unitless multiplier-> fx
    Choice,    // a named option     -> int32 index into the field's choices
    Flag,      // true or false      -> int32 0 or 1
};

enum GameMode : std::int32_t {
    kModePvp = 0,  // players fight each other
    kModePvm = 1,  // players fight monsters together, stage by stage
};

// What an ability does when its windup ends.
enum AbilityType : std::int32_t {
    kAbilityMelee = 0,       // an arc in front of the body
    kAbilityProjectile = 1,  // a volley of arrows
    kAbilityLunge = 2,       // a dash that hits whatever it runs into
    kAbilitySlam = 3,        // a burst all around the body
    kAbilitySummon = 4,      // calls in allies of another kind
};

// How a monster's body moves, given where its brain wants to go.
enum Locomotion : std::int32_t {
    kLocomotionWalk = 0,   // runs; falls and hops under player gravity
    kLocomotionHover = 1,  // flies freely, ignoring gravity
    kLocomotionHop = 2,    // moves only in bounds, resting between them
    kLocomotionStill = 3,  // never moves
};

// How a lunge travels.
enum LungeStyle : std::int32_t {
    kLungeStraight = 0,  // dead along the facing, through gravity
    kLungeGround = 1,    // along the floor, the way the facing leans, falling as it goes
    kLungeLeap = 2,      // launched along the facing, then an arc under gravity that ends where it lands
};

// When a hit that does not kill can still knock a monster off what it is doing.
enum ArmorRule : std::int32_t {
    kArmorNone = 0,     // any time
    kArmorStartup = 1,  // never while it winds up: what it has begun, it finishes
};

// What landing on a monster's head does to it.
enum StompRule : std::int32_t {
    kStompKill = 0,    // it dies, and the stomper bounces off
    kStompBounce = 1,  // it shrugs, and throws the stomper off
};

// The built-in scripted behaviors. A kind names one; a host can replace any
// kind's brain with its own, a trained policy included.
enum BrainPreset : std::int32_t {
    kBrainBrute = 0,       // walks straight in and hits
    kBrainSkirmisher = 1,  // darts in, strikes, backs off, dodges shots
    kBrainSwarm = 2,       // surrounds the target with its packmates
    kBrainSniper = 3,      // keeps its distance and a clear line
    kBrainTurret = 4,      // stays put and fires at whatever is in range
    kBrainSupport = 5,     // hangs back behind its allies and calls in more
};

// What happens in PvM when every player has fallen.
enum StageRetry : std::int32_t {
    kRetryNone = 0,     // the run is over
    kRetryStage = 1,    // the stage starts again, everyone back, at once
    kRetryMission = 2,  // the whole run starts again
};

// When a stage's next wave comes in.
enum WaveTrigger : std::int32_t {
    kWaveStart = 0,      // as soon as the wave before it has started
    kWaveAfter = 1,      // a number of frames into the stage
    kWaveCleared = 2,    // once everything from earlier waves is dead
    kWaveRemaining = 3,  // once that few monsters from earlier waves are left
};

// clang-format off

// ---- Match ---------------------------------------------------------------------------------------------
// Under [match] in a ruleset file.
#define KEYUMI_CONFIG_FIELDS(X)                                                                                 \
    /* ---- Match ----------------------------------------------------------------------------------------- */ \
    X(std::int32_t, mode,              kModePvp,             Choice,   "pvp: players fight each other; pvm: players team up against monsters") \
    X(std::int32_t, player_count,      2,                    Count,    "Players in the match, 1 to 8")          \
    X(std::int32_t, round_time,        3600,                 Ticks,    "Round length before timeout (60s); 0 never times out") \
    X(std::int32_t, friendly_fire,     0,                    Flag,     "Lets teammates hurt each other")        \
    X(std::int32_t, rounds_to_win,     0,                    Count,    "Rounds a team needs to take the match; 0 leaves it to the host's best-of") \
    /* Headhunters: the fallen come back after respawn_time, and the round   */                                 \
    /* goes to the first team to kills_to_win. A kill of yourself or a       */                                 \
    /* teammate takes one away. On the clock, the most kills wins it.        */                                 \
    X(std::int32_t, kills_to_win,      0,                    Count,    "Kills that win the round, the fallen coming back; 0 is last one standing") \
    X(std::int32_t, respawn_time,      90,                   Ticks,    "Frames before a fallen player comes back when kills_to_win is set") \
                                                                                                                \
    /* ---- Arrows in flight ------------------------------------------------------------------------------ */ \
    X(fx,           arrow_radius,      fx_from_double(0.12), Distance, "Arrow collision radius")                \
    X(std::int32_t, arrow_lifetime,    180,                  Ticks,    "Frames before an arrow expires")        \
    /* Bounces let a plain arrow survive contact with a solid wall. Zero is  */                                 \
    /* a plain arrow; raising it turns every arrow in the match into a       */                                 \
    /* ricochet, where a ricochet pickup only affects the arrows it grants.  */                                 \
    X(std::int32_t, arrow_bounces,     0,                    Count,    "Solid walls an arrow survives")         \
    X(fx,           arrow_bounce_scale, fx_from_double(0.85), Scale,   "Speed retained through a bounce")       \
    X(std::int32_t, arrow_clash,       1,                    Flag,     "Arrows that meet in the air knock each other down") \
                                                                                                                \
    /* ---- Special arrows -------------------------------------------------------------------------------- */ \
    /* Ricochet arrows ignore arrow_bounces and use their own count.         */                                 \
    /* Explosive arrows never bounce: they burst on any contact or when they */                                 \
    /* expire, and the burst ignores draw strength.                          */                                 \
    X(std::int32_t, ricochet_bounces,  3,                    Count,    "Walls a ricochet arrow survives")       \
    X(fx,           explosion_radius,  fx_from_double(2.2),  Distance, "Reach of an explosive arrow's burst")   \
    X(std::int32_t, explosion_damage,  45,                   Count,    "Burst damage at the center")            \
    X(fx,           explosion_self_scale, fx_from_double(0.5), Scale,  "Fraction of a burst that hurts its owner") \
                                                                                                                \
    /* ---- Pickups --------------------------------------------------------------------------------------- */ \
    /* Treasure chests: a mirrored pair arrives, falls onto whatever is      */                                 \
    /* below, and opens to a touch: arrows, a shield, or special arrows.     */                                 \
    X(std::int32_t, pickup_interval,   420,                  Ticks,    "Delay before a pair of chests arrives; 0 disables chests") \
    X(std::int32_t, pickup_lifetime,   900,                  Ticks,    "How long a chest waits to be opened")   \
    X(std::int32_t, pickup_charges,    3,                    Count,    "Special arrows in a chest that holds them") \
    X(fx,           pickup_radius,     fx_from_double(0.5),  Distance, "How close a body has to come to open a chest") \
                                                                                                                \
    /* ---- Stages (pvm) ---------------------------------------------------------------------------------- */ \
    X(std::int32_t, stage_intermission, 180,                 Ticks,    "Pause between a cleared stage and the next") \
    X(std::int32_t, stage_heal,        30,                   Count,    "Health restored to every player when a stage is cleared") \
    X(std::int32_t, stage_revive,      1,                    Flag,     "Brings fallen players back at half health when a stage is cleared") \
    X(std::int32_t, stage_retry,       kRetryNone,           Choice,   "When everyone falls: none ends the run, stage restarts the stage, mission restarts it all") \
    /* A monster comes out of a portal: for this long it can neither be hit  */                                 \
    /* nor hurt anyone, and its arrival is there to be seen.                 */                                 \
    X(std::int32_t, portal_time,       40,                   Ticks,    "Frames a monster takes to come out of its portal") \
    /* Rivals: the last seats of a PvM match are archers who fight for the   */                                 \
    /* monsters, with the whole kit, and come in once their stage begins.    */                                 \
    /* A stage is not cleared while one stands. Neither side's count of      */                                 \
    /* players includes them.                                                */                                 \
    X(std::int32_t, rival_count,       0,                    Count,    "PvM: how many of the last seats are rivals") \
    X(std::int32_t, rival_stage,       0,                    Count,    "PvM: the stage, from 1, the rivals come in on; 0 is the last") \
    X(std::int32_t, rival_delay,       120,                  Ticks,    "PvM: how long into their stage the rivals come in") \
    X(std::int32_t, rival_shields,     0,                    Count,    "PvM: shields a rival comes in with") \
    X(std::int32_t, rival_arrows,      0,                    Choice,   "PvM: what a rival's quiver holds: normal, ricochet, or explosive arrows") \
    X(std::int32_t, rival_wings,       0,                    Flag,     "PvM: a rival comes in with wings") \
    X(fx,           rival_skill,       fx_from_double(0.9),  Scale,    "PvM: how well the built-in bot plays a rival, 0 to 1")

// ---- Level -------------------------------------------------------------------------------------------
// The arena and gravity a round starts with. These come from a map file
// ([arena] and [gravity] there), never from a ruleset's [match] table, so
// one level is always described in one place.
#define KEYUMI_LEVEL_FIELDS(X)                                                                                  \
    X(fx,           arena_half_width,  fx_from_double(10.0), Distance, "Half-width of the arena")               \
    X(fx,           arena_half_height, fx_from_double(7.5),  Distance, "Half-height of the arena")              \
    X(fx,           spawn_separation,  fx_from_double(14.0), Distance, "Diameter of the spawn circle when no spawn points are listed") \
    /* An axis either wraps or is a solid wall. Wrapping applies to players  */                                 \
    /* and arrows alike, so by default the arena is a torus: a gap in the    */                                 \
    /* floor drops you in through the roof.                                  */                                 \
    X(std::int32_t, wrap_x,            1,                    Flag,     "Connects the left and right edges")     \
    X(std::int32_t, wrap_y,            1,                    Flag,     "Connects the top and bottom edges")     \
    /* One shared direction, two independent strengths. Zero on both gives   */                                 \
    /* the top-down game; arrows-only gives archery with drop; both on gives */                                 \
    /* a grounded, platforming match.                                        */                                 \
    X(angle_t,      gravity_angle,     deg(270.0),           Degrees,  "Direction gravity pulls (270 is down)") \
    X(fx,           gravity_player,    fx_from_double(32.0), Speed,    "Downward acceleration on players and walking monsters") \
    X(fx,           gravity_arrow,     fx_from_double(8.0),  Speed,    "Downward acceleration on arrows")       \
    X(fx,           terminal_speed,    fx_from_double(24.0), Speed,    "Cap on speed gained from gravity")

// ---- Per player ----------------------------------------------------------------------------------------
// Under [players] in a ruleset file, for every seat. A [player.N] table
// overrides them for one seat.
#define KEYUMI_PLAYER_FIELDS(X)                                                                                 \
    /* ---- Loadout --------------------------------------------------------------------------------------- */ \
    X(std::int32_t, team,              -1,                   Count,    "Team number; -1 puts each player on a team of their own") \
    X(std::int32_t, has_sword,         0,                    Flag,     "Gives the player a sword")              \
    X(std::int32_t, has_bow,           1,                    Flag,     "Gives the player a bow")                \
    X(std::int32_t, has_dash,          1,                    Flag,     "Lets the player dash")                  \
    X(std::int32_t, has_jump,          1,                    Flag,     "Lets the player jump under player gravity") \
    X(std::int32_t, mirror_observation, -1,                  Count,    "Policy view reflected left-right: 1 yes, 0 no, -1 when spawning right of center") \
    /* A shield takes one hit, whatever it is, then pops and leaves its      */                                 \
    /* bearer untouchable for a moment.                                      */                                 \
    X(std::int32_t, start_shield,      0,                    Count,    "Shields a player starts each life with") \
    X(std::int32_t, start_arrows,      0,                    Choice,   "What a life's quiver starts as: normal, ricochet, or explosive arrows") \
    X(std::int32_t, start_wings,       0,                    Flag,     "Every life starts with wings, as a chest gives them") \
    X(std::int32_t, shield_invulnerable, 45,                 Ticks,    "Frames nothing can hit a player after their shield pops") \
                                                                                                                \
    /* ---- Body and movement ----------------------------------------------------------------------------- */ \
    X(std::int32_t, hitbox,            kShapeCircle,         Choice,   "Hitbox shape: circle, box, or capsule") \
    X(fx,           player_radius,     fx_from_double(0.45), Distance, "Circle and capsule radius; rounds a box's corners") \
    X(fx,           hitbox_half_width, fx_from_double(0.0),  Distance, "Box half-width, or a capsule's half-length across") \
    X(fx,           hitbox_half_height, fx_from_double(0.0), Distance, "Box half-height, or a capsule's half-length up") \
    /* One hit kills by default: any hit deals at least 1. A mode that wants */                                 \
    /* health raises this, and damage then counts down from it.              */                                 \
    X(std::int32_t, max_hp,            1,                    Count,    "Starting and maximum health; 1 means any hit kills") \
    X(fx,           move_speed,        fx_from_double(8.25), Speed,    "Top running speed")                     \
    X(fx,           move_accel,        fx_from_double(160.0), Speed,   "Acceleration toward target velocity")   \
    X(fx,           move_friction,     fx_from_double(160.0), Speed,   "Deceleration when no direction is held")\
    X(fx,           air_control,       fx_from_double(0.8),  Scale,    "Steering strength in the air under player gravity") \
                                                                                                                \
    /* ---- Jump (player gravity only) -------------------------------------------------------------------- */ \
    /* A jump fires on the press. Releasing early cuts the rise short, so    */                                 \
    /* how long the button is held sets the height.                          */                                 \
    X(fx,           jump_speed,        fx_from_double(15.0), Speed,    "Upward speed a jump starts with")       \
    X(fx,           wing_flap,         fx_from_double(11.0), Speed,    "Upward speed of a wing beat, with wings from a chest") \
    X(fx,           jump_cut,          fx_from_double(0.5),  Scale,    "Upward speed kept when jump is released while rising") \
    /* None by default: the air dash is the second jump.                     */                                 \
    X(std::int32_t, air_jumps,         1,                    Count,    "Extra jumps in the air before landing") \
    X(std::int32_t, coyote_time,       5,                    Ticks,    "Grace after walking off a ledge in which a jump still counts as grounded") \
    X(std::int32_t, input_buffer,      6,                    Ticks,    "How long an early jump or dash press waits to be usable") \
    X(fx,           fall_gravity_scale, fx_from_double(1.4), Scale,    "Gravity multiplier while falling")      \
    /* Near the top of a jump with the button held, gravity eases for a     */                                 \
    /* moment, which gives the arc its hang.                                 */                                 \
    X(fx,           apex_speed,        fx_from_double(2.5),  Speed,    "Speed along gravity below which a held jump hangs") \
    X(fx,           apex_gravity_scale, fx_from_double(0.5), Scale,    "Gravity multiplier while hanging at the top of a jump") \
    /* Holding down while falling falls harder, and past the usual cap.     */                                 \
    X(fx,           fast_fall_scale,   fx_from_double(2.2),  Scale,    "Gravity multiplier while falling with down held") \
    X(fx,           fast_fall_speed,   fx_from_double(36.0), Speed,    "Cap on falling speed with down held")   \
    /* Pushing into a wall while falling slides down it, and a jump off it   */                                 \
    /* goes up and away, with a moment before steering can turn it back.     */                                 \
    X(fx,           wall_slide_speed,  fx_from_double(5.0),  Speed,    "Cap on falling speed while pushing into a wall") \
    X(fx,           wall_jump_speed,   fx_from_double(14.0), Speed,    "Upward speed of a jump off a wall; 0 means no wall jumps") \
    X(fx,           wall_jump_push,    fx_from_double(9.0),  Speed,    "Speed away from the wall a wall jump starts with") \
    X(std::int32_t, wall_jump_lockout, 8,                    Ticks,    "Frames after a wall jump before steering takes hold again") \
    X(std::int32_t, wall_jump_dash,    1,                    Flag,     "A wall jump gives back the air dashes, as landing does") \
    X(std::int32_t, drop_through,      12,                   Ticks,    "Frames platforms are ignored after down plus jump") \
    /* Coming down on someone's head kills them, whatever their health, and */                                 \
    /* bounces the stomper up as high as holding jump lets it.               */                                 \
    X(fx,           stomp_bounce,      fx_from_double(13.0), Speed,    "Upward speed a stomp bounces you off with; 0 means heads are only stood on") \
    /* Jump within a few frames of a stomp, after it or just before it, and */                                 \
    /* the jump comes off the head: higher than the bounce, as a ground jump */                                \
    /* is, and without spending an air jump.                                 */                                 \
    X(fx,           stomp_jump_speed,  fx_from_double(18.0), Speed,    "Upward speed of a jump off a head; 0 leaves a stomp only its bounce") \
    X(std::int32_t, stomp_jump_window, 6,                    Ticks,    "Frames either side of a stomp in which a jump goes off the head") \
    X(std::int32_t, stomp_dash,        1,                    Flag,     "A stomp gives the dash back: the air dashes, and no cooldown to wait out") \
                                                                                                                \
    /* ---- Dash ------------------------------------------------------------------------------------------ */ \
    /* A dash goes any of eight ways, or along the aim with nothing held,    */                                 \
    /* and ignores gravity while it lasts, so in the air it is the second    */                                 \
    /* jump: straight up it rises further than a jump. Its first frames are  */                                 \
    /* untouchable, so a well-timed one goes through an arrow or a blow.     */                                 \
    X(fx,           dash_speed,        fx_from_double(22.0), Speed,    "Speed held for the dash duration")      \
    X(std::int32_t, dash_duration,     8,                    Ticks,    "How long a dash lasts")                 \
    X(std::int32_t, dash_cooldown,     24,                   Ticks,    "Delay before dashing again")            \
    X(std::int32_t, dash_invulnerable, 6,                    Ticks,    "Frames from the start of a dash in which nothing can hit it") \
    /* An arrow that touches a dash this early goes into the quiver, if it  */                                 \
    /* has room, rather than into the body.                                  */                                 \
    X(std::int32_t, dash_catch,        6,                    Ticks,    "Frames from the start of a dash in which an arrow is caught") \
    X(std::int32_t, air_dashes,        1,                    Count,    "Dashes allowed between landings under player gravity") \
    X(fx,           dash_end_scale,    fx_from_double(0.5),  Scale,    "Fraction of dash speed kept when the dash ends") \
    /* A jump off the ground in a dash's first frames is a dash-jump: higher  */                                 \
    /* than a jump, keeping most of the dash's speed for the rest of it. A   */                                 \
    /* dash just after a ground jump counts too, so pressing both at once,   */                                 \
    /* or the jump a frame early, still gets it.                             */                                 \
    X(std::int32_t, dash_jump_window,  6,                    Ticks,    "Frames after a dash starts in which a ground jump is a dash-jump; 0 turns them off") \
    X(std::int32_t, dash_jump_grace,   3,                    Ticks,    "Frames after a ground jump, from the jump's own, in which a dash across makes it a dash-jump") \
    X(fx,           dash_jump_lift,    fx_from_double(4.0),  Speed,    "Upward speed a dash-jump adds to the jump") \
    X(fx,           dash_jump_carry,   fx_from_double(0.9),  Scale,    "Fraction of dash speed a dash-jump keeps, steering held off for the rest of the dash") \
                                                                                                                \
    /* ---- Sword ----------------------------------------------------------------------------------------- */ \
    X(fx,           sword_reach,       fx_from_double(1.9),  Distance, "Blade length measured from the center") \
    X(angle_t,      sword_arc,         deg(100.0),           Degrees,  "Full angular width of the swing")       \
    X(std::int32_t, sword_startup,     5,                    Ticks,    "Windup before the blade goes live")     \
    X(std::int32_t, sword_active,      6,                    Ticks,    "Frames the blade can hit and parry")    \
    X(std::int32_t, sword_recovery,    10,                   Ticks,    "Lockout after the active window")       \
    X(std::int32_t, sword_cooldown,    18,                   Ticks,    "Delay before swinging again")           \
    X(std::int32_t, sword_damage,      50,                   Count,    "Damage dealt by a clean hit")           \
    X(std::int32_t, sword_max_targets, 1,                    Count,    "Bodies one swing can hit")              \
    /* A parried arrow goes into the parrier's quiver when there is room for */                                 \
    /* it. Otherwise it is sent back along the swing direction, and its     */                                 \
    /* owner becomes the parrier.                                            */                                 \
    X(std::int32_t, parry_catch,       1,                    Flag,     "A parried arrow goes into the quiver when there is room, rather than being sent back") \
    X(fx,           parry_deflect_scale, fx_from_double(1.15), Scale,  "Speed multiplier applied to a deflected arrow") \
    X(std::int32_t, parry_deflect_life, 180,                 Ticks,    "Lifetime restored to a deflected arrow") \
                                                                                                                \
    /* ---- Bow ------------------------------------------------------------------------------------------- */ \
    /* A press looses an arrow at once, at full speed, and the next waits    */                                 \
    /* out bow_cooldown, so shots are quick but cannot be sprayed.           */                                 \
    /* Arrows do not come back by themselves: a player starts with a full   */                                 \
    /* quiver and picks spent ones up from where they stuck or fell. Under   */                                 \
    /* bow_regen they break where they land instead, and the quiver refills */                                 \
    /* only while it and the arrows in the air are short of bow_max_ammo.    */                                 \
    X(std::int32_t, bow_max_ammo,      3,                    Count,    "Arrows held at once, and started with") \
    X(std::int32_t, bow_regen,         0,                    Ticks,    "Time to regenerate one arrow; 0 never does") \
    /* Off, spent arrows break where they land and a fallen player's quiver  */                                 \
    /* goes with them, so a life has the arrows it starts with and catches.  */                                 \
    X(std::int32_t, arrow_pickup,      1,                    Flag,     "Spent arrows lie where they land, to be picked back up") \
    X(std::int32_t, bow_cooldown,      12,                   Ticks,    "Delay after a shot before the next")    \
    X(fx,           arrow_speed,       fx_from_double(26.0), Speed,    "Launch speed of an arrow")              \
    X(std::int32_t, arrow_damage,      40,                   Count,    "Damage an arrow deals")

// ---- Per ability -----------------------------------------------------------------------------------------
// An attack or action a monster kind can use. A kind lists up to
// kMaxMonsterAbilities of these by name; its brain picks one whose range
// band the target is in, and the simulation plays out its frame data.
#define KEYUMI_ABILITY_FIELDS(X)                                                                                \
    X(std::int32_t, type,              kAbilityMelee,        Choice,   "melee, projectile, lunge, slam, or summon") \
    X(fx,           range_min,         fx_from_double(0.0),  Distance, "Nearest a target may be for this to be used, edge to edge") \
    X(fx,           range_max,         fx_from_double(1.0),  Distance, "Farthest a target may be for this to be used, edge to edge") \
    X(fx,           reach,             fx_from_double(1.0),  Distance, "melee and slam: how far past the body it lands") \
    X(angle_t,      arc,               deg(140.0),           Degrees,  "melee: full angular width of the strike") \
    X(std::int32_t, damage,            15,                   Count,    "Damage per hit")                        \
    X(std::int32_t, startup,           24,                   Ticks,    "Telegraphed windup before it lands")    \
    X(std::int32_t, active,            6,                    Ticks,    "Frames it can land; for a lunge, how long the dash lasts") \
    X(std::int32_t, recovery,          18,                   Ticks,    "Lockout afterwards")                    \
    X(std::int32_t, cooldown,          45,                   Ticks,    "Before this ability can be used again") \
    X(fx,           speed,             fx_from_double(16.0), Speed,    "projectile: launch speed; lunge: dash speed") \
    X(std::int32_t, count,             1,                    Count,    "projectile: shots per volley; summon: allies per cast") \
    X(angle_t,      spread,            deg(0.0),             Degrees,  "projectile: angle between neighboring shots") \
    X(std::int32_t, summon_cap,        4,                    Count,    "summon: no casting while this many of its summons are alive") \
    X(std::int32_t, track,             0,                    Flag,     "Keeps turning toward the target through the windup") \
    X(std::int32_t, lunge,             kLungeStraight,       Choice,   "lunge: straight, ground (along the floor), or leap (an arc)") \
    X(std::int32_t, wall_stun,         0,                    Ticks,    "lunge: how long running into a wall leaves it dazed")

// ---- Per monster kind ----------------------------------------------------------------------------------
#define KEYUMI_MONSTER_FIELDS(X)                                                                                \
    X(std::int32_t, hitbox,            kShapeCircle,         Choice,   "Hitbox shape: circle, box, or capsule") \
    X(fx,           radius,            fx_from_double(0.5),  Distance, "Circle and capsule radius; rounds a box's corners") \
    X(fx,           half_width,        fx_from_double(0.0),  Distance, "Box half-width, or a capsule's half-length across") \
    X(fx,           half_height,       fx_from_double(0.0),  Distance, "Box half-height, or a capsule's half-length up") \
    X(std::int32_t, hp,                60,                   Count,    "Health, which damage counts down from, when hits is 0") \
    /* Under one-hit rules most kinds die to one hit, and a boss takes a     */                                 \
    /* few: counted in hits, every arrow, swing, or burst is one, whatever   */                                 \
    /* its damage.                                                           */                                 \
    X(std::int32_t, hits,              0,                    Count,    "Hits it takes to kill, whatever their damage; 0 counts damage against hp") \
    X(std::int32_t, contact_damage,    0,                    Count,    "Damage dealt by touching a player, at most once a second") \
    X(std::int32_t, locomotion,        kLocomotionWalk,      Choice,   "walk, hover, hop, or still")            \
    X(fx,           move_speed,        fx_from_double(4.5),  Speed,    "Top speed")                             \
    X(fx,           move_accel,        fx_from_double(30.0), Speed,    "Acceleration toward top speed")         \
    X(fx,           jump_speed,        fx_from_double(12.0), Speed,    "walk: hop to climb under player gravity; hop: launch speed of each bound") \
    X(std::int32_t, hop_interval,      30,                   Ticks,    "hop: rest between bounds")              \
    X(std::int32_t, brain,             kBrainBrute,          Choice,   "brute, skirmisher, swarm, sniper, turret, or support") \
    X(fx,           aggro_range,       fx_from_double(0.0),  Distance, "How far away it notices players; 0 notices them anywhere") \
    X(fx,           preferred_range,   fx_from_double(0.0),  Distance, "Distance it keeps from its target; 0 takes it from its abilities") \
    X(fx,           flee_health,       fx_from_double(0.0),  Scale,    "Fraction of health below which it backs away") \
    X(std::int32_t, stomp,             kStompKill,           Choice,   "Landing on its head: kill it, or bounce off it unharmed") \
    X(std::int32_t, stagger,           0,                    Ticks,    "How long a hit it lives through stops it, cutting off any attack; 0 never") \
    X(fx,           knockback,         fx_from_double(0.0),  Speed,    "Speed a hit it lives through throws it away from whoever dealt it") \
    X(std::int32_t, armor,             kArmorNone,           Choice,   "none, or startup: a windup cannot be staggered") \
    X(std::int32_t, turn_time,         0,                    Ticks,    "Frames to turn right round; 0 turns at once")
// clang-format on

// ---------------------------------------------------------------------------
// Level geometry
// ---------------------------------------------------------------------------

// An interior wall: an axis-aligned box that stops players, monsters, and arrows.
struct WallBox {
    Vec2 center;
    Vec2 half;  // half-extents
};

// A one-way ledge. A horizontal one catches bodies while gravity runs along y
// and a vertical one while it runs along x, so a level can keep its ledges
// when gravity turns. A body falling onto the side gravity pulls it toward
// lands; anything rising, moving along the ledge, or dropping through passes,
// and arrows always pass.
struct Platform {
    Vec2 center;
    fx half_width = 0;         // half its length, along x or, when vertical, along y
    std::int32_t vertical = 0;
};

// Something that changes the level mid-round. Scheduled ones fire on a tick
// from the ruleset; the same actions are what a lever, a zone, or any later
// trigger would carry out.
enum WorldAction : std::int32_t {
    kWorldGravity = 0,       // point gravity along `angle`
    kWorldTurnGravity,       // turn gravity by `angle`
    kWorldPlayerGravity,     // set the pull on players and walking monsters to `amount`
    kWorldArrowGravity,      // set the pull on arrows to `amount`
    kWorldWrapX,             // `value` 0 makes the side edges solid, 1 wraps them, 2 toggles
    kWorldWrapY,             // the same for the top and bottom edges
    kWorldMoveWall,          // move wall `target` to `position`, resizing it to `size` when nonzero
    kWorldMovePlatform,      // move platform `target` to `position`, its half length to `size.x` when nonzero
    kWorldActionCount,
};

// A world action on a schedule: first on tick `at`, then every `every` ticks
// if that is nonzero. `warn` ticks before each firing the change is shown to
// players and policies alike, so a well-telegraphed shift is a read, not a
// coin flip.
struct WorldEvent {
    std::int32_t at = 0;
    std::int32_t every = 0;
    std::int32_t warn = 0;
    std::int32_t action = kWorldGravity;
    std::int32_t target = 0;  // wall or platform index, in the order listed
    std::int32_t value = 0;
    fx amount = 0;
    Vec2 position;
    Vec2 size;
    angle_t angle = 0;
    std::uint16_t padding = 0;
};

// One spawn of a stage: `count` monsters of `kind`, plus `per_player`
// more for every player past the first, the first `delay` ticks after its
// wave begins and the rest `interval` ticks apart, at spawn points in
// `group` (-1 for any).
struct StageEntry {
    std::int32_t kind = 0;
    std::int32_t count = 0;
    std::int32_t delay = 0;
    std::int32_t interval = 0;
    std::int32_t wave = 0;
    std::int32_t group = -1;
    std::int32_t per_player = 0;
};

struct StageWave {
    std::int32_t trigger = kWaveStart;
    std::int32_t value = 0;  // frames for kWaveAfter, a count for kWaveRemaining
};

// A stage is a sequence of waves, each a set of spawns. Wave 0 starts
// with the stage; each later wave starts when its trigger says so, and the
// stage is cleared once every wave has come and gone.
struct StageRules {
    std::int32_t entry_count = 0;
    StageEntry entries[kMaxStageEntries] = {};
    std::int32_t wave_count = 1;
    StageWave waves[kMaxStageWaves] = {};
    std::int32_t max_alive = 0;  // spawns wait while this many monsters are up; 0 for no cap

    // Worked in 64 bits and held to what an int32 stores, so no count a
    // file can write overflows it.
    [[nodiscard]] std::int32_t entry_total(const StageEntry& entry, int players) const {
        const std::int64_t total =
            std::int64_t{entry.count} + std::int64_t{entry.per_player} * (players > 1 ? players - 1 : 0);
        return static_cast<std::int32_t>(total < INT32_MIN ? INT32_MIN : (total > INT32_MAX ? INT32_MAX : total));
    }
};

// ---------------------------------------------------------------------------
// The layers
// ---------------------------------------------------------------------------

struct PlayerRules {
#define KEYUMI_DECLARE_FIELD(type, name, default_value, kind, doc) type name = default_value;
    KEYUMI_PLAYER_FIELDS(KEYUMI_DECLARE_FIELD)
#undef KEYUMI_DECLARE_FIELD

    // Total frames a swing occupies, start to finish.
    [[nodiscard]] std::int32_t sword_total() const { return sword_startup + sword_active + sword_recovery; }

    [[nodiscard]] Shape body() const {
        return Shape{hitbox, player_radius, Vec2(hitbox_half_width, hitbox_half_height)};
    }
};

struct AbilityRules {
    char name[kNameLength] = {};
#define KEYUMI_DECLARE_FIELD(type, name, default_value, kind, doc) type name = default_value;
    KEYUMI_ABILITY_FIELDS(KEYUMI_DECLARE_FIELD)
#undef KEYUMI_DECLARE_FIELD
    // Index into GameConfig::monster_kinds for a summon, -1 otherwise.
    std::int32_t summon_kind = -1;

    [[nodiscard]] std::int32_t total() const { return startup + active + recovery; }
};

struct MonsterRules {
    char name[kNameLength] = {};
#define KEYUMI_DECLARE_FIELD(type, name, default_value, kind, doc) type name = default_value;
    KEYUMI_MONSTER_FIELDS(KEYUMI_DECLARE_FIELD)
#undef KEYUMI_DECLARE_FIELD
    // Indices into GameConfig::abilities, one per slot.
    std::int32_t ability_count = 0;
    std::int32_t abilities[kMaxMonsterAbilities] = {};

    [[nodiscard]] Shape body() const { return Shape{hitbox, radius, Vec2(half_width, half_height)}; }
    [[nodiscard]] bool flies() const { return locomotion == kLocomotionHover; }
    // What a fresh one has: its hits when it counts them, its health when not.
    [[nodiscard]] std::int32_t full_health() const { return hits > 0 ? hits : hp; }
};

struct GameConfig {
#define KEYUMI_DECLARE_FIELD(type, name, default_value, kind, doc) type name = default_value;
    KEYUMI_CONFIG_FIELDS(KEYUMI_DECLARE_FIELD)
    KEYUMI_LEVEL_FIELDS(KEYUMI_DECLARE_FIELD)
#undef KEYUMI_DECLARE_FIELD

    PlayerRules players[kMaxPlayers] = {};

    // The compiled-in level is the pillars arena, config/maps/pillars.toml: a
    // small side-on room that wraps every way, mirrored left to right. A test
    // holds the two to each other; `keyumi_dump_config --map` writes this.
    std::int32_t wall_count = 17;
    WallBox walls[kMaxWalls] = {
        {Vec2(fx_from_double(-8.5), fx_from_double(7)), Vec2(fx_from_double(1.5), fx_from_double(0.5))},
        {Vec2(0, fx_from_double(7)), Vec2(fx_from_double(3), fx_from_double(0.5))},
        {Vec2(fx_from_double(8.5), fx_from_double(7)), Vec2(fx_from_double(1.5), fx_from_double(0.5))},
        {Vec2(fx_from_double(-9.5), fx_from_double(5)), Vec2(fx_from_double(0.5), fx_from_double(1.5))},
        {Vec2(fx_from_double(9.5), fx_from_double(5)), Vec2(fx_from_double(0.5), fx_from_double(1.5))},
        {Vec2(0, fx_from_double(2)), Vec2(fx_from_double(2), fx_from_double(0.5))},
        {Vec2(fx_from_double(-8.5), fx_from_double(1)), Vec2(fx_from_double(1.5), fx_from_double(0.5))},
        {Vec2(fx_from_double(8.5), fx_from_double(1)), Vec2(fx_from_double(1.5), fx_from_double(0.5))},
        {Vec2(fx_from_double(-9.5), fx_from_double(-1)), Vec2(fx_from_double(0.5), fx_from_double(1.5))},
        {Vec2(fx_from_double(9.5), fx_from_double(-1)), Vec2(fx_from_double(0.5), fx_from_double(1.5))},
        {Vec2(fx_from_double(-8.5), fx_from_double(-4.5)), Vec2(fx_from_double(1.5), fx_from_double(1))},
        {Vec2(fx_from_double(8.5), fx_from_double(-4.5)), Vec2(fx_from_double(1.5), fx_from_double(1))},
        {Vec2(fx_from_double(-7.5), fx_from_double(-6)), Vec2(fx_from_double(2.5), fx_from_double(0.5))},
        {Vec2(0, fx_from_double(-6.5)), Vec2(fx_from_double(3), fx_from_double(1))},
        {Vec2(fx_from_double(7.5), fx_from_double(-6)), Vec2(fx_from_double(2.5), fx_from_double(0.5))},
        {Vec2(fx_from_double(-8.5), fx_from_double(-7)), Vec2(fx_from_double(1.5), fx_from_double(0.5))},
        {Vec2(fx_from_double(8.5), fx_from_double(-7)), Vec2(fx_from_double(1.5), fx_from_double(0.5))},
    };
    std::int32_t platform_count = 3;
    Platform platforms[kMaxPlatforms] = {
        {Vec2(fx_from_double(-4.5), fx_from_double(4.5)), fx_from_double(1.5), 0},
        {Vec2(fx_from_double(4.5), fx_from_double(4.5)), fx_from_double(1.5), 0},
        {Vec2(0, fx_from_double(-0.5)), fx_from_double(3), 0},
    };
    // Seats without a listed spawn point are placed around a circle.
    std::int32_t spawn_count = 4;
    Vec2 spawns[kMaxPlayers] = {Vec2(fx_from_double(-6.5), fx_from_double(-5)), Vec2(fx_from_double(6.5), fx_from_double(-5)), Vec2(fx_from_double(-1.5), 0), Vec2(fx_from_double(1.5), 0)};
    // Scheduled changes to the level, applied in this order when several
    // fire on the same tick.
    std::int32_t world_event_count = 0;
    WorldEvent world_events[kMaxWorldEvents] = {};
    // Where stages bring monsters in, each optionally in a named group that
    // spawns can ask for. With none listed, monsters arrive at random
    // clear spots away from the players.
    std::int32_t monster_spawn_count = 0;
    Vec2 monster_spawns[kMaxMonsterSpawns] = {};
    std::int32_t monster_spawn_groups[kMaxMonsterSpawns] = {};  // -1 for ungrouped
    std::int32_t spawn_group_count = 0;
    char spawn_group_names[kMaxSpawnGroups][kNameLength] = {};

    std::int32_t ability_count = 0;
    AbilityRules abilities[kMaxAbilities] = {};
    std::int32_t monster_kind_count = 0;
    MonsterRules monster_kinds[kMaxMonsterKinds] = {};
    std::int32_t stage_count = 0;
    StageRules stages[kMaxStages] = {};

    [[nodiscard]] const PlayerRules& player(int seat) const { return players[seat]; }
    [[nodiscard]] PlayerRules& player(int seat) { return players[seat]; }

    // Applies `edit` to every seat, for code that tunes all players at once.
    template <typename Edit>
    void edit_players(Edit edit) {
        for (PlayerRules& rules : players) edit(rules);
    }

    [[nodiscard]] bool pvm() const { return mode == kModePvm; }

    // Seats actually in play, clamped to the capacity.
    [[nodiscard]] int active_players() const {
        return player_count < 1 ? 1 : (player_count > kMaxPlayers ? kMaxPlayers : player_count);
    }
    // Rival seats in play: the last ones, in PvM, always leaving one player.
    [[nodiscard]] int rivals() const {
        if (!pvm() || rival_count <= 0) return 0;
        return rival_count < active_players() - 1 ? rival_count : active_players() - 1;
    }
    // The players proper: everyone but the rivals.
    [[nodiscard]] int party_size() const { return active_players() - rivals(); }
    [[nodiscard]] bool is_rival(int seat) const { return seat >= party_size() && seat < active_players(); }
    // The stage, from 0, the rivals come in on.
    [[nodiscard]] int rival_stage_index() const {
        if (stage_count <= 0) return 0;
        return rival_stage <= 0 || rival_stage > stage_count ? stage_count - 1 : rival_stage - 1;
    }

    // PvM puts every player on one side. Otherwise a negative team means a
    // team of one, which is what makes the default a free-for-all.
    [[nodiscard]] int team_of_player(int seat) const {
        if (pvm()) return is_rival(seat) ? kTeamMonsters : 0;
        const std::int32_t team = players[seat].team;
        if (team < 0 || team >= kMaxPlayers) return seat;
        return team;
    }

    // Index of the monster kind, ability, or spawn group with this name, or -1.
    [[nodiscard]] int find_monster_kind(std::string_view name) const;
    [[nodiscard]] int find_ability(std::string_view name) const;
    [[nodiscard]] int find_spawn_group(std::string_view name) const;

    // The ability in one of a kind's slots.
    [[nodiscard]] const AbilityRules& ability_of(const MonsterRules& kind, int slot) const {
        return abilities[kind.abilities[slot]];
    }

    // Digest of every field and every piece of geometry in use, stamped into
    // replays so that a desync caused by edited tuning values is
    // distinguishable from a simulation bug.
    [[nodiscard]] std::uint64_t hash() const;
};

static_assert(std::is_standard_layout_v<GameConfig>, "offsetof in the field table requires standard layout");
static_assert(std::is_trivially_copyable_v<GameConfig>);

}  // namespace keyumi
