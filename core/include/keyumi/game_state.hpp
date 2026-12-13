// Complete simulation state for one match.
//
// GameState is trivially copyable and contains no pointers, no heap, and no
// floating point. Saving a snapshot is a memcpy and restoring one is a memcpy
// back, which is what makes rollback cheap and what lets the batched
// environment hold thousands of matches contiguously.

#pragma once

#include <cstdint>
#include <type_traits>

#include "keyumi/config.hpp"
#include "keyumi/fixed.hpp"
#include "keyumi/rng.hpp"
#include "keyumi/world.hpp"

namespace keyumi {

// Bitfield for PlayerInput::buttons.
enum Button : std::uint8_t {
    kButtonSwing = 1 << 0,
    kButtonShoot = 1 << 1,
    kButtonDash = 1 << 2,
    kButtonJump = 1 << 3,
};

struct PlayerInput {
    // Each in {-1, 0, 1}; together they give the eight directions plus idle.
    std::int8_t move_x = 0;
    std::int8_t move_y = 0;
    std::uint8_t buttons = 0;
    std::uint8_t padding = 0;
    // Absolute facing. Humans supply the full 16-bit resolution from the
    // mouse; policies supply one of 64 quantized directions.
    angle_t aim = 0;

    [[nodiscard]] constexpr bool pressed(Button button) const { return (buttons & button) != 0; }
};

// Scratch a monster's brain keeps from one frame to the next: a committed
// target, a strafe direction, a timer. The brain writes it through
// MonsterInput and reads it back from the Monster, so it lives in the game
// state and rolls back with everything else.
inline constexpr int kBrainMemory = 8;

// What a monster's brain decides for one frame, the monster counterpart of
// PlayerInput. Brains run outside simulate_tick, on whoever hosts the match,
// and the simulation only carries the decision out.
struct MonsterInput {
    // Where to go, as a direction scaled by how hard: length up to one.
    Vec2 move;
    // Where to face, and where an ability starting this frame points.
    angle_t aim = 0;
    // Ability slot to start, 1 to kMaxMonsterAbilities, or 0 for none. A
    // slot still cooling down, or a monster already mid-ability, ignores it.
    std::uint8_t ability = 0;
    // Nonzero hops a walking monster off the ground under player gravity.
    std::uint8_t jump = 0;
    // Nonzero drops a walking monster through the ledge it stands on.
    std::uint8_t drop = 0;
    std::uint8_t padding[3] = {};
    std::int32_t memory[kBrainMemory] = {};
};

enum class SwordPhase : std::uint8_t {
    Idle = 0,
    Startup = 1,
    Active = 2,
    Recovery = 3,
};

// What an arrow does when it meets something. The quiver regenerates plain
// arrows; the others come from pickups.
enum class ArrowKind : std::uint8_t {
    Normal = 0,
    Ricochet = 1,   // comes off walls several times
    Explosive = 2,  // bursts on contact, hurting everyone nearby
};
inline constexpr int kArrowKindCount = 3;

struct PlayerState {
    Vec2 position;
    Vec2 velocity;
    Vec2 dash_direction;

    std::int32_t hp = 0;
    std::int32_t ammo = 0;
    std::int32_t ammo_timer = 0;   // counts up toward PlayerRules::bow_regen
    std::int32_t bow_timer = 0;    // shot cooldown remaining
    std::int32_t sword_timer = 0;  // frames remaining in the current phase
    std::int32_t sword_lockout = 0;
    std::int32_t dash_timer = 0;
    std::int32_t dash_lockout = 0;
    // Special arrows held from a pickup. Each release spends one of these
    // before falling back to plain arrows; it still needs regular ammo.
    std::int32_t special_ammo = 0;

    // Movement under player gravity. Presses are buffered for a few frames
    // so one that lands just before it becomes usable still counts.
    std::int32_t air_jumps_left = 0;
    std::int32_t air_dashes_left = 0;
    std::int32_t coyote_timer = 0;  // frames a jump still counts as grounded
    std::int32_t stomp_timer = 0;   // frames a jump still goes off the head just stomped
    std::int32_t jump_buffer = 0;
    std::int32_t dash_buffer = 0;
    std::int32_t drop_timer = 0;  // frames platforms are ignored
    std::int32_t wall_lock = 0;   // frames after a wall jump before steering takes hold
    std::int32_t shield_timer = 0;  // frames left untouchable after a shield popped

    // What the current swing has already hit, as a bitmask over combatant
    // ids, and how many, against PlayerRules::sword_max_targets.
    std::uint64_t sword_hits = 0;
    std::int32_t sword_hit_count = 0;

    // Facing is latched when a swing begins so the arc cannot be steered
    // mid-swing, which is what makes whiffing a commitment.
    angle_t aim = 0;
    angle_t sword_aim = 0;

