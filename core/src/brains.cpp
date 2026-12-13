#include "keyumi/brains.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>

#include "keyumi/simulation.hpp"

// Brains decide for the host and for every replay of the match, so they hold
// to the tick's rule: constants through fx_lit, never a double at run time.
#if defined(__GNUC__)
#pragma GCC poison fx_from_double fx_from_double_saturating
#endif

namespace keyumi {
namespace {

// What a scripted brain keeps in Monster::memory between frames.
enum MemorySlot : int {
    kMemoryTarget = 0,       // committed target's seat plus one, or 0
    kMemoryCommit = 1,       // frames before it will consider switching
    kMemoryStrafe = 2,       // which way it circles: +1 or -1
    kMemoryStrafeTimer = 3,  // frames before it changes its mind about that
    kMemoryLedge = 4,        // the ledge it is climbing onto: platform n as n + 1, wall n as -(n + 1), or 0
    kMemoryLedgeTimer = 5,   // frames before it reconsiders which
    kMemoryDetour = 6,       // on foot, going the other way round a wall: +1 or -1 along the floor
    kMemoryDetourTimer = 7,  // frames left of that
};

constexpr int kCommitFrames = 45;

// How a preset weighs its urges. Weights are Q16.16; one is a full-strength
// pull in that direction.
struct Temperament {
    fx approach = 0;    // toward or away from the preferred range
    fx orbit = 0;       // circling the target
    fx separation = 0;  // spacing from packmates
    fx dodge = 0;       // stepping off the line of an incoming shot
    fx flank = 0;       // arriving from an angle around the target
    bool hit_and_run = false;  // backs off while its attacks cool down
    bool stays_back = false;   // keeps its allies between it and the target
    bool grudge = false;       // prefers whoever hurt it last
    bool weak_first = false;   // prefers the target with the least health
};

Temperament temperament_of(std::int32_t preset) {
    const fx one = kFxOne;
    Temperament t;
    switch (preset) {
        case kBrainSkirmisher:
            t.approach = one;
            t.orbit = fx_lit(0.7);
            t.separation = fx_lit(0.6);
            t.dodge = one;
            t.hit_and_run = true;
            t.weak_first = true;
            break;
        case kBrainSwarm:
            t.approach = one;
            t.orbit = fx_lit(0.25);
            t.separation = one;
            t.dodge = fx_lit(0.3);
            t.flank = one;
            t.grudge = true;
            break;
        case kBrainSniper:
            t.approach = one;
            t.orbit = fx_lit(0.5);
            t.separation = fx_lit(0.5);
            t.dodge = fx_lit(0.7);
            break;
        case kBrainTurret: break;
        case kBrainSupport:
            t.approach = fx_lit(0.8);
            t.orbit = fx_lit(0.35);
            t.separation = fx_lit(0.7);
            t.dodge = fx_lit(0.5);
            t.stays_back = true;
            break;
        case kBrainBrute:
        default:
            t.approach = one;
            t.separation = fx_lit(0.6);
            t.grudge = true;
            break;
    }
    return t;
}

// Randomness as a pure function of the state, so a brain run twice on the
// same frame - during a rollback, or on another peer - decides the same way.
std::uint32_t noise(const GameState& state, int slot, std::uint64_t salt) {
    std::uint64_t x = state.rng.state ^ (static_cast<std::uint64_t>(state.tick) << 20) ^
                      (static_cast<std::uint64_t>(slot) << 8) ^ (salt * 0x9e3779b97f4a7c15ULL);
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return static_cast<std::uint32_t>(x >> 32);
}

// Where to point so something launched at `speed` and falling under
// `gravity` arrives on a moving target: lead by the flight time, then raise
// the aim by how far it drops over it.
Vec2 lead_shot(const Vec2& to_target, const Vec2& target_velocity, fx speed, fx gravity, const World& world) {
    if (speed <= 0) return to_target;
    const Vec2 rise = -world.down();
    Vec2 aim = to_target;
    for (int pass = 0; pass < 2; ++pass) {
        const fx flight = fx_div(aim.length(), speed);
        aim = to_target + target_velocity.scaled(flight);
        if (gravity == 0) continue;
        const fx drop = fx_mul(fx_mul(gravity, fx_mul(flight, flight)), kFxHalf);
        aim += rise.scaled(drop);
    }
    return aim;
}

// How far above or below the monster the target is, along gravity.
fx height_of(const Vec2& offset, const World& world) { return -offset.dot(world.down()); }

struct Target {
    int seat = -1;
    Vec2 offset;    // from the monster to the target, wrapped
    fx edge = 0;    // roughly how far apart the two bodies' surfaces are
};

Target choose_target(const GameState& state, const GameConfig& config, const Monster& monster,
                     const Temperament& temperament, MonsterInput& input) {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const fx my_reach = shape_bounding_radius(kind.body());
    const int committed = monster.memory[kMemoryTarget] - 1;

    int best = -1;
    std::int64_t best_score = std::numeric_limits<std::int64_t>::max();
    bool committed_valid = false;
    for (int seat = 0; seat < config.party_size(); ++seat) {
        const PlayerState& player = state.players[seat];
        if (player.present == 0 || player.alive == 0) continue;
        const Vec2 offset = shortest_delta(monster.position, player.position, state.world);
        const std::int64_t distance_sq = offset.length_sq();

        // Out of sight is out of mind, except for a target already engaged,
        // which it follows a little further.
        if (kind.aggro_range > 0) {
            const fx limit = seat == committed ? fx_mul(kind.aggro_range, fx_lit(1.5)) : kind.aggro_range;
            if (distance_sq > fx_sq(limit)) continue;
        }
        if (seat == committed) committed_valid = true;

        std::int64_t score = distance_sq >> 8;
        if (temperament.weak_first) {
            const PlayerRules& rules = config.player(seat);
            const std::int64_t health = rules.max_hp > 0 ? (100 * player.hp) / rules.max_hp : 100;
            score = score * (100 + health) / 200;
        }
        if (temperament.grudge && monster.last_attacker == seat) score = score * 3 / 5;
        if (score < best_score) {
            best_score = score;
            best = seat;
        }
    }

    // Stick with a committed target for a while, so a pack does not dither
    // every time two players are nearly the same distance away.
    int chosen = best;
    if (committed_valid && monster.memory[kMemoryCommit] > 0) {
        chosen = committed;
        input.memory[kMemoryCommit] = monster.memory[kMemoryCommit] - 1;
    } else if (best >= 0) {
        input.memory[kMemoryCommit] = best == committed ? 0 : kCommitFrames;
    }
    input.memory[kMemoryTarget] = chosen + 1;

    Target target;
    target.seat = chosen;
    if (chosen < 0) return target;
    target.offset = shortest_delta(monster.position, state.players[chosen].position, state.world);
    target.edge = fx_max(0, shape_distance(config.player(chosen).body(), -target.offset) - my_reach);
    return target;
}

// The best ability to start now, 1-based, or 0. Summons come first while
// there is room for more; otherwise the hardest-hitting ability whose range
// band the target is in, with a clear line for anything that shoots.
int choose_ability(const GameState& state, const GameConfig& config, const Monster& monster, int slot,
                   const Target& target, AbilityVerdict* verdicts) {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    int best = 0;
    std::int32_t best_score = 0;
    for (int i = 0; i < kind.ability_count; ++i) {
        AbilityVerdict& verdict = verdicts[i];
        if (monster.cooldowns[i] > 0) {
            verdict = AbilityVerdict::Cooling;
            continue;
        }
        const AbilityRules& ability = config.ability_of(kind, i);
        std::int32_t score = 0;
        if (ability.type == kAbilitySummon) {
            if (ability.summon_kind < 0 || summons_alive(state, slot, ability.summon_kind) >= ability.summon_cap) {
                verdict = AbilityVerdict::AtCap;
                continue;
            }
            if (target.edge > ability.range_max) {
                verdict = AbilityVerdict::TooFar;
                continue;
            }
            score = 1000;
        } else {
            if (target.edge < ability.range_min) {
                verdict = AbilityVerdict::TooClose;
                continue;
            }
            if (target.edge > ability.range_max) {
                verdict = AbilityVerdict::TooFar;
                continue;
            }
            if (ability.type == kAbilityProjectile &&
                wall_blocks(monster.position, state.players[target.seat].position, config.arrow_radius, state.world)) {
                verdict = AbilityVerdict::NoLine;
                continue;
            }
            // A charge along the floor wants its target on the floor with it
            // and nothing in between; a leap arcs over what is in the way.
            if (ability.type == kAbilityLunge && ability.lunge != kLungeLeap) {
                const bool level = !state.world.platforming() || ability.lunge == kLungeStraight ||
                                   fx_abs(height_of(target.offset, state.world)) <= fx_lit(1.2);
                if (!level || wall_blocks(monster.position, state.players[target.seat].position,
                                          fx_mul(shape_bounding_radius(kind.body()), fx_lit(0.6)), state.world)) {
                    verdict = AbilityVerdict::NoLine;
                    continue;
                }
            }
            score = ability.damage * std::max(ability.count, 1) + 1;
        }
        verdict = AbilityVerdict::Ready;
        if (score > best_score) {
            best_score = score;
            best = i + 1;
        }
    }
    if (best > 0) verdicts[best - 1] = AbilityVerdict::Chosen;
    return best;
}

// Edge-to-edge distance the kind tries to hold from its target.
fx preferred_distance(const GameConfig& config, const Monster& monster, const Temperament& temperament,
                      bool& backing_off, bool& fleeing) {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    fx preferred = kind.preferred_range;
    bool all_cooling = kind.ability_count > 0;
    if (preferred <= 0) {
        for (int i = 0; i < kind.ability_count; ++i) {
            const AbilityRules& ability = config.ability_of(kind, i);
            if (ability.type == kAbilitySummon) continue;
            const fx band = ability.type == kAbilityProjectile
                                ? fx_mul(ability.range_min + ability.range_max, fx_lit(0.45))
                                : fx_mul(ability.range_max, fx_lit(0.6));
            preferred = fx_max(preferred, band);
        }
    }
    for (int i = 0; i < kind.ability_count; ++i) {
        const AbilityRules& ability = config.ability_of(kind, i);
        if (ability.type != kAbilitySummon && monster.cooldowns[i] == 0) all_cooling = false;
    }
    backing_off = temperament.hit_and_run && all_cooling;
    if (backing_off) preferred += fx_from_int(3);
    fleeing = kind.flee_health > 0 && monster.hp < fx_floor_int(fx_mul(fx_from_int(kind.full_health()), kind.flee_health));
    if (fleeing) preferred = fx_max(preferred, fx_from_int(12));
    return preferred;
}

// The nearest player arrow on course to pass close by within a short
// horizon, as a sidestep direction, or zero.
Vec2 dodge_direction(const GameState& state, const GameConfig& config, const Monster& monster, int slot) {
    const fx margin = shape_bounding_radius(config.monster_kinds[monster.kind].body()) + fx_lit(0.5);
    const int id = kMonsterIdBase + slot;
    std::int64_t nearest = std::numeric_limits<std::int64_t>::max();
    Vec2 sidestep;
    for (const Arrow& arrow : state.arrows) {
        if (arrow.active == 0 || !can_hurt(config, arrow.owner, id)) continue;
        const Vec2 from = shortest_delta(monster.position, arrow.position, state.world);
        const Vec2 path = per_tick(arrow.velocity).scaled(fx_from_int(18));
        if (from.dot(path) >= 0) continue;  // moving away
        if (distance_sq_point_segment(Vec2(), from, from + path) > fx_sq(margin)) continue;
        const std::int64_t distance = from.length_sq();
        if (distance >= nearest) continue;
        nearest = distance;
        // Step off the line on whichever side the monster already is.
        const Vec2 across(-path.y, path.x);
        const fx side = across.dot(-from);
        sidestep = (side >= 0 ? across : -across).normalized();
    }
    return sidestep;
}

// ---- Climbing ------------------------------------------------------------------

// A surface a walker could jump up onto: the top of a ledge or of a wall,
// measured from the monster: `height` above its feet along up, and `from`
// to `to` along the floor.
struct Ledge {
    int code = 0;  // platform n as n + 1, wall n as -(n + 1), 0 for none
    fx height = 0;
    fx from = 0;
    fx to = 0;
    bool solid = false;  // a wall's top: jumped onto from beside it, not up through it
};

// How far a shape reaches from its center along an axis-aligned direction.
fx extent_along(const Shape& shape, const Vec2& axis) {
    return fx_mul(fx_abs(axis.x), shape_extent(shape, 0)) + fx_mul(fx_abs(axis.y), shape_extent(shape, 1));
}

bool ledge_at(const World& world, const Vec2& position, fx feet, int code, Ledge& out) {
    const Vec2 up = -world.down();
    const Vec2 across(up.y, -up.x);
    out = Ledge{};
    if (code > 0 && code <= world.platform_count) {
        const Platform& platform = world.platforms[code - 1];
        // Only a ledge lying across gravity can be stood on.
        const Vec2 axis = platform.vertical != 0 ? Vec2(0, kFxOne) : Vec2(kFxOne, 0);
        if (fx_abs(axis.dot(across)) < fx_lit(0.9)) return false;
        const Vec2 offset = shortest_delta(position, platform.center, world);
        out.height = offset.dot(up) + feet;
        out.from = offset.dot(across) - platform.half_width;
        out.to = offset.dot(across) + platform.half_width;
    } else if (code < 0 && -code <= world.wall_count) {
        const WallBox& wall = world.walls[-code - 1];
        const Vec2 offset = shortest_delta(position, wall.center, world);
        const fx half_up = fx_mul(fx_abs(up.x), wall.half.x) + fx_mul(fx_abs(up.y), wall.half.y);
        const fx half_across = fx_mul(fx_abs(across.x), wall.half.x) + fx_mul(fx_abs(across.y), wall.half.y);
        out.height = offset.dot(up) + half_up + feet;
        out.from = offset.dot(across) - half_across;
        out.to = offset.dot(across) + half_across;
        out.solid = true;
    } else {
        return false;
    }
    out.code = code;
    return true;
}

// The ledge that best brings a walker up toward a target `goal` above its
// feet: one a jump of `apex` reaches, not past the target, nearest the
// target's height and then nearest along the floor, keeping the one it was
// already going for unless another is clearly better.
Ledge choose_ledge(const World& world, const Vec2& position, fx feet, fx apex, fx goal, int committed) {
    Ledge best;
    std::int64_t best_score = std::numeric_limits<std::int64_t>::max();
    const auto consider = [&](int code) {
        Ledge ledge;
        if (!ledge_at(world, position, feet, code, ledge)) return;
        if (ledge.height < fx_lit(0.5) || ledge.height > apex || ledge.height > goal + kFxOne) return;
        const fx gap = ledge.from > 0 ? ledge.from : (ledge.to < 0 ? -ledge.to : 0);
        if (gap > fx_from_int(8)) return;
        std::int64_t score = static_cast<std::int64_t>(fx_abs(goal - ledge.height)) + gap / 2;
        if (code == committed) score -= fx_lit(0.75);
        if (score < best_score) {
            best_score = score;
            best = ledge;
        }
    };
    for (int i = 0; i < world.platform_count && i < kMaxPlatforms; ++i) consider(i + 1);
    for (int i = 0; i < world.wall_count && i < kMaxWalls; ++i) consider(-(i + 1));
    return best;
}

// How high a standing jump carries a walker's feet, with a margin.
fx jump_height(const MonsterRules& kind, const World& world) {
    if (world.gravity_player <= 0 || kind.jump_speed <= 0) return 0;
    return fx_mul(fx_div(fx_mul(kind.jump_speed, kind.jump_speed), world.gravity_player * 2), fx_lit(0.85));
}

// True when a walker stands on a one-way ledge it could drop through.
bool on_ledge(const World& world, const Vec2& position, fx feet) {
    for (int i = 0; i < world.platform_count && i < kMaxPlatforms; ++i) {
        Ledge ledge;
        if (!ledge_at(world, position, feet, i + 1, ledge)) continue;
        if (fx_abs(ledge.height) <= fx_lit(0.25) && ledge.from <= 0 && ledge.to >= 0) return true;
    }
    return false;
}

enum class Climb {
    None,         // the target is not far above
    Climbing,     // making for a ledge, or jumping onto one
    Unreachable,  // far above, with no ledge in reach: it has to find another way
};

// Walking and jumping toward a target higher up, by way of a ledge: under one
// to jump up through it, or beside a wall to jump up onto it. Sets the move
// and the jump while it has somewhere to climb to.
Climb climb(const GameState& state, const GameConfig& config, const Monster& monster, const Target& target,
            MonsterInput& input, BrainTrace& trace) {
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    const World& world = state.world;
    const Vec2 up = -world.down();
    const Vec2 across(up.y, -up.x);
    const fx feet = extent_along(kind.body(), up);
    const fx goal = target.offset.dot(up) + feet - extent_along(config.player(target.seat).body(), up);

    // Below: through the ledge underfoot if there is one; otherwise the
    // ordinary approach walks off an edge.
    if (goal < -fx_lit(1.5)) {
        input.memory[kMemoryLedge] = 0;
        if (monster.grounded != 0 && on_ledge(world, monster.position, feet)) {
            input.drop = 1;
            trace.dropping = true;
        }
        return Climb::None;
    }
    if (goal <= fx_lit(1.5) || world.gravity_player <= 0) {
        input.memory[kMemoryLedge] = 0;
        return Climb::None;
    }

    const fx apex = jump_height(kind, world);
    Ledge ledge;
    const int committed = input.memory[kMemoryLedge];
    if (committed != 0 && input.memory[kMemoryLedgeTimer] > 0 &&
        ledge_at(world, monster.position, feet, committed, ledge) && ledge.height > fx_lit(0.3) &&
        (monster.grounded == 0 || ledge.height <= apex)) {
        --input.memory[kMemoryLedgeTimer];
    } else {
        ledge = choose_ledge(world, monster.position, feet, apex, goal, committed);
        input.memory[kMemoryLedge] = ledge.code;
        input.memory[kMemoryLedgeTimer] = 60;
    }
    if (ledge.code == 0) {
        // Nothing to climb: down through the ledge underfoot is another way
        // round, in a level that wraps or has stairs elsewhere.
        if (monster.grounded != 0 && on_ledge(world, monster.position, feet)) {
            input.drop = 1;
            trace.dropping = true;
        }
        return Climb::Unreachable;
    }

    const fx center = (ledge.from + ledge.to) / 2;
    trace.ledge = ledge.code;
    trace.ledge_at = monster.position + up.scaled(ledge.height - feet) +
                     across.scaled(std::clamp<fx>(0, ledge.from, ledge.to));
    if (monster.grounded == 0) {
        // In the air: drift over its top.
        if (fx_abs(center) > fx_lit(0.2)) input.move = across.scaled(center > 0 ? kFxOne : -kFxOne);
        return Climb::Climbing;
    }
    fx spot = 0;
    if (!ledge.solid) {
        const fx inset = fx_min(fx_lit(0.4), (ledge.to - ledge.from) / 2);
        spot = std::clamp<fx>(0, ledge.from + inset, ledge.to - inset);
    } else {
        const fx clear = shape_bounding_radius(kind.body()) + fx_lit(0.3);
        spot = fx_abs(ledge.from) < fx_abs(ledge.to) ? ledge.from - clear : ledge.to + clear;
    }
    if (fx_abs(spot) > fx_lit(0.3)) {
        input.move = across.scaled(spot > 0 ? kFxOne : -kFxOne);
    } else {
        input.jump = 1;
        input.move = across.scaled(fx_mul(center > 0 ? kFxOne : -kFxOne, fx_lit(0.6)));
    }
    return Climb::Climbing;
}

// What one monster's thinking works from on one frame, shared by the steps
// think takes in turn. The steps write the decision into `input` and why into
// `trace`.
struct Mind {
    const GameState& state;
    const GameConfig& config;
    int slot;
    const Monster& monster;
    const MonsterRules& kind;
    Temperament temperament;
    // On its feet under gravity, circling a target is only ever pacing along
    // the floor, so it does less of it and changes its mind less often.
    bool on_foot;
    Vec2 floor_axis;  // the way along the floor, across gravity
    fx reach;         // the body's bounding radius
    MonsterInput& input;
    BrainTrace& trace;
};

// A circling direction per monster, changed every second or so, or every
// few on foot.
void update_strafe(Mind& mind) {
    MonsterInput& input = mind.input;
    if (input.memory[kMemoryStrafe] == 0) input.memory[kMemoryStrafe] = (mind.slot & 1) != 0 ? 1 : -1;
    if (--input.memory[kMemoryStrafeTimer] <= 0) {
        input.memory[kMemoryStrafe] = -input.memory[kMemoryStrafe];
        input.memory[kMemoryStrafeTimer] = mind.on_foot
                                               ? 120 + static_cast<std::int32_t>(noise(mind.state, mind.slot, 1) % 120)
                                               : 45 + static_cast<std::int32_t>(noise(mind.state, mind.slot, 1) % 60);
    }
}

// Which ability to start and where to face for it. Returns the ability the
// aim is for, 1-based: the one starting now or the one already under way, or
// 0 for none.
int choose_and_aim(Mind& mind, const Target& target) {
    const GameState& state = mind.state;
    const Monster& monster = mind.monster;
    MonsterInput& input = mind.input;
    const PlayerState& prey = state.players[target.seat];

    const int ability = choose_ability(state, mind.config, monster, mind.slot, target, mind.trace.verdicts);
    mind.trace.ability = ability;
    Vec2 aim_at = target.offset;
    const int aimed = ability > 0 ? ability : monster.ability;
    if (aimed > 0) {
        const AbilityRules& rules = mind.config.ability_of(mind.kind, aimed - 1);
        if (rules.type == kAbilityProjectile) {
            aim_at = lead_shot(target.offset, prey.velocity, rules.speed, state.world.gravity_arrow, state.world);
        } else if (rules.type == kAbilityLunge && rules.lunge == kLungeLeap && state.world.platforming()) {
            aim_at = lead_shot(target.offset, prey.velocity, rules.speed, state.world.gravity_player, state.world);
        }
    }
    input.aim = angle_from_vec(aim_at);
    // On foot, it keeps facing the way it does until the target is clearly on
    // its other side, rather than turning about whenever a jump passes overhead.
    if (aimed == 0 && mind.on_foot) {
        const fx beside = target.offset.dot(mind.floor_axis);
        const fx side = vec_from_angle(monster.facing).dot(mind.floor_axis);
        const fx margin = fx_lit(0.75);
        if ((side > 0 && beside < 0 && beside > -margin) || (side < 0 && beside > 0 && beside < margin)) {
            input.aim = monster.facing;
        }
    }
    mind.trace.aim = input.aim;
    if (monster.phase == MonsterPhase::Idle) input.ability = static_cast<std::uint8_t>(ability);
    return aimed;
}

// Where its urges pull it, by its temperament: toward a band around its
// preferred range, around the target, out to its own angle in a pack, behind
// its allies, apart from its packmates, and off the line of a shot.
Vec2 desired_heading(Mind& mind, const Target& target, int aimed) {
    const GameState& state = mind.state;
    const GameConfig& config = mind.config;
    const Monster& monster = mind.monster;
    const Temperament& temperament = mind.temperament;
    const PlayerState& prey = state.players[target.seat];
    const int slot = mind.slot;

    const Vec2 forward = target.offset.normalized();
    const Vec2 sideways = Vec2(-forward.y, forward.x).scaled(fx_from_int(mind.input.memory[kMemoryStrafe]));
    const fx preferred = preferred_distance(config, monster, temperament, mind.trace.backing_off, mind.trace.fleeing);
    mind.trace.preferred = preferred;
    Vec2 desired;

    // Close the gap or open it, toward a band around the preferred range.
    if (target.edge > fx_mul(preferred, fx_lit(1.15)) + fx_lit(0.2)) {
        desired += forward.scaled(temperament.approach);
    } else if (target.edge < fx_mul(preferred, fx_lit(0.75))) {
        desired -= forward.scaled(temperament.approach);
    }

    // A shooter without a clear line circles harder to find one; otherwise
    // one on foot only shuffles.
    fx orbit = mind.on_foot ? fx_mul(temperament.orbit, fx_lit(0.3)) : temperament.orbit;
    if (aimed == 0 && mind.kind.ability_count > 0 && target.edge <= preferred + fx_from_int(2) &&
        wall_blocks(monster.position, prey.position, config.arrow_radius, state.world)) {
        orbit = fx_max(temperament.orbit, fx_lit(0.8)) * 2;
    }
    desired += sideways.scaled(orbit);

    // A pack fans out: each member heads for its own angle around the
    // target rather than all arriving down the same line.
    if (temperament.flank > 0 && target.edge > fx_lit(0.5)) {
        const std::int32_t spread = ((slot % 5) - 2) * 4551;  // 25 degrees apart
        const angle_t around = static_cast<angle_t>(angle_from_vec(-target.offset) + spread);
        const Vec2 spot = target.offset + vec_from_angle(around, preferred + mind.reach);
        desired += spot.normalized().scaled(temperament.flank);
    }

    // Keep allies between itself and the target.
    if (temperament.stays_back) {
        Vec2 allies;
        int count = 0;
        for (int other = 0; other < kMaxMonsters; ++other) {
            if (other == slot || state.monsters[other].active == 0) continue;
            allies += shortest_delta(monster.position, state.monsters[other].position, state.world);
            ++count;
        }
        if (count > 0) {
            const Vec2 anchor(allies.x / count, allies.y / count);
            desired += (anchor - forward.scaled(fx_from_int(2))).normalized().scaled(fx_lit(0.6));
        }
    }

    // Spread out from packmates rather than stacking on one spot.
    for (int other = 0; other < kMaxMonsters; ++other) {
        if (other == slot || state.monsters[other].active == 0 || temperament.separation == 0) continue;
        const Monster& mate = state.monsters[other];
        const Vec2 away = shortest_delta(mate.position, monster.position, state.world);
        const fx gap = away.length() - mind.reach - shape_bounding_radius(config.monster_kinds[mate.kind].body());
        const fx comfort = fx_lit(0.8);
        if (gap >= comfort) continue;
        const fx strength = fx_div(comfort - fx_max(gap, 0), comfort);
        desired += (away.length_sq() > 0 ? away.normalized() : Vec2(kFxOne, 0))
                       .scaled(fx_mul(temperament.separation, strength));
    }

    if (temperament.dodge > 0) {
        const Vec2 sidestep = dodge_direction(state, config, monster, slot);
        mind.trace.dodging = sidestep.length_sq() > 0;
        desired += sidestep.scaled(fx_mul(temperament.dodge, fx_lit(1.5)));
    }
    return desired;
}

// On foot: a wall just ahead along the floor, going one way or the other.
bool walled_along(const Mind& mind, int way) {
    const Vec2 position = mind.monster.position;
    const Vec2 step = mind.floor_axis.scaled(fx_from_int(way)).scaled(mind.reach + fx_lit(0.6));
    return wall_blocks(position, position + step, fx_mul(mind.reach, fx_lit(0.9)), mind.state.world);
}

// The heading with the walls in the way taken into account. Along the floor,
// a wall ahead is hopped when a jump clears it, and otherwise walked away
// from, the other way round, for a while; anywhere else it turns aside early
// rather than grinding along one.
Vec2 avoid_walls(Mind& mind, Vec2 desired) {
    const GameState& state = mind.state;
    const Monster& monster = mind.monster;
    const Vec2& floor_axis = mind.floor_axis;
    const fx my_reach = mind.reach;
    MonsterInput& input = mind.input;
    if (mind.on_foot) {
        const fx along = desired.dot(floor_axis);
        const fx body = fx_mul(my_reach, fx_lit(0.9));
        // A detour that has met a wall of its own is over.
        if (input.memory[kMemoryDetourTimer] > 0 && walled_along(mind, input.memory[kMemoryDetour])) {
            input.memory[kMemoryDetourTimer] = 0;
        }
        if (input.memory[kMemoryDetourTimer] > 0) {
            --input.memory[kMemoryDetourTimer];
            desired = floor_axis.scaled(fx_from_int(input.memory[kMemoryDetour]));
        } else if (along != 0) {
            const Vec2 step = floor_axis.scaled(fx_mul(along > 0 ? kFxOne : -kFxOne, my_reach + fx_lit(0.6)));
            if (walled_along(mind, along > 0 ? 1 : -1)) {
                const Vec2 lifted = monster.position - state.world.down().scaled(jump_height(mind.kind, state.world));
                const bool hop_clears = jump_height(mind.kind, state.world) > 0 &&
                                        !wall_blocks(monster.position, lifted, body, state.world) &&
                                        !wall_blocks(lifted, lifted + step, body, state.world);
                if (!hop_clears) {
                    input.memory[kMemoryDetour] = along > 0 ? -1 : 1;
                    input.memory[kMemoryDetourTimer] = 90;
                    input.memory[kMemoryStrafe] = input.memory[kMemoryDetour];
                    desired = floor_axis.scaled(fx_from_int(input.memory[kMemoryDetour]));
                }
            }
        }
    } else if (desired.length_sq() > 0) {
        const Vec2 ahead = desired.normalized().scaled(fx_lit(1.4));
        if (wall_blocks(monster.position, monster.position + ahead, fx_mul(my_reach, fx_lit(0.9)), state.world)) {
            const angle_t heading = angle_from_vec(desired);
            const int turn = input.memory[kMemoryStrafe];
            const angle_t aside = static_cast<angle_t>(heading + turn * static_cast<int>(kAngleQuarter / 2));
            const Vec2 option = vec_from_angle(aside);
            if (!wall_blocks(monster.position, monster.position + option.scaled(fx_lit(1.4)), my_reach, state.world)) {
                desired = option;
            } else {
                desired = vec_from_angle(static_cast<angle_t>(heading + turn * static_cast<int>(kAngleQuarter)));
            }
        }
    }
    return desired;
}

// Walkers under gravity climb toward a target overhead by way of the ledges,
// drop through one toward a target below, and hop a wall in the way. A
// hopper's every move is a jump, so it climbs the same way.
void climb_and_hop(Mind& mind, const Target& target) {
    const Monster& monster = mind.monster;
    const Vec2& floor_axis = mind.floor_axis;
    MonsterInput& input = mind.input;
    const Climb climbing = climb(mind.state, mind.config, monster, target, input, mind.trace);
    // Out of reach overhead, standing under the target gets it nowhere: it
    // walks on, off an edge or round to a way up.
    if (climbing == Climb::Unreachable && fx_abs(input.move.dot(floor_axis)) < fx_lit(0.5)) {
        if (walled_along(mind, input.memory[kMemoryStrafe])) input.memory[kMemoryStrafe] = -input.memory[kMemoryStrafe];
        input.move = floor_axis.scaled(fx_from_int(input.memory[kMemoryStrafe]));
    }
    if (climbing != Climb::Climbing && monster.grounded != 0 && mind.kind.locomotion == kLocomotionWalk) {
        const fx side = input.move.dot(floor_axis) >= 0 ? kFxOne : -kFxOne;
        const Vec2 step = floor_axis.scaled(fx_mul(side, mind.reach + fx_lit(0.6)));
        const bool walled = input.move.length_sq() > 0 &&
                            wall_blocks(monster.position, monster.position + step, fx_mul(mind.reach, fx_lit(0.9)),
                                        mind.state.world);
        input.jump = walled ? 1 : 0;
    }
}

MonsterInput think(const GameState& state, const GameConfig& config, int slot, BrainTrace& trace) {
    MonsterInput input;
    const Monster& monster = state.monsters[slot];
    if (monster.active == 0) return input;
    const MonsterRules& kind = config.monster_kinds[monster.kind];
    for (int i = 0; i < kBrainMemory; ++i) input.memory[i] = monster.memory[i];
    input.aim = monster.facing;
    trace.staggered = monster.stun > 0;
    Mind mind{state,
              config,
              slot,
              monster,
              kind,
              temperament_of(kind.brain),
              state.world.platforming() && (kind.locomotion == kLocomotionWalk || kind.locomotion == kLocomotionHop),
              Vec2(-state.world.down().y, state.world.down().x),
              shape_bounding_radius(kind.body()),
              input,
              trace};

    update_strafe(mind);

    const Target target = choose_target(state, config, monster, mind.temperament, input);
    trace.target = target.seat;
    trace.edge = target.edge;
    trace.ability_count = kind.ability_count;
    trace.aim = input.aim;
    if (target.seat < 0) return input;

    const int aimed = choose_and_aim(mind, target);
    if (kind.locomotion == kLocomotionStill) return input;

    const Vec2 desired = avoid_walls(mind, desired_heading(mind, target, aimed));
    // On foot only the part along the floor moves it; a little of that is
    // standing its ground, not stepping back and forth.
    const bool shuffling = mind.on_foot && fx_abs(desired.dot(mind.floor_axis)) < fx_lit(0.2);
    input.move = shuffling ? Vec2() : desired.clamped_length(kFxOne);

    if (mind.on_foot && kind.jump_speed > 0 && monster.phase == MonsterPhase::Idle) climb_and_hop(mind, target);
    trace.move = input.move;
    return input;
}

}  // namespace

MonsterInput scripted_brain(const GameState& state, const GameConfig& config, int slot, BrainTrace* trace) {
    BrainTrace local;
    const MonsterInput input = think(state, config, slot, trace != nullptr ? *trace : local);
    return input;
}

void think_monsters(const GameState& state, const GameConfig& config, MonsterInput* out,
                    IMonsterBrain* const* overrides) {
    for (int slot = 0; slot < kMaxMonsters; ++slot) {
        const Monster& monster = state.monsters[slot];
        if (monster.active == 0) {
            out[slot] = MonsterInput{};
            continue;
        }
        IMonsterBrain* brain = overrides != nullptr ? overrides[monster.kind] : nullptr;
        out[slot] = brain != nullptr ? brain->think(state, config, slot) : scripted_brain(state, config, slot);
    }
}

}  // namespace keyumi
