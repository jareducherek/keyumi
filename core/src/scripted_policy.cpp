#include <algorithm>
#include <cstdint>
#include <limits>

#include "keyumi/policy.hpp"
#include "keyumi/simulation.hpp"

namespace keyumi {
namespace {

// Converts a desired heading into the eight-way digital input the simulation
// consumes. The threshold is sin(22.5 degrees), which splits the circle into
// equal octants.
void set_move_from_vector(PlayerInput& input, const Vec2& desired) {
    if (desired.x == 0 && desired.y == 0) return;
    const fx threshold = fx_mul(desired.length(), fx_lit(0.3827));
    input.move_x = static_cast<std::int8_t>(desired.x > threshold ? 1 : (desired.x < -threshold ? -1 : 0));
    input.move_y = static_cast<std::int8_t>(desired.y > threshold ? 1 : (desired.y < -threshold ? -1 : 0));
}

// The nearest thing this seat should be fighting: a player on another team
// or, in PvM, a monster.
struct Target {
    int id = -1;
    Vec2 position;
    Vec2 velocity;
    fx radius = 0;
    bool monster = false;
    bool melee_windup = false;  // a monster about to strike
};

Target nearest_enemy(const GameState& state, const GameConfig& config, int seat) {
    Target best;
    std::int64_t best_distance = std::numeric_limits<std::int64_t>::max();
    const Vec2 from = state.players[seat].position;

    for (int index = 0; index < config.active_players(); ++index) {
        const PlayerState& player = state.players[index];
        if (index == seat || !player.alive || !can_hurt(config, seat, index)) continue;
        if (config.team_of_player(index) == config.team_of_player(seat)) continue;
        const std::int64_t distance = shortest_delta(from, player.position, state.world).length_sq();
        if (distance < best_distance) {
            best_distance = distance;
            best = Target{index, player.position, player.velocity, shape_bounding_radius(config.player(index).body()), false,
                          false};
        }
    }
    for (int slot = 0; slot < kMaxMonsters; ++slot) {
        const Monster& monster = state.monsters[slot];
        if (monster.active == 0 || monster.emerging > 0 || !can_hurt(config, seat, kMonsterIdBase + slot)) continue;
        const std::int64_t distance = shortest_delta(from, monster.position, state.world).length_sq();
        if (distance < best_distance) {
            best_distance = distance;
            const MonsterRules& kind = config.monster_kinds[monster.kind];
            // Anything but a shot is dodged by stepping back out of reach.
            bool close_threat = false;
            if (monster.phase == MonsterPhase::Startup && monster.ability > 0) {
                close_threat = config.ability_of(kind, monster.ability - 1).type != kAbilityProjectile;
            }
            best = Target{kMonsterIdBase + slot, monster.position, monster.velocity, shape_bounding_radius(kind.body()),
                          true, close_threat};
        }
    }
    return best;
}

// Whether a path from `point`, moving `step` a frame and bent by `bend` each
// frame, starts a frame within `margin_sq` of the origin or passes within it
// in the next `lookahead` frames, walls aside.
bool path_comes_near(Vec2 point, Vec2 step, const Vec2& bend, int lookahead, std::int64_t margin_sq) {
    for (int frame = 0; frame < lookahead; ++frame) {
        step += bend;
        const Vec2 next = point + step;
        if (point.length_sq() <= margin_sq || distance_sq_point_segment(Vec2(), point, next) <= margin_sq) return true;
        point = next;
    }
    return false;
}

// The closest arrow that could hurt `seat` and will pass within `margin` of it
// inside the next `lookahead` frames, or nullptr. An explosive arrow threatens
// from as far as its burst reaches, including where it would burst against a
// wall.
//
// Under gravity an arrow's path is a parabola, so this walks it frame by frame
// rather than projecting one straight line. Everything happens in the player's
// own wrapped frame, which keeps a shot that crosses the seam visible.
const Arrow* incoming_threat(const GameState& state, const GameConfig& config, int seat, int lookahead,
                             fx margin) {
    const Vec2 position = state.players[seat].position;
    const World& world = state.world;
    const Vec2 gravity_step = vec_from_angle(world.gravity_angle, per_tick(world.gravity_arrow));
    const Vec2 bend = world.gravity_arrow != 0 ? gravity_step : Vec2();
    const bool has_walls = !arena_walls(world).empty();
    const std::int64_t blast_sq =
        fx_sq(fx_mul(config.explosion_radius, fx_lit(0.8)) + shape_bounding_radius(config.player(seat).body()));

    const Arrow* closest = nullptr;
    std::int64_t closest_distance = std::numeric_limits<std::int64_t>::max();

    for (const Arrow& arrow : state.arrows) {
        if (!arrow.flying() || !can_hurt(config, arrow.owner, seat)) continue;

        const bool explosive = arrow.kind == ArrowKind::Explosive;
        const std::int64_t margin_sq = explosive ? std::max(blast_sq, fx_sq(margin)) : fx_sq(margin);

        Vec2 point = shortest_delta(position, arrow.position, state.world);
        Vec2 step = per_tick(arrow.velocity);

        // A wall costs far more to test than a distance, and most arrows never
        // come near, so the path is first checked with the walls left out.
        // Only one that comes within reach is walked against them. A burst on
        // a wall threatens only from a frame that starts within reach, which
        // counts as near here, so no explosive arrow is missed either.
        if (has_walls && !path_comes_near(point, step, bend, lookahead, margin_sq)) continue;

        bool threatens = false;
        for (int frame = 0; frame < lookahead && !threatens; ++frame) {
            if (world.gravity_arrow != 0) step += gravity_step;
            const Vec2 next = point + step;
            // A wall ends the flight: a plain arrow stops there, and an
            // explosive one bursts there.
            if (has_walls && wall_blocks(position + point, position + next, config.arrow_radius, state.world)) {
                threatens = explosive && point.length_sq() <= margin_sq;
                break;
            }
            threatens = distance_sq_point_segment(Vec2(), point, next) <= margin_sq;
            point = next;
        }
        if (!threatens) continue;

        const std::int64_t distance = shortest_delta(position, arrow.position, state.world).length_sq();
        if (distance < closest_distance) {
            closest_distance = distance;
            closest = &arrow;
        }
    }
    return closest;
}

// Where to point so a falling arrow arrives on target.
//
// Solves the intercept the cheap way: guess a flight time from the straight
// distance, correct the aim point upward by how far the arrow drops over that
// time, then redo it once with the corrected distance. Two passes is plenty at
// these speeds and costs no trigonometry.
Vec2 ballistic_aim_point(const Vec2& to_target, const Vec2& target_velocity, fx launch_speed,
                         const World& world) {
    if (launch_speed <= 0) return to_target;
    const Vec2 rise = -world.down();

    Vec2 aim_point = to_target;
    for (int pass = 0; pass < 2; ++pass) {
        const fx flight = fx_div(aim_point.length(), launch_speed);
        const Vec2 lead = to_target + target_velocity.scaled(flight);
        if (world.gravity_arrow == 0) return lead;

        const fx drop = fx_mul(fx_mul(world.gravity_arrow, fx_mul(flight, flight)), kFxHalf);
        aim_point = lead + rise.scaled(drop);
    }
    return aim_point;
}

// The nearest active pickup this seat is closer to than any enemy player, or
// nullptr. Racing for one an enemy will reach first only walks into them.
const Pickup* pickup_worth_taking(const GameState& state, const GameConfig& config, int seat) {
    const Pickup* best = nullptr;
    if (config.is_rival(seat)) return best;
    std::int64_t best_distance = std::numeric_limits<std::int64_t>::max();
    const PlayerState& self = state.players[seat];
    for (const Pickup& pickup : state.pickups) {
        if (pickup.active == 0) continue;
        // What a chest holds is hidden, so the bot goes for any it could
        // open, the way a player would find out by touching it.
        if (!can_open(pickup, self, config.player(seat))) continue;
        const std::int64_t mine = shortest_delta(state.players[seat].position, pickup.position, state.world).length_sq();
        bool beaten = false;
        for (int other = 0; other < config.active_players(); ++other) {
            if (other == seat || !state.players[other].alive) continue;
            if (!can_open(pickup, state.players[other], config.player(other))) continue;
            const std::int64_t theirs =
                shortest_delta(state.players[other].position, pickup.position, state.world).length_sq();
            if (theirs <= mine) beaten = true;
        }
        if (!beaten && mine < best_distance) {
            best_distance = mine;
            best = &pickup;
        }
    }
    return best;
}

// The nearest arrow lying about, the offset to it, and whether there is one.
bool nearest_resting_arrow(const GameState& state, int seat, Vec2& offset) {
    std::int64_t best = std::numeric_limits<std::int64_t>::max();
    bool found = false;
    for (const Arrow& arrow : state.arrows) {
        if (!arrow.resting()) continue;
        const Vec2 delta = shortest_delta(state.players[seat].position, arrow.position, state.world);
        if (delta.length_sq() < best) {
            best = delta.length_sq();
            offset = delta;
            found = true;
        }
    }
    return found;
}

// Turns a desired heading aside when it runs straight into a wall within a
// short distance. Collision would slide the player along it anyway, but
// turning early keeps the bot from pinning itself against a corner.
// A quarter turn of `heading` the way `strafe` picks, measured so that a
// bot and its mirror image turn as each other's reflection: the same
// strafe turns the same way relative to the side the heading points to.
int handed(int strafe, fx heading_x) { return heading_x < 0 ? -strafe : strafe; }

// `side` breaks the tie for a heading with no sideways part at all, which
// would otherwise turn the same way in world terms on both sides.
Vec2 steer_around_walls(const Vec2& position, const Vec2& desired, int strafe, fx radius, const World& world, fx side) {
    if (arena_walls(world).empty() || (desired.x == 0 && desired.y == 0)) return desired;
    strafe = handed(strafe, desired.x != 0 ? desired.x : side);

    const Vec2 ahead = desired.normalized().scaled(fx_lit(1.4));
    if (!wall_blocks(position, position + ahead, radius, world)) return desired;

    const angle_t heading = angle_from_vec(desired);
    for (const int turn : {strafe, -strafe}) {
        const angle_t aside = static_cast<angle_t>(heading + turn * static_cast<int>(kAngleQuarter / 2));
        const Vec2 option = vec_from_angle(aside, fx_lit(1.4));
        if (!wall_blocks(position, position + option, radius, world)) return option;
    }
    return vec_from_angle(static_cast<angle_t>(heading + strafe * static_cast<int>(kAngleQuarter)));
}

// ---- Getting around under gravity ------------------------------------------
//
// Everything here is in gravity's frame: "up" is against gravity and
// "across" is the axis a player steers along, so a level whose gravity has
// turned is read the same way as one that never did. Heights and lateral
// offsets are measured from the bot, the short way around a wrapping edge.

// Somewhere to stand: where the bot's center would be standing on it, and
// the stretch across it covers. A solid one (a wall top) cannot be jumped
// through from below.
struct Surface {
    fx stand = 0;  // height above the bot's center
    fx low = 0;    // lateral span, relative to the bot
    fx high = 0;
    bool solid = false;
};

constexpr int kMaxSurfaces = kMaxPlatforms + kMaxWalls + 1;

// Surface `index` as seen from `from`: ledges first, then wall tops, then the
// floor. False when it is not something to stand on under this gravity.
bool surface_at(const World& world, const Vec2& from, const Vec2& up, const Vec2& across, fx extent, int index,
                Surface& out) {
    if (index < kMaxPlatforms) {
        if (index >= world.platform_count) return false;
        const Platform& platform = world.platforms[index];
        // A ledge catches only bodies falling onto its face.
        const bool facing = platform.vertical != 0 ? fx_abs(up.x) > fx_lit(0.7) : fx_abs(up.y) > fx_lit(0.7);
        if (!facing) return false;
        const Vec2 delta = shortest_delta(from, platform.center, world);
        const fx middle = delta.dot(across);
        out = Surface{delta.dot(up) + extent, middle - platform.half_width, middle + platform.half_width, false};
        return true;
    }
    if (index < kMaxPlatforms + kMaxWalls) {
        const int wall_index = index - kMaxPlatforms;
        if (wall_index >= world.wall_count) return false;
        const WallBox& wall = world.walls[wall_index];
        const Vec2 delta = shortest_delta(from, wall.center, world);
        const fx tall = fx_mul(fx_abs(up.x), wall.half.x) + fx_mul(fx_abs(up.y), wall.half.y);
        const fx wide = fx_mul(fx_abs(across.x), wall.half.x) + fx_mul(fx_abs(across.y), wall.half.y);
        const fx middle = delta.dot(across);
        out = Surface{delta.dot(up) + tall + extent, middle - wide, middle + wide, true};
        return true;
    }
    // The arena edge gravity pulls toward, when it is solid.
    const bool along_y = fx_abs(up.y) > fx_lit(0.7);
    const bool along_x = fx_abs(up.x) > fx_lit(0.7);
    if ((along_y && world.wrap_y != 0) || (along_x && world.wrap_x != 0) || (!along_x && !along_y)) return false;
    const fx floor = -(along_y ? world.half_height : world.half_width) - from.dot(up);
    const fx span = along_y ? world.half_width : world.half_height;
    out = Surface{floor + extent, -span * 4, span * 4, true};
    return true;
}

// How much higher an air dash straight up carries a body than where it
// starts: the dash itself, then the speed it keeps coasting up.
fx air_dash_rise(const PlayerRules& rules, fx pull) {
    if (rules.has_dash == 0 || rules.air_dashes <= 0 || pull <= 0) return 0;
    const fx during = fx_mul(rules.dash_speed, fx_ratio(rules.dash_duration, kTickRate));
    const fx kept = fx_mul(rules.dash_speed, rules.dash_end_scale);
    return during + fx_div(fx_mul(kept, kept), pull * 2);
}

// How far from `point` (a lateral offset) the span is; zero inside it.
fx span_gap(const Surface& surface, fx point) {
    if (point < surface.low) return surface.low - point;
    if (point > surface.high) return point - surface.high;
    return 0;
}

// What getting around works from: the bot, gravity's frame, and where it is
// going, as a height above it and an offset across.
struct Navigator {
    PlayerInput& input;
    const GameState& state;
    const GameConfig& config;
    const PlayerState& self;
    const PlayerRules& rules;
    const World& world;
    Vec2 up;
    Vec2 across;
    fx extent;      // the body's reach along gravity
    bool rising;    // going up fast enough to still be on the way up
    bool released;  // the jump button is up, so pressing it is a press
    fx above;
    fx beside;