    SwordPhase sword_phase = SwordPhase::Idle;
    // Seats past GameConfig::player_count are not in the match at all.
    std::uint8_t present = 0;
    std::uint8_t alive = 1;
    // Standing on a solid wall or a platform along the gravity axis. Always
    // zero when gravity_player is zero, since there is nothing to stand on.
    std::uint8_t grounded = 0;
    std::uint8_t on_platform = 0;
    // Rising from a jump whose button is still held, so letting go now cuts it.
    std::uint8_t jumping = 0;
    // Last tick's buttons, so a press is the frame a button goes down.
    std::uint8_t held_buttons = 0;
    ArrowKind special_kind = ArrowKind::Normal;
    // A wall against the body across gravity: +1 on the side `across` points
    // to (left of down, so right when gravity pulls down), -1 the other, 0
    // none. Solid arena edges count.
    std::int8_t wall_side = 0;
    std::uint8_t shield = 0;  // hits a shield will still take
    // Wings from a chest: every jump in the air is a beat of them, for the
    // rest of this life.
    std::uint8_t wings = 0;
    // Frames after a ground jump in which a dash still makes it a dash-jump.
    std::uint8_t dash_jump_grace = 0;
    std::uint8_t padding[4] = {};
};

// What a chest holds, hidden until it is opened.
enum class PickupType : std::uint8_t {
    Arrows = 0,  // special arrows of its kind
    Shield = 1,  // a shield, for whoever holds none
    Quiver = 2,  // plain arrows, spilled out of it to be picked up
    Wings = 3,   // wings, for whoever has none
};

// A treasure chest. Chests always arrive as a pair mirrored left to right,
// so whatever one seat can reach the other can reach equally; each falls
// onto whatever is under it and waits to be opened by a touch.
struct Pickup {
    Vec2 position;
    Vec2 velocity;          // falling, until it lands
    std::int32_t life = 0;  // frames before it vanishes unopened
    ArrowKind kind = ArrowKind::Normal;  // for arrows
    std::uint8_t active = 0;
    PickupType type = PickupType::Arrows;
    std::uint8_t padding = 0;
};

inline constexpr int kMaxPickups = 2;

// Where an arrow is in its life. A player's arrow is not used up: it sticks
// in whatever wall it meets, drops where a body it hit stood, and spills out
// of a fallen player's quiver, and any of those can be picked up again.
enum class ArrowState : std::uint8_t {
    Flying = 0,
    Stuck = 1,  // in a wall or a solid edge, pointing the way it flew
    Loose = 2,  // dropped: falls, then lies where it lands
};

struct Arrow {
    Vec2 position;
    // In flight, its velocity; stuck, the way it was flying, which is how it
    // is drawn; loose, how it is falling.
    Vec2 velocity;
    std::int32_t life = 0;  // frames of flight left
    // Damage is fixed at release from the draw strength, so a deflection or a
    // bounce redirects the arrow without changing how hard it hits.
    std::int32_t damage = 0;
    std::int32_t bounces = 0;   // solid walls this arrow can still survive
    std::uint8_t owner = 0;     // combatant id
    std::uint8_t active = 0;    // zero means the slot is free
    ArrowKind kind = ArrowKind::Normal;
    ArrowState state = ArrowState::Flying;

