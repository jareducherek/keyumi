// Observation encoding and action decoding.
//
// Every seat is presented to the network from its own point of view: offsets
// to everything else are relative and wrapped, and other players are listed
// nearest first with a flag saying whether they are allies. A seat whose view
// is mirrored sees the world reflected left to right and has its actions
// reflected back, so in a duel the player spawning on the right believes it
// spawned on the left. A reflection keeps gravity pointing down, which a
// half-turn rotation would not, and it is exact integer negation.
//
// This file is the contract between C++ and the Python environment. Changing
// the layout invalidates every saved checkpoint, so kObservationSize is
// asserted against the field list in the tests and the .kmlp loader refuses a
// policy built for a different size.

#pragma once

#include <cstdint>

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"

namespace keyumi {

// Everyone else in the largest match, nearest first.
inline constexpr int kObservedPlayers = kMaxPlayers - 1;
// Nearest monsters, arrows, and both pickups. Beyond a handful, more bodies
// or projectiles are rarely what a decision hinges on.
inline constexpr int kObservedMonsters = 6;
inline constexpr int kObservedArrows = 8;
inline constexpr int kObservedPickups = kMaxPickups;
// Distance sensors fanned evenly around the player, reading walls, solid
// arena edges, and platform tops.
inline constexpr int kWallRays = 16;
inline constexpr int kWallRayRange = 12;  // world units

inline constexpr int kSelfFeatures = 33;
inline constexpr int kPlayerFeatures = 31;
inline constexpr int kMonsterFeatures = 14;
inline constexpr int kArrowFeatures = 14;
inline constexpr int kPickupFeatures = 7;
// Gravity and topology as they stand, since either can change mid-round, and
// the next change while it is being telegraphed.
inline constexpr int kWorldFeatures = 9;
inline constexpr int kGlobalFeatures = 8;
// Gravity strengths are written as a fraction of this, in units per second
// squared; the shipped platforming modes sit around 30.
inline constexpr int kGravityScale = 40;

inline constexpr int kObservationSize = kSelfFeatures + kPlayerFeatures * kObservedPlayers +
                                        kMonsterFeatures * kObservedMonsters + kArrowFeatures * kObservedArrows +
                                        kPickupFeatures * kObservedPickups + kWallRays + kWorldFeatures +
                                        kGlobalFeatures;

// Policies aim on a coarse grid; humans keep the full 16-bit resolution from
// the mouse. 64 directions sit 5.6 degrees apart, fine enough that aim is not
// the limiting factor on a policy's skill.
inline constexpr std::uint32_t kAimBuckets = 64;

// MultiDiscrete([9, 64, 2, 2, 2, 2]): move direction with idle, aim bucket,
// swing, shoot, dash, jump.
//
// The shoot component is a hold, not a trigger. Holding it draws the bow and
// the frame it goes low is the release, so a policy chooses draw strength the
// same way a player does: by deciding when to let go. Jump is also a hold:
// the frame it goes high jumps, and letting go early cuts the jump short.
inline constexpr int kActionComponents = 6;
inline constexpr std::int32_t kActionSizes[kActionComponents] = {9, static_cast<std::int32_t>(kAimBuckets), 2, 2,
                                                                 2, 2};

// Per-tick counters handed to Python so reward shaping can live there and be
// iterated on without recompiling.
enum EventChannel : int {
    kEventDamageDealt = 0,
    kEventDamageTaken,
    kEventArrowsFired,
    kEventArrowsParried,
    kEventSwordHits,
    kEventArrowHits,
    kEventSwingsStarted,
    kEventPickupsTaken,
    kEventKills,
    kEventStagesCleared,
    kEventStomps,
    kEventCatches,
    kEventDashJumps,
    kEventChannelCount,
};

// Whether `seat` sees the world reflected left to right: as configured, or by
// default when its spawn point is right of center.
bool observation_mirrored(const GameConfig& config, int seat);

// Writes kObservationSize floats describing the match from `seat`'s point of
// view into `out`.
void encode_observation(const GameState& state, const GameConfig& config, int seat, float* out);

// Turns kActionComponents discrete values into a PlayerInput, undoing the
// mirror so the policy's "move right" means right in its own frame.
PlayerInput decode_action(const std::int32_t* action, int seat, const GameConfig& config);

// The inverse: expresses a PlayerInput as discrete action indices in `seat`'s
// own frame. Lets a hand-written policy or a recorded human drive the same
// batched path a network does. Aim is snapped to the nearest bucket, so this
// round-trips exactly for anything decode_action produced and approximately
// for full-resolution mouse aim.
void encode_action(const PlayerInput& input, int seat, const GameConfig& config, std::int32_t* action);

// Copies this tick's counters for `seat` into `out` (kEventChannelCount ints).
void copy_events(const GameState& state, int seat, std::int32_t* out);

}  // namespace keyumi
