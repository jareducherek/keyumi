#include <algorithm>

#include "sim_internal.hpp"

namespace keyumi {
namespace {

using detail::kAxisAligned;

// A cheap first look before the exact wall tests, which cost a square root or
// a few divisions each. Most walls are nowhere near a body, and one clear of
// its bounding box by more than this along either axis cannot touch it. The
// margin is far above any rounding in shape_contact, so the look only skips
// tests that would have said no.
constexpr fx kWallMargin = kFxOne / 256;

bool clear_of_wall(const Vec2& to_wall, const WallBox& box, fx extent_x, fx extent_y) {
    return fx_abs(to_wall.x) > box.half.x + extent_x + kWallMargin ||
           fx_abs(to_wall.y) > box.half.y + extent_y + kWallMargin;
}

// The same look for a point moving `step` from `start`, relative to a box of
// half-extents `half`: a path that stays past one face cannot go in. The slab
// test in point_sweeps_box truncates a division by the step, so a long step
// widens the margin enough to stay clear of that rounding too.
bool path_clear_of_box(const Vec2& start, const Vec2& step, const Vec2& half) {
    const auto clear = [](fx from, fx delta, fx extent) {
        const std::int64_t to = std::int64_t{from} + delta;
        const std::int64_t reach = std::int64_t{extent} + kWallMargin + (fx_abs(delta) >> kFxShift);
        return std::min<std::int64_t>(from, to) > reach || std::max<std::int64_t>(from, to) < -reach;
    };
    return clear(start.x, step.x, half.x) || clear(start.y, step.y, half.y);
}

// The probes that look for something to stand on or lean against, a hair
// from the body.
constexpr fx kProbe = kFxOne / 128;

// What the first pass over the walls in resolve_body learned, so the probe
// passes after it need not work every wall out again. It notes how far clear
// each wall stood along each axis, beyond touching, and the body counts up how
// far it has moved since. A wrapped offset changes by no more than the point
// it is measured from moves, so a wall clear by more than that distance and a
// probe together, plus the margin, cannot touch a probe now.
struct WallClearance {
    std::int64_t x[kMaxWalls];
    std::int64_t y[kMaxWalls];
    std::int64_t moved_x = 0;
    std::int64_t moved_y = 0;