    [[nodiscard]] bool flying() const { return active != 0 && state == ArrowState::Flying; }
    // Lying somewhere, stuck or loose, waiting to be picked up.
    [[nodiscard]] bool resting() const { return active != 0 && state != ArrowState::Flying; }
};

enum class MonsterPhase : std::uint8_t {
    Idle = 0,
    Startup = 1,  // telegraphed windup
    Active = 2,   // the ability can land
    Recovery = 3,
};

// A monster spawned by something other than a stage wave, such as a summon.
inline constexpr std::uint8_t kNoWave = 255;
inline constexpr std::uint8_t kNobody = 255;

struct Monster {
    Vec2 position;
    Vec2 velocity;
    std::int32_t hp = 0;
    std::int32_t timer = 0;  // frames remaining in the current ability phase
    // Per ability slot, frames before it can be used again.
    std::int32_t cooldowns[kMaxMonsterAbilities] = {};
    std::int32_t move_timer = 0;     // hop: rest left before the next bound
    std::int32_t contact_timer = 0;  // frames before touching a player hurts again
    // Frames left staggered by a hit or dazed by a wall: it neither moves,
    // turns, nor starts anything.
    std::int32_t stun = 0;
    std::int32_t drop_timer = 0;  // frames ledges are ignored, dropping through one
    std::int32_t memory[kBrainMemory] = {};
    // Facing latches when an ability starts unless the ability tracks, the
    // same commitment a swing has.
    angle_t facing = 0;
    std::uint8_t active = 0;
    MonsterPhase phase = MonsterPhase::Idle;
    std::uint8_t kind = 0;        // index into GameConfig::monster_kinds
    std::uint8_t ability = 0;     // slot in use, 1-based, or 0
    std::uint8_t grounded = 0;
    std::uint8_t hit_mask = 0;    // players the current ability has already hit
    std::uint8_t wave = kNoWave;  // the stage wave that brought it in
    std::uint8_t summoner = kNobody;  // monster slot that summoned it
    std::uint8_t last_attacker = kNobody;  // combatant id that last hurt it
    // Frames left coming out of its portal, in which it neither moves, hurts,
    // nor can be hit.
    std::uint8_t emerging = 0;
};
static_assert(kMaxPlayers <= 8, "Monster::hit_mask holds one bit per player");

// PvM progress. `index` reaches GameConfig::stage_count once every stage is
// cleared.
struct StageState {
    std::int32_t index = 0;
    std::int32_t elapsed = 0;       // frames since this stage began
    std::int32_t intermission = 0;  // frames before the next stage begins; 0 while fighting
    // Stage frame each wave started on, or -1 while it is still waiting.
    std::int32_t wave_started[kMaxStageWaves] = {};
    std::int32_t spawned[kMaxStageEntries] = {};
};

enum class MatchPhase : std::uint8_t {
    Playing = 0,
    Finished = 1,
};

// Something worth showing or hearing, with the place it happened. The
// simulation never reads these back: they exist so the client can put a spark
// where a hit landed and play the matching sound without diffing snapshots.
enum class FxKind : std::uint8_t {
    ArrowFired = 0,
    ArrowHit,
    ArrowBroke,  // met a wall it could not bounce off
    WallBounce,
    SwordSwing,
    SwordHit,
    Parry,           // detail: 1 when the arrow went into the parrier's quiver, 0 when it was sent back
    Dash,
    Explosion,
    PickupSpawned,   // a chest arrived
    PickupTaken,     // a chest opened: detail is the arrow kind, kArrowKindCount for a shield,
                     // kArrowKindCount + 1 for a quiver, or kArrowKindCount + 2 for wings
    Death,
    Jump,            // detail: 0 off the ground, 1 in the air, 2 off a wall, 3 a wing beat, 4 off a head
    Land,
    MonsterSpawned,
    MonsterWindup,
    MonsterStrike,
    StageCleared,
    StageStarted,
    // The level changed: detail is the WorldAction, direction the gravity
    // angle afterwards, and position the wall or platform that moved.
    WorldChanged,
    ArrowStuck,      // a player's arrow went into a wall: direction is how it flew
    ArrowCollected,  // seat picked up an arrow: detail is its kind
    ArrowCaught,     // seat caught an arrow out of the air with a dash: detail is its kind
    Stomp,           // seat came down on a head: detail is the combatant stomped on
    ShieldBroke,     // seat's shield took a hit: detail is whoever dealt it
    Respawn,         // seat came back in headhunters
    ArrowClash,      // two arrows met in the air: seat and detail are their owners
    DashJump,        // seat jumped out of a ground dash in its window
    // Monster `seat` took a hit and lived: detail is whoever dealt it,
    // direction the way it was thrown, amount the frames it is staggered.
    MonsterHurt,
    // Monster `seat` ran its lunge into a wall: amount is the frames it is dazed.
    MonsterDazed,
    // Seat came down on the head of someone dashing or a monster charging,
    // and the two were thrown apart unhurt: detail is the other.
    HeadClash,
};

struct FxEvent {
    Vec2 position;
    FxKind kind = FxKind::ArrowFired;
    std::uint8_t seat = 0;    // combatant id of whoever caused it
    std::uint8_t detail = 0;  // kind-specific: the victim's id, or an arrow or pickup kind
    std::uint8_t padding = 0;
    angle_t direction = 0;
    std::int16_t amount = 0;  // damage, where there is any
};

// More than a tick can plausibly produce; anything past it is dropped, since
// losing a spark is harmless and the state has to stay fixed-size.
inline constexpr int kMaxFxEvents = 64;

// Per-tick counters, cleared at the top of every tick. These exist so reward
// shaping and the HUD can observe what happened without diffing two snapshots.
struct TickEvents {
    std::int32_t damage_dealt[kMaxPlayers] = {};
    std::int32_t damage_taken[kMaxPlayers] = {};
    std::int32_t arrows_fired[kMaxPlayers] = {};
    std::int32_t arrows_parried[kMaxPlayers] = {};
    std::int32_t sword_hits[kMaxPlayers] = {};
    std::int32_t arrow_hits[kMaxPlayers] = {};
    std::int32_t swings_started[kMaxPlayers] = {};
    std::int32_t pickups_taken[kMaxPlayers] = {};
    std::int32_t kills[kMaxPlayers] = {};
    // PvM stages cleared this tick, counted for every seat in the party.
    std::int32_t stages_cleared[kMaxPlayers] = {};
    // Skill moves, counted so reward shaping can pay for them the way it
    // pays for a parry: a stomp that killed, an arrow caught out of the
    // air by a dash, and a dash-jump. Counters only; nothing reads them
    // in the simulation itself.
    std::int32_t stomps[kMaxPlayers] = {};
    std::int32_t catches[kMaxPlayers] = {};
    std::int32_t dash_jumps[kMaxPlayers] = {};