    void steer(fx lateral) const {
        if (lateral > fx_lit(0.25)) {
            set_move_from_vector(input, across);
        } else if (lateral < -fx_lit(0.25)) {
            set_move_from_vector(input, -across);
        } else {
            input.move_x = 0;
            input.move_y = 0;
        }
    }

    // Whether a body fits with its center this far across and up from the
    // bot, inside the arena's solid edges and clear of every wall.
    [[nodiscard]] bool clear_at(fx lateral, fx rise) const {
        const Vec2 spot = self.position + across.scaled(lateral) + up.scaled(rise);
        if (world.wrap_x == 0 && fx_abs(spot.x) > world.half_width - extent) return false;
        if (world.wrap_y == 0 && fx_abs(spot.y) > world.half_height - extent) return false;
        return !overlaps_wall(spot, Shape::circle(extent), world);
    }

    // Ties between two choices go to the one on the target's side, so a bot
    // and its mirror image choose alike whatever order the walls are listed in.
    [[nodiscard]] fx toward(fx lateral) const { return beside >= 0 ? lateral : -lateral; }
    [[nodiscard]] bool beats(fx score, const Surface& surface, fx best, const Surface& held) const {
        if (score != best) return score < best;
        return toward(surface.low + surface.high) > toward(held.low + held.high);
    }

