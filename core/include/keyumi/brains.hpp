// Monster brains: what decides a monster's MonsterInput each frame.
//
// A brain is anything that looks at the match and answers "where do I go,
// where do I face, what do I use". The simulation never runs one; whoever
// hosts the match does, then hands the answers to simulate_tick. That is
// what lets a trained policy and a hand-written behavior be swapped for any
// monster kind without the simulation knowing the difference.
//
// The built-in scripted brains are utility AI plus steering. Each ready
// ability is scored by whether the target is in its range band, and the
// best one is used. Movement blends a few weighted urges - close to the
// preferred range, circle the target, spread from packmates, flank, dodge
// incoming shots, back off while abilities cool down, flee when hurt - and
// the kind's brain preset sets the weights. Walkers under gravity also find
// their way up: to a ledge between them and a target overhead, then a jump. Twenty monster kinds therefore
// need a handful of presets and no code of their own.
//
// Scripted brains are pure functions of the game state: what they need to
// remember lives in the Monster's memory, written back through
// MonsterInput, and their randomness is derived from the state. Running one
// again during a rollback, or on another machine, gives the same answer.

#pragma once

#include "keyumi/config.hpp"
#include "keyumi/game_state.hpp"

namespace keyumi {

class IMonsterBrain {
public:
    virtual ~IMonsterBrain() = default;

    // Decides for the monster in `slot`, which is active.
    virtual MonsterInput think(const GameState& state, const GameConfig& config, int slot) = 0;
};

// Why an ability slot was or was not picked this frame.
enum class AbilityVerdict : std::uint8_t {
    Chosen,     // started, or would have been had the monster been free
    Ready,      // usable, but another slot scored higher
    Cooling,    // still on cooldown
    TooClose,   // target nearer than the range band
    TooFar,     // target beyond the range band
    NoLine,     // a wall is in the way of the shot or the charge, or a charge's target is not on its level
    AtCap,      // a summon with as many allies out as it allows
};

// What a scripted brain was thinking, for a debug overlay. Filled in on
// request and never read by the simulation.
struct BrainTrace {
    int target = -1;     // seat, or -1 with nobody to fight
    fx edge = 0;         // surface-to-surface distance to the target
    fx preferred = 0;    // the distance it was trying to hold
    Vec2 move;           // the heading it asked for
    angle_t aim = 0;
    int ability = 0;     // the slot it chose, 1-based, or 0
    int ability_count = 0;
    AbilityVerdict verdicts[kMaxMonsterAbilities] = {};
    bool backing_off = false;  // waiting out its cooldowns at a distance
    bool fleeing = false;      // hurt past its flee threshold
    bool dodging = false;      // stepping off an incoming shot
    bool staggered = false;    // stunned by a hit or a wall
    bool dropping = false;     // through the ledge underfoot, toward a target below
    int ledge = 0;             // climbing onto: platform n as n + 1, wall n as -(n + 1), or 0
    Vec2 ledge_at;             // the point on it it is making for
};

// The built-in behavior for the monster in `slot`, chosen by its kind's
// brain preset. Pass `trace` to see why it decided what it did.
MonsterInput scripted_brain(const GameState& state, const GameConfig& config, int slot, BrainTrace* trace = nullptr);

// Fills `out` (kMaxMonsters entries) for every active monster:
// `overrides[kind]` when given and set, the scripted brain otherwise. Free
// slots get an empty input.
void think_monsters(const GameState& state, const GameConfig& config, MonsterInput* out,
                    IMonsterBrain* const* overrides = nullptr);

}  // namespace keyumi