    std::int32_t fx_count = 0;
    FxEvent fx[kMaxFxEvents] = {};
};

struct GameState {
    std::uint32_t tick = 0;
    MatchPhase phase = MatchPhase::Playing;
    // The winning team, -1 for a draw or an unfinished match, kTeamMonsters
    // when the monsters win. In a free-for-all a team is a seat.
    std::int8_t winner = -1;
    std::uint16_t padding = 0;

    // The level as it stands now. It starts as the ruleset's and anything in
    // the match may change it, so the simulation reads it here and never from
    // the ruleset.
    World world;
    std::uint32_t world_padding = 0;  // PlayerState holds a 64-bit mask, so it starts on 8 bytes

    PlayerState players[kMaxPlayers];
    Arrow arrows[kMaxArrows];
    std::uint32_t arrow_cursor = 0;  // round-robin allocation hint

    Pickup pickups[kMaxPickups];
    // Counts down while no pickup is on the field; the next pair spawns at zero.
    std::int32_t pickup_timer = 0;

    // Headhunters: each seat's kills this round, less any of itself or a
    // teammate, and the frames until a fallen seat comes back. Kept out of
    // PlayerState, which a new life starts from zero.
    std::int32_t scores[kMaxPlayers] = {};
    std::int32_t respawn_timers[kMaxPlayers] = {};
    // The listed spawn each seat starts from. A free-for-all of three or
    // more draws them from the round's seed, so no seat keeps the best one
    // all match; otherwise seat N has spawn N.
    std::uint8_t spawn_slot[kMaxPlayers] = {};

    Monster monsters[kMaxMonsters];
    StageState stage;
    std::uint32_t stage_padding = 0;  // the Rng's state is 64-bit

    Rng rng;
    TickEvents events;
    std::uint32_t tail_padding = 0;

    [[nodiscard]] bool finished() const { return phase == MatchPhase::Finished; }

    // Order-sensitive digest of everything that affects future ticks. Used by
    // the determinism and rollback tests, and by netcode later to detect a
    // desync. Deliberately excludes TickEvents, which is output, not state.
    [[nodiscard]] std::uint64_t hash() const;
};

static_assert(std::is_trivially_copyable_v<GameState>, "snapshots are taken with memcpy");
static_assert(std::is_standard_layout_v<GameState>);

// No byte of the state is padding the compiler slipped in: every gap is a
// field above, so it starts at zero and stays there. Two states with the
// same fields have the same bytes, which is what lets a test compare
// snapshots with memcmp without depending on how they were zeroed. A new
// field that opens a gap fails here; fill it with a padding field.
static_assert(std::has_unique_object_representations_v<PlayerInput>);
static_assert(std::has_unique_object_representations_v<MonsterInput>);
static_assert(std::has_unique_object_representations_v<PlayerState>);
static_assert(std::has_unique_object_representations_v<Pickup>);
static_assert(std::has_unique_object_representations_v<Arrow>);
static_assert(std::has_unique_object_representations_v<Monster>);
static_assert(std::has_unique_object_representations_v<StageState>);
static_assert(std::has_unique_object_representations_v<FxEvent>);
static_assert(std::has_unique_object_representations_v<TickEvents>);
static_assert(std::has_unique_object_representations_v<GameState>);

// Places every player at their spawn point with full health and ammo, and
// sets up the first stage in PvM.
void game_state_reset(GameState& state, const GameConfig& config, std::uint64_t seed);

// Where `seat` starts this round: its listed spawn, as drawn at reset.
Vec2 seat_spawn(const GameState& state, const GameConfig& config, int seat);

// Restores one player to their spawn with `hp` health, as a fresh life.
void respawn_player(GameState& state, const GameConfig& config, int seat, std::int32_t hp);
// The same, at `position` rather than the seat's own spawn.
void respawn_player_at(GameState& state, const GameConfig& config, int seat, std::int32_t hp, const Vec2& position);

}  // namespace keyumi