    // A wall top is climbed from beside one of its ends, rising past it in
    // open air, so one walled in at both ends is no way up.
    [[nodiscard]] bool climbable(int index, const Surface& surface) const {
        if (index < kMaxPlatforms || index >= kMaxPlatforms + kMaxWalls) return true;
        const fx margin = extent + fx_lit(0.6);
        const auto open_beside = [&](fx lateral) { return clear_at(lateral, 0) && clear_at(lateral, surface.stand); };
        return open_beside(surface.low - margin) || open_beside(surface.high + margin);
    }

    // The dash up, across toward `lateral` as well when that is some way off.
    void dash_up(fx lateral) const {
        Vec2 heading = up;
        if (lateral > fx_lit(1.0)) heading += across;
        if (lateral < -fx_lit(1.0)) heading -= across;
        set_move_from_vector(input, heading);
        input.buttons |= kButtonDash;
    }
};

// Over a foe below and coming down: fall on its head, fast. Returns whether
// that is what the bot is doing.
bool stomp_dive(const Navigator& nav) {
    const fx above = nav.above;
    const fx beside = nav.beside;
    if (nav.rules.stomp_bounce > 0 && nav.self.grounded == 0 && nav.self.velocity.dot(nav.up) < kFxOne &&
        above < -fx_lit(0.5) && above > -fx_from_int(6) && fx_abs(beside) < fx_from_int(2)) {
        Vec2 heading = -nav.up;
        if (beside > fx_lit(0.25)) heading += nav.across;
        if (beside < -fx_lit(0.25)) heading -= nav.across;
        set_move_from_vector(nav.input, heading);
        return true;
    }
    return false;
}

// Level with the target but a wall between: the nearest wall top in the way
// that a jump reaches, and the lower of two as near. Returns its index, or -1.
int wall_top_in_the_way(const Navigator& nav, fx reach_up, Surface& chosen) {
    int goal = -1;
    fx lowest = std::numeric_limits<fx>::max();
    const fx near = std::min<fx>(0, nav.beside);
    const fx far = std::max<fx>(0, nav.beside);
    for (int index = kMaxPlatforms; index < kMaxPlatforms + kMaxWalls; ++index) {
        Surface surface;
        if (!surface_at(nav.world, nav.self.position, nav.up, nav.across, nav.extent, index, surface)) continue;
        if (surface.stand <= fx_lit(0.6) || surface.stand > reach_up) continue;
        if (surface.high < near || surface.low > far) continue;
        if (!nav.climbable(index, surface)) continue;
        const fx score = surface.stand + span_gap(surface, 0) * 2;
        if (goal < 0 || nav.beats(score, surface, lowest, chosen)) {
            lowest = score;
            goal = index;
            chosen = surface;
        }
    }
    return goal;
}

// The surface to climb to toward a target overhead: one a jump reaches, as
// near the target's height as possible without going past it, then as near
// the target and the bot as possible. Returns its index, or -1.
int surface_toward(const Navigator& nav, fx reach_up, Surface& chosen) {
    int goal = -1;
    fx best = std::numeric_limits<fx>::max();
    for (int index = 0; index < kMaxSurfaces; ++index) {
        Surface surface;
        if (!surface_at(nav.world, nav.self.position, nav.up, nav.across, nav.extent, index, surface)) continue;
        if (surface.stand <= fx_lit(0.6) || surface.stand > reach_up) continue;
        if (!nav.climbable(index, surface)) continue;
        const fx gap = span_gap(surface, 0);
        if (gap > fx_from_int(9)) continue;
        fx score = fx_abs(nav.above - surface.stand) + gap / 2 + span_gap(surface, nav.beside) / 3;
        if (surface.stand > nav.above + kFxOne) score += fx_from_int(6);
        if (goal < 0 || nav.beats(score, surface, best, chosen)) {
            best = score;
            goal = index;
            chosen = surface;
        }
    }
    return goal;
}

// Making for the surface it chose: steered to land on it, from beside it for
// a wall top, and jumping, kicking off a wall, beating wings, or dashing up
// when that gets it higher.
void climb_to(const Navigator& nav, const Surface& chosen, bool air_dash_ready) {
    const PlayerState& self = nav.self;
    const PlayerRules& rules = nav.rules;
    const bool rising = nav.rising;
    const bool released = nav.released;
    PlayerInput& input = nav.input;

    const fx margin = nav.extent + fx_lit(0.3);
    fx land = fx_clamp(nav.beside, chosen.low + margin, chosen.high - margin);
    if (chosen.low + margin > chosen.high - margin) land = (chosen.low + chosen.high) / 2;
    // A wall top is climbed from beside it, never from underneath.
    const bool under = chosen.low - margin < 0 && chosen.high + margin > 0;
    const bool below_top = chosen.stand > 0;
    fx heading = land;
    if (chosen.solid && under && below_top) {
        // Out from under it by the nearer end that is open to rise past.
        const fx low_side = chosen.low - margin - kFxHalf;
        const fx high_side = chosen.high + margin + kFxHalf;
        const bool low_open = nav.clear_at(low_side, 0) && nav.clear_at(low_side, chosen.stand);
        const bool high_open = nav.clear_at(high_side, 0) && nav.clear_at(high_side, chosen.stand);
        const bool nearer_low = -chosen.low < chosen.high || (-chosen.low == chosen.high && nav.beside < 0);
        heading = (low_open && (nearer_low || !high_open)) ? low_side : high_side;
    }
    nav.steer(heading);

    const bool take_off = chosen.solid ? !under && span_gap(chosen, 0) < fx_lit(1.6)
                                       : span_gap(chosen, 0) < fx_lit(2.0);
    if (self.jumping != 0 && rising && below_top) {
        input.buttons |= kButtonJump;
    } else if (self.grounded != 0 && released && take_off) {
        input.buttons |= kButtonJump;
    } else if (self.grounded == 0 && !rising && chosen.stand > fx_lit(0.3) && self.wall_side != 0 &&
               rules.wall_jump_speed > 0 && released) {
        // Against a wall on the way up: kick off it, keeping the dash.
        input.buttons |= kButtonJump;
    } else if (self.grounded == 0 && !rising && chosen.stand > fx_lit(0.3) &&
               (self.air_jumps_left > 0 || self.wings != 0) && released) {
        input.buttons |= kButtonJump;
    } else if (!rising && chosen.stand > fx_lit(0.3) && air_dash_ready) {
        // Straight up when already under it, across as well when not.
        nav.dash_up(span_gap(chosen, 0) > 0 ? heading : 0);
    }
}

// On the ground with the target below: drop through the ledge when the
// target is under it, or walk off its end toward them. On a wall top that is
// the open end, the nearer one if both are: an end against a wall leads
// nowhere.
void go_down(const Navigator& nav) {
    const fx beside = nav.beside;
    if (nav.self.on_platform != 0 && fx_abs(beside) < fx_from_int(3)) {
        set_move_from_vector(nav.input, -nav.up);
        if (nav.released) nav.input.buttons |= kButtonJump;
        return;
    }
    Surface floor;
    bool on_wall = false;
    for (int index = kMaxPlatforms; index < kMaxPlatforms + kMaxWalls && !on_wall; ++index) {
        Surface surface;
        if (!surface_at(nav.world, nav.self.position, nav.up, nav.across, nav.extent, index, surface)) continue;
        // Stood on while any of the body is over it, so a bot at its very
        // edge still knows where it is.
        if (fx_abs(surface.stand) < fx_lit(0.2) && surface.low <= nav.extent && surface.high >= -nav.extent) {
            floor = surface;
            on_wall = true;
        }
    }
    if (!on_wall) {
        nav.steer(beside);
        return;
    }
    // Off the end toward the target when it is open, else the other.
    // Probed just past the edge: a gap only a body or two wide is a
    // way down, and a probe further out lands on the wall beyond it.
    const fx margin = nav.extent + fx_lit(0.2);
    const auto open = [&](fx lateral) { return nav.clear_at(lateral, -fx_lit(0.6)); };
    const fx low_end = floor.low - margin;
    const fx high_end = floor.high + margin;
    const bool low_open = open(low_end);
    const bool high_open = open(high_end);
    if (!low_open && !high_open) {
        nav.steer(beside);
        return;
    }
    bool go_low = false;
    if (beside < floor.low) {
        go_low = low_open;
    } else if (beside > floor.high) {
        go_low = !high_open;
    } else {
        const fx to_low = beside - floor.low;
        const fx to_high = floor.high - beside;
        go_low = low_open && (!high_open || to_low < to_high || (to_low == to_high && beside < 0));
    }
    nav.steer(go_low ? low_end : high_end);
}

// Level with the target, or with nowhere better to stand: jump at it when it
// is overhead or a wall is in the way, holding for the full height and
// spending an air jump at the top while it is still above.
void jump_toward(const Navigator& nav, bool walled, bool air_dash_ready) {
    const PlayerState& self = nav.self;
    const bool released = nav.released;
    PlayerInput& input = nav.input;
    const bool climbing = self.velocity.dot(nav.up) > 0;
    const bool overhead = nav.above > fx_lit(1.5);
    if (overhead) set_move_from_vector(input, nav.across.scaled(nav.beside));
    if (self.jumping != 0 && climbing) {
        input.buttons |= kButtonJump;
    } else if (self.grounded != 0 && (overhead || walled) && released) {
        input.buttons |= kButtonJump;
    } else if (self.grounded == 0 && !climbing && overhead && self.wall_side != 0 && nav.rules.wall_jump_speed > 0 &&
               released) {
        input.buttons |= kButtonJump;
    } else if (self.grounded == 0 && !climbing && overhead && (self.air_jumps_left > 0 || self.wings != 0) &&
               released) {
        input.buttons |= kButtonJump;
    } else if (!climbing && overhead && air_dash_ready) {
        nav.dash_up(nav.beside);
    }
}

// Under gravity: climb toward a target overhead a surface at a time, drop
// through a ledge or walk off it toward one below, and jump over a wall in
// the way. An archer with a clear shot stays where it is and shoots; nobody
// climbs after something that flies.
void navigate(PlayerInput& input, const GameState& state, const GameConfig& config, int seat, const Vec2& to_foe,
              const Target& target, bool can_shoot, bool walled, int& climb_goal_, int& climb_timer_, int air_ticks) {
    const PlayerState& self = state.players[seat];
    const PlayerRules& rules = config.player(seat);
    const World& world = state.world;
    const Vec2 up = -world.down();
    const Vec2 across(up.y, -up.x);
    const Navigator nav{input,
                        state,
                        config,
                        self,
                        rules,
                        world,
                        up,
                        across,
                        shape_extent(rules.body(), fx_abs(up.x) > fx_abs(up.y) ? 0 : 1),
                        self.velocity.dot(up) > fx_lit(1.5),
                        (self.held_buttons & kButtonJump) == 0,
                        to_foe.dot(up),
                        to_foe.dot(across)};
    const fx above = nav.above;

    bool flies = false;
    if (target.monster) {
        const Monster& monster = state.monsters[target.id - kMonsterIdBase];
        flies = config.monster_kinds[monster.kind].locomotion == kLocomotionHover;
    }
    const bool chase = !can_shoot && !flies;

    if (!flies && stomp_dive(nav)) return;

    // How high a jump and the air jumps and air dash after it reach, with
    // some to spare.
    const fx pull = world.gravity_player;
    const fx one_jump = pull > 0 ? fx_div(fx_mul(rules.jump_speed, rules.jump_speed), pull * 2) : 0;
    // Wings beat as often as it likes, so with them nothing is out of reach.
    const fx reach_up = self.wings != 0 && rules.wing_flap > 0
                            ? fx_from_int(30)
                            : fx_mul(fx_mul(one_jump, fx_from_int(1 + rules.air_jumps)) + air_dash_rise(rules, pull),
                                     fx_lit(0.85));
    // Out of air jumps at the top of a jump, the dash up is the second one.
    const bool air_dash_ready = rules.has_dash != 0 && self.grounded == 0 && air_ticks > 10 && self.air_jumps_left == 0 &&
                                self.air_dashes_left > 0 && self.dash_lockout == 0 && self.dash_timer == 0;

    if (climb_timer_ > 0) --climb_timer_;
    // Level with the target but a wall between: over the wall is the way.
    const bool level = fx_abs(above) <= fx_lit(1.5);
    const bool wall_between = level && wall_blocks(self.position, self.position + to_foe, kFxOne / 4, world);
    int goal = -1;
    Surface chosen;
    if (chase && wall_between && self.grounded != 0 && climb_timer_ <= 0) {
        goal = wall_top_in_the_way(nav, reach_up, chosen);
        if (goal >= 0) {
            climb_goal_ = goal;
            climb_timer_ = 40;
        }
    }
    if (goal >= 0) {
    } else if (chase && (above > fx_lit(1.5) || (wall_between && climb_goal_ >= 0))) {
        // A jump in progress keeps its goal; on the ground the goal holds for
        // a while, until it is reached.
        Surface kept;
        const bool airborne = self.grounded == 0;
        if (climb_goal_ >= 0 && (airborne || climb_timer_ > 0) &&
            surface_at(world, self.position, up, across, nav.extent, climb_goal_, kept) &&
            (airborne || kept.stand > fx_lit(0.3))) {
            goal = climb_goal_;
            chosen = kept;
        } else {
            goal = surface_toward(nav, reach_up, chosen);
            climb_goal_ = goal;
            climb_timer_ = 40;
        }
    } else {
        climb_goal_ = -1;
    }

    if (goal >= 0) {
        climb_to(nav, chosen, air_dash_ready);
        return;
    }

    // Nothing to climb toward a target overhead, but gravity's axis wraps:
    // the way up is down, through a gap in the floor and in through the roof.
    fx below = above;
    const bool wraps_down = fx_abs(up.y) > fx_abs(up.x) ? world.wrap_y != 0 : world.wrap_x != 0;
    if (chase && goal < 0 && above > fx_lit(1.5) && wraps_down) {
        below = above - 2 * (fx_abs(up.y) > fx_abs(up.x) ? world.half_height : world.half_width);
    }

    // Already on the way down through a gap: keep falling, steering under.
    if (chase && below < -fx_lit(1.5) && below != above && self.grounded == 0) {
        nav.steer(nav.beside);
        return;
    }

    if (chase && below < -fx_lit(1.5) && self.grounded != 0) {
        go_down(nav);
        return;
    }

    jump_toward(nav, walled, air_dash_ready);
}

}  // namespace

PlayerInput IdlePolicy::act(const GameState& state, const GameConfig& config, int seat) {
    (void)config;
    PlayerInput input;
    input.aim = state.players[seat].aim;
    return input;
}

ScriptedPolicy::ScriptedPolicy(double skill) : skill_(fx_from_double(skill < 0.0 ? 0.0 : (skill > 1.0 ? 1.0 : skill))) {
    rng_.seed(0x5eed1234);
}

void ScriptedPolicy::reset(std::uint64_t seed) {
    rng_.seed(seed ^ 0x5eed1234);
    held_input_ = PlayerInput{};
    hold_timer_ = 0;
    strafe_ = 1;
    strafe_timer_ = 0;
    threat_seen_ = 0;
    climb_goal_ = -1;
    climb_timer_ = 0;
    air_ticks_ = 0;
    sample_distance_ = 0;
    sample_timer_ = 0;
    detour_timer_ = 0;
    detour_dir_ = 0;
}


PlayerInput ScriptedPolicy::act(const GameState& state, const GameConfig& config, int seat) {
    // Frames between decisions: one at full skill, eleven at none, growing
    // with the square of what is missing so the strong end barely notices.
    if (hold_timer_ > 0 && state.players[seat].alive != 0) {
        --hold_timer_;
        return held_input_;
    }
    const fx missing = kFxOne - skill_;
    hold_timer_ = fx_floor_int(fx_mul(fx_mul(missing, missing), fx_from_int(10)));
    held_input_ = think(state, config, seat);
    return held_input_;
}

namespace {

// While a detour lasts, the way round along x it set out on, whichever way is
// shorter now.
void the_long_way(Vec2& offset, int detour_timer, int detour_dir, const World& world) {
    if (detour_timer <= 0 || world.wrap_x == 0) return;
    const fx span = world.half_width * 2;
    if (detour_dir > 0 && offset.x < 0) offset.x += span;
    if (detour_dir < 0 && offset.x > 0) offset.x -= span;
}

}  // namespace

// What one decision reads off the frame, for the parts of think in turn.
struct ScriptedPolicy::Frame {
    const GameState& state;
    const GameConfig& config;
    int seat;
    const PlayerState& self;
    const PlayerRules& rules;
    bool has_sword;
    bool has_bow;
    bool has_dash;
    bool gravity;
    Target target;
    Vec2 to_foe;  // the long way round while a detour lasts
    fx distance;
    fx slop;  // the skill missing, from 0 at full skill to 1 at none
    bool dash_ready;
    // Where a shot has to go to land. Without a bow, aim is where the blade
    // goes, so it points straight at the target.
    Vec2 aim_point;
    fx strike_band;  // how near a swing reaches the target
    // A wall in the way stops the shot. Ricochets are not planned, so a
    // blocked line means holding fire and finding a new angle.
    bool line_blocked;
};

// Lead the target by the arrow's flight time and raise the shot by how far it
// will fall on the way, so the bot hits a moving opponent rather than
// shooting at where they stood on flat ground; aim_point already does. Aim
// error shrinks as skill rises: about 16 degrees of slop at skill 0, none at
// skill 1.
void ScriptedPolicy::take_aim(const Frame& frame, PlayerInput& input) {
    angle_t aim = angle_from_vec(frame.aim_point);
    if (frame.slop > 0) {
        const std::int32_t spread = fx_floor_int(fx_mul(frame.slop, fx_from_int(3000)));
        if (spread > 0) {
            const std::int32_t error =
                static_cast<std::int32_t>(rng_.below(static_cast<std::uint32_t>(spread * 2 + 1))) - spread;
            aim = static_cast<angle_t>(aim + handed(error, frame.aim_point.x));
        }
    }
    input.aim = angle_quantize(aim, kAimBuckets);
}

// Detection range is fixed; skill decides how long the bot dithers before
// acting on what it sees. Scaling the detection range instead made high skill
// counterproductive, because a bot that spots every arrow early spends the
// whole match dodging and never attacks. Returns whether it is evading.
bool ScriptedPolicy::respond_to_threat(const Frame& frame, PlayerInput& input) {
    const GameState& state = frame.state;
    const GameConfig& config = frame.config;
    const PlayerState& self = frame.self;
    const PlayerRules& rules = frame.rules;
    const bool has_sword = frame.has_sword;
    const bool dash_ready = frame.dash_ready;

    constexpr int kLookahead = 20;
    const int reaction_delay = fx_floor_int(fx_mul(frame.slop, fx_from_int(18)));
    const fx margin = shape_bounding_radius(rules.body()) + config.arrow_radius + fx_lit(0.2);
    const Arrow* threat = incoming_threat(state, config, frame.seat, kLookahead, margin);

    threat_seen_ = threat != nullptr ? threat_seen_ + 1 : 0;

    if (threat != nullptr && threat_seen_ >= reaction_delay) {
        // Face the shot, then either parry it or get out of the way. A parry
        // takes the arrow into the quiver, or with no room sends it back, so
        // the swing is aimed at the threat and the arrow is a bonus.
        const Vec2 to_threat = shortest_delta(self.position, threat->position, state.world);
        const angle_t toward_threat = angle_from_vec(to_threat);
        const fx threat_distance = to_threat.length();
        const fx parry_band = rules.sword_reach + fx_lit(0.6);

        // Arriving within the dash's catching frames, with room in the
        // quiver: dash into it and take it, on a share of those frames that
        // grows with skill, so a strong bot catches more often than not.
        const fx per_frame = per_tick(threat->velocity.length());
        const bool catchable = frame.has_dash && frame.has_bow && dash_ready &&
                               arrows_held(state, config, frame.seat) < rules.bow_max_ammo && per_frame > 0 &&
                               threat_distance < per_frame * std::max(rules.dash_catch - 1, 1);
        // In sword reach too, it parries as often as not: a parry takes the
        // arrow as a catch does, and keeps the dash for later.
        const bool can_parry = has_sword && self.sword_phase == SwordPhase::Idle && self.sword_lockout == 0 &&
                               threat_distance < parry_band;
        const bool parry_instead = can_parry && rng_.below(2) == 0;
        // With no sword to parry with, the catch is the defence, so a
        // swordless bot goes for it far more often.
        const std::int32_t catch_roll = has_sword ? 30 : 70;
        if (catchable && !parry_instead &&
            rng_.below(100) < static_cast<std::uint32_t>(fx_floor_int(fx_mul(skill_, fx_from_int(catch_roll))))) {
            set_move_from_vector(input, to_threat);
            input.buttons |= kButtonDash;
            return true;
        }
        if (has_sword && self.sword_phase == SwordPhase::Idle && self.sword_lockout == 0 &&
            threat_distance < parry_band) {
            input.aim = angle_quantize(toward_threat, kAimBuckets);
            input.buttons |= kButtonSwing;
            return true;
        }
        if (dash_ready && per_frame > 0 && rules.dash_invulnerable > 1 &&
            threat_distance < per_frame * (rules.dash_invulnerable - 1) &&
            rng_.below(100) < static_cast<std::uint32_t>(fx_floor_int(fx_mul(skill_, fx_from_int(40))))) {
            // Too late to get out of the way and no room to catch it: dash
            // through it while nothing can touch the dash, toward the shooter.
            set_move_from_vector(input, to_threat);
            input.buttons |= kButtonDash;
            return true;
        }
        if (frame.gravity && rules.has_jump != 0 && self.grounded != 0 && (self.held_buttons & kButtonJump) == 0) {
            // On the ground under gravity, hopping over the shot keeps the
            // dash for later.
            input.buttons |= kButtonJump;
            return true;
        }
        if (dash_ready) {
            // Sidestep: perpendicular to the incoming shot.
            const Vec2 sideways = vec_from_angle(static_cast<angle_t>(toward_threat + kAngleQuarter));
            set_move_from_vector(input, sideways.scaled(fx_from_int(handed(strafe_, to_threat.x))));
            input.buttons |= kButtonDash;
            return true;
        }
        return false;
    }
    if (frame.target.melee_windup && dash_ready &&
        frame.distance < frame.target.radius + shape_bounding_radius(rules.body()) + fx_lit(2.0)) {
        // A monster winding up close by: back out of its reach.
        set_move_from_vector(input, -frame.to_foe);
        input.buttons |= kButtonDash;
        return true;
    }
    return false;
}

// A swing when the target is in reach, else a shot when one is lined up.
void ScriptedPolicy::attack(const Frame& frame, PlayerInput& input) {
    const GameConfig& config = frame.config;
    const PlayerState& self = frame.self;
    const PlayerRules& rules = frame.rules;
    const bool has_bow = frame.has_bow;
    const fx distance = frame.distance;

    // With spent arrows not coming back, the last one is kept for a shot
    // close enough to be sure of, closer the more careful the bot.
    const bool last_arrow = has_bow && self.ammo == 1 && rules.bow_regen == 0;
    const fx last_range = fx_from_int(12) - fx_mul(skill_, fx_from_int(5));
    // An explosive loosed point-blank catches its owner in the burst.
    const bool explosive_loaded = self.special_ammo > 0 && self.special_kind == ArrowKind::Explosive;
    const bool too_close_to_burst =
        explosive_loaded && distance < config.explosion_radius + shape_bounding_radius(rules.body()) + fx_lit(0.6);

    const bool can_swing = frame.has_sword && self.sword_phase == SwordPhase::Idle && self.sword_lockout == 0;
    // A skilled bot swings for where a foe closing on it will be when the
    // blade comes out, so it lands first at the edge of its reach.
    const Vec2 closing_velocity = frame.target.velocity - self.velocity;
    const fx closing = frame.to_foe.length_sq() > 0 ? -closing_velocity.dot(frame.to_foe.normalized()) : 0;
    const fx anticipation = fx_mul(skill_, fx_mul(fx_max(closing, 0), fx_ratio(rules.sword_startup, kTickRate)));
    // In reach, a swing comes on a share of frames rather than the first,
    // more of them the more skilled: two bots closing on each other otherwise
    // swing on the same frame, and under one-hit rules that trade is a draw
    // every time.
    const std::uint32_t swing_chance = 12 + static_cast<std::uint32_t>(fx_floor_int(fx_mul(skill_, fx_from_int(33))));
    if (can_swing && distance < frame.strike_band + anticipation) {
        if (rng_.below(100) < swing_chance) input.buttons |= kButtonSwing;
    } else if (has_bow && self.sword_phase == SwordPhase::Idle) {
        // A press fires, so only press when the shot is lined up. The button
        // comes up through the cooldown, ready for the next press.
        if (self.ammo > 0 && self.bow_timer == 0 && !frame.line_blocked && !too_close_to_burst &&
            !(last_arrow && distance > last_range)) {
            // Only shoot when the shot is lined up. A low-skill bot is looser
            // about this and wastes arrows it cannot land. Never tighter than
            // half an aim bucket, or a still target between two buckets is
            // never lined up at all.
            const std::int32_t tolerance = static_cast<std::int32_t>(kAngleSteps / kAimBuckets / 2) + 100 +
                                           fx_floor_int(fx_mul(frame.slop, fx_from_int(1500)));
            const std::int32_t offset = angle_diff(input.aim, angle_from_vec(frame.aim_point));
            // A shot comes on a random quarter of lined-up frames, so two bots
            // facing each other do not loose on the same frame and trade,
            // which under one-hit rules is a draw.
            if (offset > -tolerance && offset < tolerance && rng_.below(4) == 0) input.buttons |= kButtonShoot;
        }
    }
}

// No nearer what it is going for in three seconds, with no shot and nothing
// in reach: the short way is walled somewhere, so it tries the long way round
// the side seam for a while.
void ScriptedPolicy::watch_for_stuck(const Frame& frame, bool collecting, const Vec2& to_arrow) {
    const World& world = frame.state.world;
    const fx going_for = collecting ? to_arrow.length() : frame.distance;
    // Only worth trying when the short way goes through the side seam.
    const Vec2 going_to = collecting ? frame.self.position + to_arrow : frame.target.position;
    const bool through_seam = world.wrap_x != 0 && fx_abs(going_to.x - frame.self.position.x) > world.half_width;
    if (--sample_timer_ <= 0) {
        const bool no_nearer = going_for > sample_distance_ - kFxOne;
        if (no_nearer && through_seam && (collecting || frame.line_blocked) && frame.distance > frame.strike_band &&
            detour_timer_ == 0) {
            detour_timer_ = 360;
            // The other way from the short way, which crosses the seam.
            const fx short_way = collecting ? to_arrow.x : frame.to_foe.x;
            detour_dir_ = short_way > 0 ? -1 : 1;
        }
        sample_distance_ = going_for;
        sample_timer_ = 180;
    }
}

// Hold a band just outside sword range: close enough to threaten, far enough
// to see a swing coming. A swordsman without a bow wants to be inside it, and
// an archer without a sword wants real distance. A chest or a spent arrow can
// be worth a detour, and under gravity getting anywhere is a climb or a drop.
void ScriptedPolicy::position(const Frame& frame, PlayerInput& input) {
    const GameState& state = frame.state;
    const PlayerState& self = frame.self;
    const PlayerRules& rules = frame.rules;
    const bool has_bow = frame.has_bow;
    const fx distance = frame.distance;
    const fx strike_band = frame.strike_band;
    const Vec2& to_foe = frame.to_foe;

    fx preferred = fx_mul(strike_band, fx_lit(1.8));
    if (!has_bow) preferred = fx_mul(strike_band, fx_lit(0.7));
    if (!frame.has_sword) preferred = fx_lit(7.0);
    // Wrapped, so closing on an opponent across the seam means stepping
    // through it rather than running the long way around.
    const Vec2 forward = to_foe.normalized();
    const Vec2 sideways = vec_from_angle(static_cast<angle_t>(angle_from_vec(to_foe) + kAngleQuarter));

    // Strafe harder when a wall blocks the shot, to find an open angle.
    const fx strafe_weight = frame.line_blocked ? kFxOne : fx_lit(0.8);
    Vec2 desired = has_bow ? sideways.scaled(fx_mul(fx_from_int(handed(strafe_, to_foe.x)), strafe_weight)) : Vec2();
    if (distance > preferred) {
        desired += forward;
    } else if (distance < fx_mul(preferred, fx_lit(0.65))) {
        desired -= forward;
    }

    // With empty hands and nothing incoming, a pickup the bot can reach
    // first is worth the detour.
    const Pickup* pickup = pickup_worth_taking(state, frame.config, frame.seat);
    if (pickup != nullptr) {
        desired = shortest_delta(self.position, pickup->position, state.world);
    }

    // Spent arrows do not come back by themselves: out of them, the bot goes
    // for the nearest one lying about unless the foe is in sword reach, and
    // short of a full quiver it takes one that is close.
    Vec2 to_arrow;
    const bool short_of_arrows =
        has_bow && self.ammo < rules.bow_max_ammo && rules.bow_regen == 0 && rules.arrow_pickup != 0;
    const bool collecting =
        short_of_arrows && nearest_resting_arrow(state, frame.seat, to_arrow) &&
        ((self.ammo == 0 && distance > strike_band) || to_arrow.length_sq() < fx_sq(fx_from_int(3)) ||
         (self.ammo <= 1 && to_arrow.length_sq() < fx_sq(fx_from_int(6)) && distance > strike_band * 2));
    if (collecting) the_long_way(to_arrow, detour_timer_, detour_dir_, state.world);
    if (collecting) desired = to_arrow;

    watch_for_stuck(frame, collecting, to_arrow);

    const Vec2 heading =
        steer_around_walls(self.position, desired, strafe_, shape_bounding_radius(rules.body()), state.world, to_foe.x);
    set_move_from_vector(input, heading);

    if (frame.gravity && rules.has_jump != 0) {
        if (collecting) {
            // Climbed or dropped to like a foe that cannot be shot.
            navigate(input, state, frame.config, frame.seat, to_arrow, Target{}, false, !(heading == desired),
                     climb_goal_, climb_timer_, air_ticks_);
        } else {
            navigate(input, state, frame.config, frame.seat, to_foe, frame.target, has_bow && !frame.line_blocked,
                     !(heading == desired), climb_goal_, climb_timer_, air_ticks_);
        }
    }
}

PlayerInput ScriptedPolicy::think(const GameState& state, const GameConfig& config, int seat) {
    const PlayerState& self = state.players[seat];
    const PlayerRules& rules = config.player(seat);

    PlayerInput input;
    input.aim = self.aim;
    if (!self.alive) return input;
    air_ticks_ = self.grounded != 0 ? 0 : air_ticks_ + 1;

    const Target target = nearest_enemy(state, config, seat);
    if (target.id < 0) return input;

    Vec2 to_foe = shortest_delta(self.position, target.position, state.world);
    if (detour_timer_ > 0) --detour_timer_;
    the_long_way(to_foe, detour_timer_, detour_dir_, state.world);
    const bool has_bow = rules.has_bow != 0;
    const bool has_dash = rules.has_dash != 0;
    const bool gravity = state.world.platforming();
    const Vec2 aim_point =
        has_bow ? ballistic_aim_point(to_foe, target.velocity, rules.arrow_speed, state.world) : to_foe;
    const Frame frame{state,
                      config,
                      seat,
                      self,
                      rules,
                      rules.has_sword != 0,
                      has_bow,
                      has_dash,
                      gravity,
                      target,
                      to_foe,
                      to_foe.length(),
                      kFxOne - skill_,
                      has_dash && self.dash_lockout == 0 && self.dash_timer == 0 &&
                          (!gravity || self.grounded != 0 || self.air_dashes_left > 0),
                      aim_point,
                      rules.sword_reach + target.radius,
                      wall_blocks(self.position, self.position + aim_point, config.arrow_radius, state.world)};

    take_aim(frame, input);
    const bool evading = respond_to_threat(frame, input);
    if (!evading) attack(frame, input);

    if (--strafe_timer_ <= 0) {
        strafe_ = -strafe_;
        strafe_timer_ = 25 + static_cast<int>(rng_.below(40));
    }
    if (!evading) position(frame, input);
    return input;
}

}  // namespace keyumi
