// The level as it stands this tick.
//
// A ruleset describes how a level starts: the arena's size and which edges
// wrap, the direction and strength of gravity, the interior walls, and the
// one-way platforms. A World is that description copied into the game state at
// reset, and every tick reads the World rather than the ruleset. That is what
// lets the level change mid-round, from a scheduled world event today and from
// a lever, a zone, or a destructible wall later, while a snapshot, a rollback,
// or a replay carries the change with it like any other state.
//
// Wrapping changes what "distance" means. On a wrapping axis there are two
// distances between any pair of points, one each way around, and the
// simulation always means the shorter one. Every relative-position
// computation goes through shortest_delta for that reason: subtracting two
// positions directly is a bug, because two players either side of the seam
// are touching while their coordinates sit a full arena apart.

#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "keyumi/config.hpp"
#include "keyumi/fixed.hpp"

namespace keyumi {

struct World {
    // Copied from the ruleset; nothing changes the arena's size yet.
    fx half_width = 0;
    fx half_height = 0;
    std::int32_t wrap_x = 0;
    std::int32_t wrap_y = 0;

    // One shared direction and two strengths, as in the ruleset.
    fx gravity_player = 0;
    fx gravity_arrow = 0;
    fx terminal_speed = 0;
    angle_t gravity_angle = 0;
    std::uint16_t padding = 0;

    std::int32_t wall_count = 0;
    WallBox walls[kMaxWalls] = {};
    std::int32_t platform_count = 0;
    Platform platforms[kMaxPlatforms] = {};

    // Counts the changes made since reset. Anything that edits the world
    // bumps it, which is how the state hash knows to include the world: until
    // then it is exactly the ruleset's, which the ruleset hash already covers.
    std::uint32_t revision = 0;

    [[nodiscard]] Vec2 down() const { return vec_from_angle(gravity_angle); }
    // Players fall, steer only across gravity, and can jump.
    [[nodiscard]] bool platforming() const { return gravity_player != 0; }
};

static_assert(std::is_trivially_copyable_v<World>);
static_assert(std::is_standard_layout_v<World>);
// Part of the game state, so no padding either; see game_state.hpp.
static_assert(std::has_unique_object_representations_v<World>);

// The level a ruleset starts a round with.
World world_from_config(const GameConfig& config);

// The entries of a fixed pool in use, to loop over or index: what std::span
// would be, without the headers <span> brings along. Some standard libraries
// include all of <string> and <vector> with it, and every file of the tick
// would compile them for one loop over the walls.
template <typename T>
struct ItemView {
    const T* first = nullptr;
    std::size_t count = 0;

    [[nodiscard]] constexpr const T* begin() const { return first; }
    [[nodiscard]] constexpr const T* end() const { return first + count; }
    [[nodiscard]] constexpr std::size_t size() const { return count; }
    [[nodiscard]] constexpr bool empty() const { return count == 0; }
    [[nodiscard]] constexpr const T& operator[](std::size_t index) const { return first[index]; }
};

// The interior walls and one-way platforms in use.
ItemView<WallBox> arena_walls(const World& world);
ItemView<Platform> arena_platforms(const World& world);

namespace detail {

// `value` modulo `extent`, from 0 to extent - 1 whatever the sign of `value`.
constexpr std::int64_t floor_mod(std::int64_t value, std::int64_t extent) {
    const std::int64_t rest = value % extent;
    return rest < 0 ? rest + extent : rest;
}

}  // namespace detail

// Folds a coordinate back into [-half, half) on a wrapping axis. Non-wrapping
// axes are left alone; walls are handled by the collision code instead.
// Nearly every coordinate is in range or one arena out, which one step
// handles. One further out, which a tiny arena makes common, folds the rest
// of the way at once rather than an arena at a time, landing exactly where
// stepping would.
constexpr fx wrap_axis(fx value, fx half, bool wraps) {
    if (!wraps || half <= 0) return value;
    const std::int64_t extent = std::int64_t{half} * 2;
    std::int64_t folded = value;
    folded += folded < -half ? extent : 0;
    folded -= folded >= half ? extent : 0;
    if (folded < -half || folded >= half) folded = detail::floor_mod(folded + half, extent) - half;
    return static_cast<fx>(folded);
}

constexpr Vec2 wrap_position(const Vec2& position, const World& world) {
    return {wrap_axis(position.x, world.half_width, world.wrap_x != 0),
            wrap_axis(position.y, world.half_height, world.wrap_y != 0)};
}

// Folds a displacement to the shorter way around a wrapping axis. A delta
// longer than half the arena always has a shorter counterpart going the other
// direction. One that is exactly half keeps its sign, and one past either end
// lands on that end's side, as stepping an arena at a time would; as above,
// one step and then, for anything further out, the rest at once.
constexpr fx shortest_axis(fx delta, fx half, bool wraps) {
    if (!wraps || half <= 0) return delta;
    const std::int64_t extent = std::int64_t{half} * 2;
    std::int64_t folded = delta;
    folded -= folded > half ? extent : 0;
    folded += folded < -half ? extent : 0;
    if (folded > half) folded = half - detail::floor_mod(half - folded, extent);
    if (folded < -half) folded = detail::floor_mod(folded + half, extent) - half;
    return static_cast<fx>(folded);
}

// Displacement from `from` to `to`, taking the seam when that is shorter.
constexpr Vec2 shortest_delta(const Vec2& from, const Vec2& to, const World& world) {
    return {shortest_axis(to.x - from.x, world.half_width, world.wrap_x != 0),
            shortest_axis(to.y - from.y, world.half_height, world.wrap_y != 0)};
}

}  // namespace keyumi