    void note(std::size_t wall, const Vec2& to_wall, const WallBox& box, fx extent_x, fx extent_y) {
        x[wall] = std::int64_t{fx_abs(to_wall.x)} - box.half.x - extent_x;
        y[wall] = std::int64_t{fx_abs(to_wall.y)} - box.half.y - extent_y;
    }
    void move(const Vec2& from, const Vec2& to, const World& world) {
        const Vec2 step = shortest_delta(from, to, world);
        moved_x += fx_abs(step.x);
        moved_y += fx_abs(step.y);
    }
    [[nodiscard]] bool clear_of_probe(std::size_t wall) const {
        return x[wall] > moved_x + kProbe + kWallMargin || y[wall] > moved_y + kProbe + kWallMargin;
    }
};

// Whether a circle of `radius` moving `step` from `from` touches `box`, and
// if so when and on which face, as point_sweeps_box reports them.
bool sweeps_wall(const Vec2& from, const Vec2& step, fx radius, const WallBox& box, const World& world, fx& t,
                 int& axis) {
    const Vec2 start = shortest_delta(box.center, from, world);
    const Vec2 grown(box.half.x + radius, box.half.y + radius);
    if (path_clear_of_box(start, step, grown)) return false;
    return point_sweeps_box(start, step, grown, t, axis);
}

// Resolves one axis against the arena edge. A wrapping axis has no edge, so
// the coordinate just folds around; a solid axis stops the body `extent` from
// it. Returns true when the body is resting against the wall gravity pulls
// toward.
bool resolve_axis(fx& position, fx& velocity, fx half, fx extent, bool wraps, fx gravity_component) {
    if (wraps) {
        position = wrap_axis(position, half, true);
        return false;
    }

    const fx limit = half - extent;
    if (position < -limit) {
        position = -limit;
        if (velocity < 0) velocity = 0;
    } else if (position > limit) {
        position = limit;
        if (velocity > 0) velocity = 0;
    }

    // Grounded is contact, not the frame of impact: someone standing still on
    // the floor is still standing on it. Reading position rather than the
    // velocity transition also survives this being re-resolved after body
    // separation, which would otherwise clear the flag every tick.
    if (gravity_component < 0) return position <= -limit;
    if (gravity_component > 0) return position >= limit;
    return false;
}

// Pushes the body out of every interior wall it overlaps, the shortest way,
// and cancels only the velocity into the wall so it slides along it.
bool resolve_walls(Vec2& position, Vec2& velocity, const Shape& shape, const Vec2& up, const World& world,
                   WallClearance& clearance) {
    const fx extent_x = shape_extent(shape, 0);
    const fx extent_y = shape_extent(shape, 1);
    const ItemView<WallBox> walls = arena_walls(world);
    for (std::size_t wall = 0; wall < walls.size(); ++wall) {
        const WallBox& box = walls[wall];
        // Wrapped, so a box near one side of the seam blocks from both.
        const Vec2 to_wall = shortest_delta(position, box.center, world);
        clearance.note(wall, to_wall, box, extent_x, extent_y);
        if (clear_of_wall(to_wall, box, extent_x, extent_y)) continue;
        const ShapeContact contact = shape_contact(shape, to_wall, Shape::box(box.half));
        if (!contact.touching) continue;

        Vec2 outward = -contact.normal;
        fx depth = contact.depth;
        // A wall that runs into a solid edge has no way out past it there: a
        // push that way would only be clamped back next frame, and a body
        // caught there would stay inside forever. It goes out by the nearest
        // face that leaves it inside the arena instead.
        const auto leaves = [&](const Vec2& at) {
            return (world.wrap_x == 0 && fx_abs(at.x) > world.half_width - shape_extent(shape, 0)) ||
                   (world.wrap_y == 0 && fx_abs(at.y) > world.half_height - shape_extent(shape, 1));
        };
        if (leaves(position + outward.scaled(depth))) {
            fx best = -1;
            for (int axis = 0; axis < 2; ++axis) {
                const fx offset = axis == 0 ? to_wall.x : to_wall.y;  // from the body to the wall's middle
                const fx reach = (axis == 0 ? box.half.x : box.half.y) + shape_extent(shape, axis);
                for (const fx side : {-kFxOne, kFxOne}) {
                    // To just outside the face on `side` of the wall's middle.
                    const fx push = offset + fx_mul(side, reach);
                    const Vec2 step = axis == 0 ? Vec2(push, 0) : Vec2(0, push);
                    if (leaves(position + step) || (best >= 0 && fx_abs(push) >= best)) continue;
                    best = fx_abs(push);
                    outward = step.normalized();
                    depth = best;
                }
            }
            if (best < 0) continue;
        }
        if (depth <= 0) continue;
        const Vec2 before = position;
        position = wrap_position(position + outward.scaled(depth), world);
        clearance.move(before, position, world);
        const fx into = velocity.dot(outward);
        if (into < 0) velocity -= outward.scaled(into);
    }

    // Standing is resting on a top, which leaves the body exactly touching
    // and so not overlapping at all; a probe a hair below finds the support.
    if (up == Vec2()) return false;
    const Vec2 probe = position - up.scaled(kProbe);
    for (std::size_t wall = 0; wall < walls.size(); ++wall) {
        if (clearance.clear_of_probe(wall)) continue;
        const WallBox& box = walls[wall];
        const Vec2 to_wall = shortest_delta(probe, box.center, world);
        if (clear_of_wall(to_wall, box, extent_x, extent_y)) continue;
        const ShapeContact contact = shape_contact(shape, to_wall, Shape::box(box.half));
        if (contact.touching && (-contact.normal).dot(up) > kAxisAligned) return true;
    }
    return false;
}

// Which side across gravity a wall or a solid arena edge touches the body
// on, found the way standing is: with a probe a hair to each side.
int wall_beside(const Vec2& position, const Shape& shape, const Vec2& down, const World& world,
                const WallClearance& clearance) {
    const Vec2 across(-down.y, down.x);
    const fx extent_x = shape_extent(shape, 0);
    const fx extent_y = shape_extent(shape, 1);
    const ItemView<WallBox> walls = arena_walls(world);
    for (const int side : {1, -1}) {
        const Vec2 toward = across.scaled(fx_from_int(side));
        // A solid edge that way.
        const bool along_x = fx_abs(toward.x) > kAxisAligned;
        const bool along_y = fx_abs(toward.y) > kAxisAligned;
        if (along_x && world.wrap_x == 0 &&
            fx_abs(position.x) + shape_extent(shape, 0) + kProbe >= world.half_width && (position.x > 0) == (toward.x > 0)) {
            return side;
        }
        if (along_y && world.wrap_y == 0 &&
            fx_abs(position.y) + shape_extent(shape, 1) + kProbe >= world.half_height && (position.y > 0) == (toward.y > 0)) {
            return side;
        }
        const Vec2 probe = position + toward.scaled(kProbe);
        for (std::size_t wall = 0; wall < walls.size(); ++wall) {
            if (clearance.clear_of_probe(wall)) continue;
            const WallBox& box = walls[wall];
            const Vec2 to_wall = shortest_delta(probe, box.center, world);
            if (clear_of_wall(to_wall, box, extent_x, extent_y)) continue;
            const ShapeContact contact = shape_contact(shape, to_wall, Shape::box(box.half));
            if (contact.touching && contact.normal.dot(toward) > kAxisAligned) return side;
        }
    }
    return 0;
}

fx& component(Vec2& value, int axis) { return axis == 0 ? value.x : value.y; }
fx component(const Vec2& value, int axis) { return axis == 0 ? value.x : value.y; }

// A platform stops motion along its normal: y for a horizontal one, x for a
// vertical one. It only catches anything while gravity runs mostly along that
// normal, and a body lands when its feet cross the platform's line on the way
// down. Both crossings are measured through the seam, so a ledge right by a
// wrapping edge holds a body standing across it.
bool resolve_platforms(Vec2& position, Vec2& velocity, const Vec2& previous, const Shape& shape, const Vec2& down,
                       const World& world) {
    constexpr fx kSlack = kFxOne / 64;
    const fx half[2] = {world.half_width, world.half_height};
    const bool wraps[2] = {world.wrap_x != 0, world.wrap_y != 0};

    bool landed = false;
    for (const Platform& platform : arena_platforms(world)) {
        const int normal = platform.vertical != 0 ? 0 : 1;
        const int along = 1 - normal;
        const fx pull = component(down, normal);
        if (fx_abs(pull) < kAxisAligned) continue;
        // +1 when the walkable side faces the positive end of the normal.
        const int side = pull < 0 ? 1 : -1;
        if (component(velocity, normal) * side > 0) continue;  // rising passes through

        const fx across = shortest_axis(component(position, along) - component(platform.center, along), half[along],
                                        wraps[along]);
        if (fx_abs(across) > platform.half_width) continue;

        const fx feet_extent = shape_extent(shape, normal);
        const fx feet = shortest_axis(component(position, normal) - side * feet_extent -
                                          component(platform.center, normal),
                                      half[normal], wraps[normal]);
        const fx moved =
            shortest_axis(component(position, normal) - component(previous, normal), half[normal], wraps[normal]);
        const fx feet_before = feet - moved;
        if (feet_before * side < -kSlack || feet * side > 0) continue;

        component(position, normal) = wrap_axis(component(position, normal) - feet, half[normal], wraps[normal]);
        component(velocity, normal) = 0;
        landed = true;
    }
    return landed;
}

}  // namespace

namespace detail {

Vec2 closest_point_on_segment(const Vec2& point, const Vec2& from, const Vec2& to) {
    const Vec2 span = to - from;
    const Vec2 offset = point - from;

    const std::int64_t span_length_sq = span.length_sq();
    if (span_length_sq == 0) return from;

    // Projection of `offset` onto `span`, in Q32.32 like span_length_sq, so
    // the two compare directly without rescaling.
    const std::int64_t projection =
        static_cast<std::int64_t>(span.x) * offset.x + static_cast<std::int64_t>(span.y) * offset.y;

    if (projection <= 0) return from;
    if (projection >= span_length_sq) return to;

    const auto t = static_cast<fx>((projection << kFxShift) / span_length_sq);
    return Vec2(from.x + fx_mul(span.x, t), from.y + fx_mul(span.y, t));
}

bool first_wall_hit(const Vec2& from, const Vec2& step, fx radius, const World& world, WallHit& hit) {
    bool found = false;
    for (const WallBox& box : arena_walls(world)) {
        fx t = 0;
        int axis = 0;
        if (!sweeps_wall(from, step, radius, box, world, t, axis)) continue;
        if (!found || t < hit.t) {
            hit = WallHit{t, axis, &box};
            found = true;
        }
    }
    return found;
}

Contact resolve_body(Vec2& position, Vec2& velocity, const Vec2& previous, const Shape& shape, bool falls,
                     bool platforms, bool beside, const World& world) {
    const bool gravity = falls && world.platforming();
    const Vec2 down = gravity ? world.down() : Vec2();

    const bool landed_x = resolve_axis(position.x, velocity.x, world.half_width, shape_extent(shape, 0),
                                       world.wrap_x != 0, down.x);
    const bool landed_y = resolve_axis(position.y, velocity.y, world.half_height, shape_extent(shape, 1),
                                       world.wrap_y != 0, down.y);
    WallClearance clearance;
    const bool on_wall = resolve_walls(position, velocity, shape, -down, world, clearance);
    const Vec2 off_walls = position;
    const bool on_platform = gravity && platforms && resolve_platforms(position, velocity, previous, shape, down, world);

    Contact contact;
    contact.grounded = gravity && (landed_x || landed_y || on_wall || on_platform);
    contact.on_platform = gravity && on_platform;
    if (gravity && beside) {
        clearance.move(off_walls, position, world);
        contact.side = wall_beside(position, shape, down, world, clearance);
    }
    return contact;
}

void apply_gravity(Vec2& velocity, fx magnitude, const World& world) { apply_gravity(velocity, magnitude, world, 0); }

void apply_gravity(Vec2& velocity, fx magnitude, const World& world, fx terminal) {
    if (magnitude == 0) return;

    const Vec2 down = world.down();
    velocity += down.scaled(per_tick(magnitude));

    // Cap only the falling component. Clamping total speed would also throttle
    // a dash or a flat arrow, which have nothing to do with gravity.
    const fx cap = terminal > 0 ? terminal : world.terminal_speed;
    if (cap > 0) {
        const fx falling = velocity.dot(down);
        if (falling > cap) velocity -= down.scaled(falling - cap);
    }
}

void update_world(GameState& state, const GameConfig& config) {
    const int count = std::clamp(config.world_event_count, 0, kMaxWorldEvents);
    for (int i = 0; i < count; ++i) {
        if (ticks_until(config.world_events[i], state.tick) == 0) apply_world_event(state, config.world_events[i]);
    }
}

bool find_clear_spot(GameState& state, const GameConfig& config, fx radius, fx clearance, Vec2& spot) {
    const World& world = state.world;
    const fx range_x = world.half_width - fx_from_int(2);
    const fx range_y = world.half_height - fx_lit(1.5);
    if (range_x <= 0 || range_y <= 0) return false;

    for (int attempt = 0; attempt < 8; ++attempt) {
        const Vec2 candidate(state.rng.range(-range_x, range_x), state.rng.range(-range_y, range_y));
        if (overlaps_wall(candidate, radius, world)) continue;
        bool crowded = false;
        for (int seat = 0; seat < config.active_players(); ++seat) {
            const PlayerState& player = state.players[seat];
            if (player.alive && shortest_delta(candidate, player.position, world).length_sq() < fx_sq(clearance)) {
                crowded = true;
            }
        }
        if (crowded) continue;
        spot = candidate;
        return true;
    }
    return false;
}

}  // namespace detail

World world_from_config(const GameConfig& config) {
    World world;
    world.half_width = config.arena_half_width;
    world.half_height = config.arena_half_height;
    world.wrap_x = config.wrap_x;
    world.wrap_y = config.wrap_y;
    world.gravity_player = config.gravity_player;
    world.gravity_arrow = config.gravity_arrow;
    world.terminal_speed = config.terminal_speed;
    world.gravity_angle = config.gravity_angle;

    world.wall_count = std::clamp(config.wall_count, 0, kMaxWalls);
    std::copy(config.walls, config.walls + world.wall_count, world.walls);

    world.platform_count = std::clamp(config.platform_count, 0, kMaxPlatforms);
    std::copy(config.platforms, config.platforms + world.platform_count, world.platforms);
    return world;
}

void apply_world_event(GameState& state, const WorldEvent& event) {
    World& world = state.world;
    const auto set_wrap = [&](std::int32_t& wraps) { wraps = event.value == 2 ? (wraps == 0 ? 1 : 0) : event.value; };
    Vec2 where;
    switch (event.action) {
        case kWorldGravity: world.gravity_angle = event.angle; break;
        case kWorldTurnGravity: world.gravity_angle = static_cast<angle_t>(world.gravity_angle + event.angle); break;
        case kWorldPlayerGravity: world.gravity_player = event.amount; break;
        case kWorldArrowGravity: world.gravity_arrow = event.amount; break;
        case kWorldWrapX: set_wrap(world.wrap_x); break;
        case kWorldWrapY: set_wrap(world.wrap_y); break;
        case kWorldMoveWall: {
            if (event.target < 0 || event.target >= world.wall_count) return;
            WallBox& box = world.walls[event.target];
            box.center = wrap_position(event.position, world);
            if (event.size != Vec2()) box.half = event.size;
            where = box.center;
            break;
        }
        case kWorldMovePlatform: {
            if (event.target < 0 || event.target >= world.platform_count) return;
            Platform& platform = world.platforms[event.target];
            platform.center = wrap_position(event.position, world);
            if (event.size.x != 0) platform.half_width = event.size.x;
            where = platform.center;
            break;
        }
        default: return;
    }
    ++world.revision;
    detail::emit_fx(state, FxKind::WorldChanged, kNobody, where, world.gravity_angle, 0, event.action);
}

int ticks_until(const WorldEvent& event, std::uint32_t tick) {
    const auto now = static_cast<std::int64_t>(tick);
    if (now <= event.at) return static_cast<int>(event.at - now);
    if (event.every <= 0) return -1;
    const std::int64_t past = (now - event.at) % event.every;
    return past == 0 ? 0 : static_cast<int>(event.every - past);
}

int next_world_event(const GameConfig& config, std::uint32_t tick, int& ticks) {
    int best = -1;
    ticks = -1;
    const int count = std::clamp(config.world_event_count, 0, kMaxWorldEvents);
    for (int i = 0; i < count; ++i) {
        const int until = ticks_until(config.world_events[i], tick);
        if (until >= 0 && (best < 0 || until < ticks)) {
            best = i;
            ticks = until;
        }
    }
    return best;
}

ItemView<WallBox> arena_walls(const World& world) {
    return {world.walls, static_cast<std::size_t>(std::clamp(world.wall_count, 0, kMaxWalls))};
}

ItemView<Platform> arena_platforms(const World& world) {
    return {world.platforms, static_cast<std::size_t>(std::clamp(world.platform_count, 0, kMaxPlatforms))};
}

Vec2 spawn_point(const GameConfig& config, int seat) {
    if (seat < config.spawn_count && seat < kMaxPlayers) return config.spawns[seat];

    // Spread evenly around a circle starting from the left, so two players
    // face each other across the middle and more fill in around them.
    const auto count = static_cast<std::uint32_t>(config.active_players());
    const auto around =
        static_cast<angle_t>(kAngleHalf + static_cast<std::uint32_t>(seat) * (kAngleSteps / count));
    return vec_from_angle(around, config.spawn_separation / 2);
}

bool overlaps_wall(const Vec2& position, fx radius, const World& world) {
    return overlaps_wall(position, Shape::circle(radius), world);
}

bool overlaps_wall(const Vec2& position, const Shape& shape, const World& world) {
    const fx extent_x = shape_extent(shape, 0);
    const fx extent_y = shape_extent(shape, 1);
    for (const WallBox& box : arena_walls(world)) {
        const Vec2 to_wall = shortest_delta(position, box.center, world);
        if (clear_of_wall(to_wall, box, extent_x, extent_y)) continue;
        const ShapeContact contact = shape_contact(shape, to_wall, Shape::box(box.half));
        if (contact.touching && contact.depth > 0) return true;
    }
    return false;
}

bool wall_blocks(const Vec2& from, const Vec2& to, fx radius, const World& world) {
    // Any wall in the way will do, so this stops at the first one rather than
    // looking on for the nearest.
    const Vec2 step = shortest_delta(from, to, world);
    for (const WallBox& box : arena_walls(world)) {
        fx t = 0;
        int axis = 0;
        if (sweeps_wall(from, step, radius, box, world, t, axis)) return true;
    }
    return false;
}

fx ray_distance(const Vec2& origin, const Vec2& direction, fx range, const World& world) {
    fx best = range;
    const Vec2 step = direction.scaled(range);

    detail::WallHit hit;
    if (detail::first_wall_hit(origin, step, 0, world, hit)) best = std::min(best, fx_mul(range, hit.t));

    // Distance covered along `direction` while one coordinate changes by
    // `travel`, if that is shorter than the best so far. Compared before
    // dividing, since a nearly perpendicular ray would overflow the quotient.
    const auto shorter = [&](fx travel, fx heading, fx& distance) {
        const fx speed = fx_abs(heading);
        if (speed == 0) return false;
        if ((static_cast<std::int64_t>(travel) << kFxShift) >= static_cast<std::int64_t>(best) * speed) return false;
        distance = fx_div(travel, speed);
        return true;
    };

    // Solid arena edges, on axes that do not wrap.
    const auto edge = [&](fx position, fx heading, fx half, bool wraps) {
        if (wraps || heading == 0) return;
        const fx room = fx_max(heading > 0 ? half - position : half + position, 0);
        fx distance = 0;
        if (shorter(room, heading, distance)) best = distance;
    };
    edge(origin.x, direction.x, world.half_width, world.wrap_x != 0);
    edge(origin.y, direction.y, world.half_height, world.wrap_y != 0);

    // Platforms, either way through, at the nearest copy across a seam as
    // walls are.
    const fx half[2] = {world.half_width, world.half_height};
    const bool wraps[2] = {world.wrap_x != 0, world.wrap_y != 0};
    for (const Platform& platform : arena_platforms(world)) {
        const int normal = platform.vertical != 0 ? 0 : 1;
        const int along = 1 - normal;
        const fx heading = component(direction, normal);
        if (heading == 0) continue;
        const Vec2 offset = shortest_delta(origin, platform.center, world);
        const fx rise = component(offset, normal);
        if (rise == 0 || (rise > 0) != (heading > 0)) continue;
        fx distance = 0;
        if (!shorter(fx_abs(rise), heading, distance)) continue;
        const fx across = shortest_axis(fx_mul(component(direction, along), distance) - component(offset, along),
                                        half[along], wraps[along]);
        if (fx_abs(across) <= platform.half_width) best = distance;
    }
    return best;
}

std::int64_t distance_sq_point_segment(const Vec2& point, const Vec2& from, const Vec2& to) {
    return (point - detail::closest_point_on_segment(point, from, to)).length_sq();
}

}  // namespace keyumi
