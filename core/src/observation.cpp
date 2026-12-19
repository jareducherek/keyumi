#include "keyumi/observation.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "keyumi/simulation.hpp"

namespace keyumi {
namespace {

// A reflection through the vertical axis. Negating x is exact, and so is the
// matching angle reflection, a -> 180 - a, so the mirror introduces no
// rounding at all. Both are their own inverse.
constexpr Vec2 orient(const Vec2& value, bool mirrored) { return mirrored ? Vec2(-value.x, value.y) : value; }

constexpr angle_t orient(angle_t value, bool mirrored) {
    return mirrored ? static_cast<angle_t>(kAngleHalf - value) : value;
}

// Serves both fixed-point and plain integer fields: the shared Q16.16 scale
// cancels, so a ratio of two fx values is the ratio of their raw integers.
float ratio(std::int32_t value, std::int32_t scale) {
    if (scale == 0) return 0.0f;
    return static_cast<float>(value) / static_cast<float>(scale);
}

float flag(bool value) { return value ? 1.0f : 0.0f; }

// MSVC lowers std::fmin and std::fmax to CRT calls, and wall sensing does
// dozens of them per ray. These keep the same NaN rule those calls use: a NaN
// operand is dropped, so a ray parallel to a slab still treats the slab edge
// as outside, as ray_distance does.
float quiet_min(float a, float b) {
    if (a != a) return b;
    if (b != b) return a;
    return b < a ? b : a;
}
float quiet_max(float a, float b) {
    if (a != a) return b;
    if (b != b) return a;
    return a < b ? b : a;
}

// A length in the vector's own fixed-point units. The simulation's
// fx_sqrt_q32 is exact but works a bit at a time, and an observation takes
// dozens of lengths that only ever become floats.
double magnitude(const Vec2& value) { return std::sqrt(static_cast<double>(value.length_sq())); }

float length_ratio(const Vec2& value, fx scale) {
    return scale == 0 ? 0.0f : static_cast<float>(magnitude(value) / static_cast<double>(scale));
}

// Writes a direction as a unit vector rather than a raw angle, so the network
// never has to learn that 0 and 65535 are adjacent.
void write_direction(float*& out, angle_t angle) {
    *out++ = fx_to_float(fx_cos(angle));
    *out++ = fx_to_float(fx_sin(angle));
}

void write_vec(float*& out, const Vec2& value, fx scale_x, fx scale_y) {
    *out++ = ratio(value.x, scale_x);
    *out++ = ratio(value.y, scale_y);
}

void write_sword_phase(float*& out, SwordPhase phase) {
    for (int i = 0; i < 4; ++i) *out++ = flag(static_cast<int>(phase) == i);
}

// Which special arrow is held, one-hot over the non-plain kinds, then how many
// are left. Three features.
void write_special(float*& out, const PlayerState& player, const GameConfig& config) {
    const bool held = player.special_ammo > 0;
    *out++ = flag(held && player.special_kind == ArrowKind::Ricochet);
    *out++ = flag(held && player.special_kind == ArrowKind::Explosive);
    *out++ = held ? ratio(player.special_ammo, std::max(config.pickup_charges, 1)) : 0.0f;
}

// What the player is carrying. A policy facing a bow-only opponent should not
// be waiting for a swing that can never come. Four features.
void write_loadout(float*& out, const PlayerRules& rules) {
    *out++ = flag(rules.has_sword != 0);
    *out++ = flag(rules.has_bow != 0);
    *out++ = flag(rules.has_dash != 0);
    *out++ = flag(rules.has_jump != 0);
}

void write_zeros(float*& out, int count) {
    for (int i = 0; i < count; ++i) *out++ = 0.0f;
}

template <typename T>
struct Nearest {
    const T* item = nullptr;
    int index = 0;
    std::int64_t key = 0;
};

// Sorted nearest first so slot order carries meaning instead of tracking
// whichever pool index happened to be free. Ties go to the lower index.
template <typename T, std::size_t N>
void sort_nearest(std::array<Nearest<T>, N>& items, int count) {
    std::sort(items.begin(), items.begin() + count, [](const Nearest<T>& a, const Nearest<T>& b) {
        return a.key != b.key ? a.key < b.key : a.index < b.index;
    });
}

// The sixteen wall sensors at once. ray_distance defines each one; this
// computes the same distances in floats, because sensing was most of what an
// observation cost: every ray against every wall in fixed point, four 64-bit
// divisions a pair. Here walls out of range are skipped and each remaining
// wall meets all sixteen rays in one loop the compiler vectorizes. A ray
// parallel to a slab has an infinite reciprocal, and fmin and fmax drop the
// NaN that makes on a slab's edge, so that edge counts as outside, as it does
// in ray_distance. Directions fan out in the observer's own frame.
void sense_walls(const Vec2& origin, bool mirrored, const World& world, float* out) {
    struct Fan {
        float x[kWallRays];
        float y[kWallRays];
        float inverse_x[kWallRays];
        float inverse_y[kWallRays];
    };
    static const std::array<Fan, 2> kFans = [] {
        std::array<Fan, 2> fans{};
        for (int side = 0; side < 2; ++side) {
            for (int ray = 0; ray < kWallRays; ++ray) {
                const auto local = static_cast<angle_t>(static_cast<std::uint32_t>(ray) * (kAngleSteps / kWallRays));
                const Vec2 direction = vec_from_angle(orient(local, side != 0));
                Fan& fan = fans[static_cast<std::size_t>(side)];
                fan.x[ray] = fx_to_float(direction.x);
                fan.y[ray] = fx_to_float(direction.y);
                fan.inverse_x[ray] = 1.0f / fan.x[ray];
                fan.inverse_y[ray] = 1.0f / fan.y[ray];
            }
        }
        return fans;
    }();
    const Fan& fan = kFans[mirrored ? 1 : 0];
    constexpr float kRange = static_cast<float>(kWallRayRange);

    float best[kWallRays];
    for (float& distance : best) distance = kRange;

    for (const WallBox& box : arena_walls(world)) {
        const Vec2 offset = shortest_delta(origin, box.center, world);
        const float center_x = fx_to_float(offset.x);
        const float center_y = fx_to_float(offset.y);
        const float half_x = fx_to_float(box.half.x);
        const float half_y = fx_to_float(box.half.y);
        const float gap_x = quiet_max(std::fabs(center_x) - half_x, 0.0f);
        const float gap_y = quiet_max(std::fabs(center_y) - half_y, 0.0f);
        if (gap_x * gap_x + gap_y * gap_y >= kRange * kRange) continue;

        const float low_x = center_x - half_x;
        const float high_x = center_x + half_x;
        const float low_y = center_y - half_y;
        const float high_y = center_y + half_y;
        for (int ray = 0; ray < kWallRays; ++ray) {
            const float a_x = low_x * fan.inverse_x[ray];
            const float b_x = high_x * fan.inverse_x[ray];
            const float a_y = low_y * fan.inverse_y[ray];
            const float b_y = high_y * fan.inverse_y[ray];
            const float enter = quiet_max(quiet_min(a_x, b_x), quiet_min(a_y, b_y));
            const float leave = quiet_min(quiet_max(a_x, b_x), quiet_max(a_y, b_y));
            const float distance = quiet_max(enter, 0.0f);
            best[ray] = enter <= leave && leave > 0.0f && distance < best[ray] ? distance : best[ray];
        }
    }

    // Solid arena edges, on axes that do not wrap.
    const auto edge = [&](fx position, fx half, const float* heading, const float* inverse) {
        const float ahead = quiet_max(fx_to_float(half - position), 0.0f);
        const float behind = quiet_max(fx_to_float(half + position), 0.0f);
        for (int ray = 0; ray < kWallRays; ++ray) {
            const float room = heading[ray] > 0.0f ? ahead : heading[ray] < 0.0f ? -behind : kRange;
            const float distance = heading[ray] != 0.0f ? room * inverse[ray] : kRange;
            best[ray] = quiet_min(best[ray], distance);
        }
    };
    if (world.wrap_x == 0) edge(origin.x, world.half_width, fan.x, fan.inverse_x);
    if (world.wrap_y == 0) edge(origin.y, world.half_height, fan.y, fan.inverse_y);

    // Platforms, either way through.
    for (const Platform& platform : arena_platforms(world)) {
        const bool vertical = platform.vertical != 0;
        const Vec2 offset = shortest_delta(origin, platform.center, world);
        const float rise = fx_to_float(vertical ? offset.x : offset.y);
        if (rise == 0.0f || std::fabs(rise) >= kRange) continue;
        const float shift = fx_to_float(vertical ? offset.y : offset.x);
        const float length = fx_to_float(platform.half_width);
        const bool wraps = (vertical ? world.wrap_y : world.wrap_x) != 0;
        const float half = fx_to_float(vertical ? world.half_height : world.half_width);
        const float* heading = vertical ? fan.x : fan.y;
        const float* inverse = vertical ? fan.inverse_x : fan.inverse_y;
        const float* sideways = vertical ? fan.y : fan.x;
        for (int ray = 0; ray < kWallRays; ++ray) {
            if (heading[ray] == 0.0f || (rise > 0.0f) != (heading[ray] > 0.0f)) continue;
            const float distance = rise * inverse[ray];
            if (distance >= best[ray]) continue;
            float across = sideways[ray] * distance - shift;
            while (wraps && half > 0.0f && across > half) across -= 2.0f * half;
            while (wraps && half > 0.0f && across < -half) across += 2.0f * half;
            if (std::fabs(across) <= length) best[ray] = distance;
        }
    }

    for (int ray = 0; ray < kWallRays; ++ray) out[ray] = best[ray] / kRange;
}

}  // namespace

bool observation_mirrored(const GameConfig& config, int seat) {
    const std::int32_t setting = config.player(seat).mirror_observation;
    if (setting >= 0) return setting != 0;
    return spawn_point(config, seat).x > 0;
}

namespace {

// What every part of an observation is measured against: the observer, in
// its own mirrored frame, and the scales its numbers are divided by.
struct Observer {
    const GameState& state;
    const GameConfig& config;
    int seat;
    bool mirrored;
    const PlayerState& self;
    const PlayerRules& rules;
    int team;
    fx arena_x;
    fx arena_y;
    fx speed;     // the observer's top running speed
    fx diagonal;  // corner to middle of the arena
    angle_t aim;  // the observer's, in its own frame
};

// Who else is in the match, for the global features at the end.
struct Census {
    int allies = 0;
    int allies_alive = 0;
    int enemies = 0;
    int enemies_alive = 0;
};

// ---- Self (33) --------------------------------------------------------------
void observe_self(const Observer& at, float*& cursor) {
    const PlayerState& self = at.self;
    const PlayerRules& rules = at.rules;
    write_vec(cursor, orient(self.position, at.mirrored), at.arena_x, at.arena_y);
    write_vec(cursor, orient(self.velocity, at.mirrored), at.speed, at.speed);
    write_direction(cursor, at.aim);
    *cursor++ = ratio(self.hp, rules.max_hp);
    *cursor++ = ratio(self.ammo, rules.bow_max_ammo);
    *cursor++ = ratio(self.bow_timer, rules.bow_cooldown);
    // Whether a jump now would be a dash-jump: on the ground, early in a dash.
    *cursor++ = flag(self.dash_timer > 0 && self.grounded != 0 &&
                     rules.dash_duration - self.dash_timer < rules.dash_jump_window);
    write_sword_phase(cursor, self.sword_phase);
    *cursor++ = ratio(self.sword_timer, rules.sword_total());
    *cursor++ = ratio(self.sword_lockout, rules.sword_cooldown);
    *cursor++ = ratio(self.dash_timer, rules.dash_duration);
    *cursor++ = ratio(self.dash_lockout, rules.dash_duration + rules.dash_cooldown);
    // Where the committed swing is pointing, which differs from current aim
    // once a swing has latched.
    write_direction(cursor, orient(self.sword_aim, at.mirrored));
    *cursor++ = flag(self.alive != 0);
    *cursor++ = flag(self.grounded != 0);
    write_special(cursor, self, at.config);
    write_loadout(cursor, rules);
    *cursor++ = ratio(self.air_jumps_left, std::max(rules.air_jumps, 1));
    *cursor++ = ratio(self.air_dashes_left, std::max(rules.air_dashes, 1));
    *cursor++ = flag(self.coyote_timer > 0);
    *cursor++ = flag(self.on_platform != 0);
}

// ---- Other players (31 each) ------------------------------------------------
// The living come before the fallen, then nearest first. Wrapped, so a player
// just across the seam reads as near rather than as an arena away.
Census observe_players(const Observer& at, float*& cursor) {
    const GameState& state = at.state;
    const GameConfig& config = at.config;
    Census census;
    std::array<Nearest<PlayerState>, kMaxPlayers> others{};
    int other_count = 0;
    for (int index = 0; index < config.active_players(); ++index) {
        if (index == at.seat) continue;
        const PlayerState& player = state.players[index];
        const bool ally = combatant_team(config, index) == at.team;
        (ally ? census.allies : census.enemies) += 1;
        if (player.alive != 0) (ally ? census.allies_alive : census.enemies_alive) += 1;
        const std::int64_t distance = shortest_delta(at.self.position, player.position, state.world).length_sq();
        // Dead players sort behind every living one.
        const std::int64_t key = player.alive != 0 ? distance : distance + (std::int64_t{1} << 60);
        others[static_cast<std::size_t>(other_count++)] = Nearest<PlayerState>{&player, index, key};
    }
    sort_nearest(others, other_count);

    for (int slot = 0; slot < kObservedPlayers; ++slot) {
        if (slot >= other_count) {
            write_zeros(cursor, kPlayerFeatures);
            continue;
        }
        const int index = others[static_cast<std::size_t>(slot)].index;
        const PlayerState& other = *others[static_cast<std::size_t>(slot)].item;
        const PlayerRules& other_rules = config.player(index);
        const Vec2 to_other = orient(shortest_delta(at.self.position, other.position, state.world), at.mirrored);
        const angle_t bearing = angle_from_vec(to_other);

        *cursor++ = 1.0f;  // occupied
        *cursor++ = combatant_team(config, index) == at.team ? 1.0f : -1.0f;
        write_vec(cursor, to_other, at.arena_x, at.arena_y);
        *cursor++ = length_ratio(to_other, at.diagonal);
        // Bearing relative to where this player is already aiming: the
        // quantity that decides whether a shot connects.
        write_direction(cursor, static_cast<angle_t>(bearing - at.aim));
        write_vec(cursor, orient(other.velocity, at.mirrored), at.speed, at.speed);
        const angle_t other_aim = orient(other.aim, at.mirrored);
        write_direction(cursor, other_aim);
        // How close they are to pointing at us, which is the tell for an
        // incoming shot.
        write_direction(cursor, static_cast<angle_t>(other_aim - angle_from_vec(-to_other)));
        *cursor++ = ratio(other.hp, other_rules.max_hp);
        *cursor++ = ratio(other.ammo, other_rules.bow_max_ammo);
        // A bow that can fire this frame: with shots instant, the tell is
        // whether one is ready.
        *cursor++ = flag(other_rules.has_bow != 0 && other.ammo > 0 && other.bow_timer == 0);
        write_sword_phase(cursor, other.sword_phase);
        *cursor++ = ratio(other.sword_timer, other_rules.sword_total());
        *cursor++ = ratio(other.dash_timer, other_rules.dash_duration);
        *cursor++ = flag(other.alive != 0);
        *cursor++ = flag(other.grounded != 0);
        // A loaded explosive is as much a tell as a drawn bow.
        write_special(cursor, other, config);
        write_loadout(cursor, other_rules);
    }
    return census;
}

// ---- Monsters (14 each) -----------------------------------------------------
void observe_monsters(const Observer& at, float*& cursor) {
    const GameState& state = at.state;
    const GameConfig& config = at.config;
    std::array<Nearest<Monster>, kMaxMonsters> monsters{};
    int monster_count = 0;
    for (int index = 0; index < kMaxMonsters; ++index) {
        const Monster& monster = state.monsters[index];
        if (monster.active == 0) continue;
        const std::int64_t distance = shortest_delta(at.self.position, monster.position, state.world).length_sq();
        monsters[static_cast<std::size_t>(monster_count++)] = Nearest<Monster>{&monster, index, distance};
    }
    sort_nearest(monsters, monster_count);

    for (int slot = 0; slot < kObservedMonsters; ++slot) {
        if (slot >= monster_count) {
            write_zeros(cursor, kMonsterFeatures);
            continue;
        }
        const Monster& monster = *monsters[static_cast<std::size_t>(slot)].item;
        const MonsterRules& kind = config.monster_kinds[monster.kind];
        const Vec2 offset = orient(shortest_delta(at.self.position, monster.position, state.world), at.mirrored);
        std::int32_t ability_frames = 1;
        bool ranged = false;
        for (int i = 0; i < kind.ability_count; ++i) {
            const AbilityRules& ability = config.ability_of(kind, i);
            ranged = ranged || ability.type == kAbilityProjectile;
            if (monster.ability == i + 1) ability_frames = std::max(ability.total(), 1);
        }

        *cursor++ = 1.0f;  // occupied
        write_vec(cursor, offset, at.arena_x, at.arena_y);
        *cursor++ = length_ratio(offset, at.diagonal);
        write_vec(cursor, orient(monster.velocity, at.mirrored), at.speed, at.speed);
        *cursor++ = ratio(monster.hp, std::max(kind.full_health(), 1));
        // The windup is the tell, as a swing's startup is for a player.
        *cursor++ = flag(monster.phase == MonsterPhase::Startup);
        *cursor++ = flag(monster.phase == MonsterPhase::Active);
        *cursor++ = flag(monster.phase == MonsterPhase::Recovery);
        *cursor++ = ratio(monster.timer, ability_frames);
        *cursor++ = flag(ranged);
        *cursor++ = fx_to_float(shape_bounding_radius(kind.body()));
        *cursor++ = flag(kind.flies());
    }
}

// ---- Arrows (14 each) -------------------------------------------------------
void observe_arrows(const Observer& at, float*& cursor) {
    const GameState& state = at.state;
    const GameConfig& config = at.config;
    std::array<Nearest<Arrow>, kMaxArrows> arrows{};
    int arrow_count = 0;
    for (int index = 0; index < kMaxArrows; ++index) {
        const Arrow& arrow = state.arrows[index];
        if (arrow.active == 0) continue;
        arrows[static_cast<std::size_t>(arrow_count++)] =
            Nearest<Arrow>{&arrow, index, shortest_delta(at.self.position, arrow.position, state.world).length_sq()};
    }
    sort_nearest(arrows, arrow_count);
    const std::int32_t most_bounces = std::max(config.arrow_bounces, config.ricochet_bounces);

    for (int slot = 0; slot < kObservedArrows; ++slot) {
        if (slot >= arrow_count) {
            write_zeros(cursor, kArrowFeatures);
            continue;
        }
        const Arrow& arrow = *arrows[static_cast<std::size_t>(slot)].item;
        const Vec2 world_offset = shortest_delta(at.self.position, arrow.position, state.world);
        const Vec2 offset = orient(world_offset, at.mirrored);

        *cursor++ = 1.0f;  // occupied
        write_vec(cursor, offset, at.arena_x, at.arena_y);
        *cursor++ = length_ratio(offset, at.diagonal);
        write_direction(cursor, orient(angle_from_vec(arrow.velocity), at.mirrored));
        // Closing or receding: positive when the arrow is headed this way.
        // One lying about is going nowhere.
        const double norms = arrow.flying() ? magnitude(world_offset) * magnitude(arrow.velocity) : 0.0;
        const double toward = -(static_cast<double>(world_offset.x) * arrow.velocity.x +
                                static_cast<double>(world_offset.y) * arrow.velocity.y);
        *cursor++ = norms > 0.0 ? static_cast<float>(toward / norms) : 0.0f;
        *cursor++ = flag(static_cast<int>(arrow.owner) == at.seat);
        // Whether it can hurt us at all, which a teammate's arrow and one
        // lying about to be picked up cannot.
        *cursor++ = flag(arrow.flying() && can_hurt(config, arrow.owner, at.seat));
        // How fast it flies against a fresh shot, which a parry raises and
        // under gravity says how flat it flies, and how many walls it can
        // still come back off.
        *cursor++ =
            at.rules.arrow_speed > 0 ? static_cast<float>(magnitude(arrow.velocity) / at.rules.arrow_speed) : 0.0f;
        *cursor++ = most_bounces > 0 ? ratio(arrow.bounces, most_bounces) : 0.0f;
        for (int kind = 0; kind < kArrowKindCount; ++kind) *cursor++ = flag(static_cast<int>(arrow.kind) == kind);
    }
}

// ---- Pickups (7 each) -------------------------------------------------------
// Returns how many are out, which the global features use.
int observe_pickups(const Observer& at, float*& cursor) {
    const GameState& state = at.state;
    std::array<Nearest<Pickup>, kMaxPickups> pickups{};
    int pickup_count = 0;
    for (int index = 0; index < kMaxPickups; ++index) {
        const Pickup& pickup = state.pickups[index];
        if (pickup.active == 0) continue;
        pickups[static_cast<std::size_t>(pickup_count++)] =
            Nearest<Pickup>{&pickup, index, shortest_delta(at.self.position, pickup.position, state.world).length_sq()};
    }
    sort_nearest(pickups, pickup_count);

    for (int slot = 0; slot < kObservedPickups; ++slot) {
        if (slot >= pickup_count) {
            write_zeros(cursor, kPickupFeatures);
            continue;
        }
        const Pickup& pickup = *pickups[static_cast<std::size_t>(slot)].item;
        const Vec2 offset = orient(shortest_delta(at.self.position, pickup.position, state.world), at.mirrored);

        *cursor++ = 1.0f;  // occupied
        write_vec(cursor, offset, at.arena_x, at.arena_y);
        *cursor++ = length_ratio(offset, at.diagonal);
        // A chest keeps what it holds hidden until it is opened.
        *cursor++ = flag(pickup.velocity != Vec2());
        *cursor++ = flag(pickup.life < kTickRate * 2);
        *cursor++ = ratio(pickup.life, std::max(at.config.pickup_lifetime, 1));
    }
    return pickup_count;
}

// ---- World (9) --------------------------------------------------------------
// Gravity in the observer's frame, its two strengths, and which edges wrap,
// since any of them can change mid-round. Then the next change while it is
// being telegraphed: zero until its warning starts, rising to one as it
// lands, and where gravity will point afterwards if it turns.
void observe_world(const Observer& at, float*& cursor) {
    const GameConfig& config = at.config;
    const World& world = at.state.world;
    write_direction(cursor, orient(world.gravity_angle, at.mirrored));
    *cursor++ = ratio(world.gravity_player, fx_from_int(kGravityScale));
    *cursor++ = ratio(world.gravity_arrow, fx_from_int(kGravityScale));
    *cursor++ = flag(world.wrap_x != 0);
    *cursor++ = flag(world.wrap_y != 0);
    float warning = 0.0f;
    bool turning = false;
    angle_t coming = world.gravity_angle;
    for (int index = 0; index < std::clamp(config.world_event_count, 0, kMaxWorldEvents); ++index) {
        const WorldEvent& event = config.world_events[index];
        const int until = ticks_until(event, at.state.tick);
        if (event.warn <= 0 || until < 0 || until > event.warn) continue;
        const float closeness = 1.0f - ratio(until, event.warn);
        if (closeness <= warning) continue;
        warning = closeness;
        turning = event.action == kWorldGravity || event.action == kWorldTurnGravity;
        coming = event.action == kWorldGravity ? event.angle : static_cast<angle_t>(world.gravity_angle + event.angle);
    }
    *cursor++ = warning;
    if (turning) {
        write_direction(cursor, orient(coming, at.mirrored));
    } else {
        write_zeros(cursor, 2);
    }
}

// ---- Global (8) -------------------------------------------------------------
void observe_global(const Observer& at, int pickup_count, const Census& census, float*& cursor) {
    const GameState& state = at.state;
    const GameConfig& config = at.config;
    *cursor++ = config.round_time > 0 ? 1.0f - ratio(static_cast<std::int32_t>(state.tick), config.round_time) : 1.0f;
    // How long until the next pickup pair arrives, as a fraction of the full
    // delay. Zero while a pair is out, or when pickups are switched off.
    *cursor++ = pickup_count == 0 && config.pickup_interval > 0
                    ? ratio(std::max(state.pickup_timer, 0), config.pickup_interval)
                    : 0.0f;
    *cursor++ = flag(config.pvm());
    *cursor++ = config.pvm() && config.stage_count > 0 ? ratio(state.stage.index, config.stage_count) : 0.0f;
    *cursor++ = ratio(monsters_alive(state), kMaxMonsters);
    *cursor++ = state.stage.intermission > 0 ? ratio(state.stage.intermission, std::max(config.stage_intermission, 1))
                                             : 0.0f;
    *cursor++ = census.enemies > 0 ? ratio(census.enemies_alive, census.enemies) : 0.0f;
    *cursor++ = census.allies > 0 ? ratio(census.allies_alive, census.allies) : 0.0f;
}

}  // namespace

void encode_observation(const GameState& state, const GameConfig& config, int seat, float* out) {
    const bool mirrored = observation_mirrored(config, seat);
    const PlayerState& self = state.players[seat];
    const PlayerRules& rules = config.player(seat);
    const fx arena_x = config.arena_half_width;
    const fx arena_y = config.arena_half_height;
    const Observer at{state,
                      config,
                      seat,
                      mirrored,
                      self,
                      rules,
                      combatant_team(config, seat),
                      arena_x,
                      arena_y,
                      rules.move_speed,
                      fx_sqrt_q32(fx_sq(arena_x) + fx_sq(arena_y)),
                      orient(self.aim, mirrored)};

    float* cursor = out;
    observe_self(at, cursor);
    const Census census = observe_players(at, cursor);
    observe_monsters(at, cursor);
    observe_arrows(at, cursor);
    const int pickup_count = observe_pickups(at, cursor);
    // ---- Wall rays (16): fanned in the observer's own frame, so ray 0 always
    // points the way it calls right. One means nothing within range.
    sense_walls(self.position, mirrored, state.world, cursor);
    cursor += kWallRays;
    observe_world(at, cursor);
    observe_global(at, pickup_count, census, cursor);
}

namespace {

// Eight compass directions counter-clockwise from +x, with index 0 reserved
// for no input.
constexpr std::int8_t kMoveX[9] = {0, 1, 1, 0, -1, -1, -1, 0, 1};
constexpr std::int8_t kMoveY[9] = {0, 0, 1, 1, 1, 0, -1, -1, -1};

}  // namespace

PlayerInput decode_action(const std::int32_t* action, int seat, const GameConfig& config) {
    const bool mirrored = observation_mirrored(config, seat);

    const auto move = static_cast<std::size_t>(std::clamp(action[0], 0, 8));
    const auto bucket =
        static_cast<std::uint32_t>(std::clamp(action[1], 0, static_cast<std::int32_t>(kAimBuckets) - 1));

    PlayerInput input;
    input.move_x = mirrored ? static_cast<std::int8_t>(-kMoveX[move]) : kMoveX[move];
    input.move_y = kMoveY[move];
    input.aim = orient(angle_from_bucket(bucket, kAimBuckets), mirrored);

    if (action[2] != 0) input.buttons |= kButtonSwing;
    if (action[3] != 0) input.buttons |= kButtonShoot;
    if (action[4] != 0) input.buttons |= kButtonDash;
    if (action[5] != 0) input.buttons |= kButtonJump;
    return input;
}

void encode_action(const PlayerInput& input, int seat, const GameConfig& config, std::int32_t* action) {
    const bool mirrored = observation_mirrored(config, seat);

    const auto move_x = static_cast<std::int8_t>(mirrored ? -input.move_x : input.move_x);
    const auto move_y = input.move_y;

    action[0] = 0;
    for (std::int32_t index = 1; index < 9; ++index) {
        if (kMoveX[index] == move_x && kMoveY[index] == move_y) {
            action[0] = index;
            break;
        }
    }

    const angle_t aim = orient(input.aim, mirrored);
    action[1] = static_cast<std::int32_t>((angle_quantize(aim, kAimBuckets) / (kAngleSteps / kAimBuckets)) %
                                          kAimBuckets);
    action[2] = input.pressed(kButtonSwing) ? 1 : 0;
    action[3] = input.pressed(kButtonShoot) ? 1 : 0;
    action[4] = input.pressed(kButtonDash) ? 1 : 0;
    action[5] = input.pressed(kButtonJump) ? 1 : 0;
}

void copy_events(const GameState& state, int seat, std::int32_t* out) {
    out[kEventDamageDealt] = state.events.damage_dealt[seat];
    out[kEventDamageTaken] = state.events.damage_taken[seat];
    out[kEventArrowsFired] = state.events.arrows_fired[seat];
    out[kEventArrowsParried] = state.events.arrows_parried[seat];
    out[kEventSwordHits] = state.events.sword_hits[seat];
    out[kEventArrowHits] = state.events.arrow_hits[seat];
    out[kEventSwingsStarted] = state.events.swings_started[seat];
    out[kEventPickupsTaken] = state.events.pickups_taken[seat];
    out[kEventKills] = state.events.kills[seat];
    out[kEventStagesCleared] = state.events.stages_cleared[seat];
    out[kEventStomps] = state.events.stomps[seat];
    out[kEventCatches] = state.events.catches[seat];
    out[kEventDashJumps] = state.events.dash_jumps[seat];
}

}  // namespace keyumi
