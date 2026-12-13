#include "keyumi/map_check.hpp"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "keyumi/game_state.hpp"
#include "keyumi/simulation.hpp"
#include "keyumi/world.hpp"

namespace keyumi {
namespace {

std::string format_point(const Vec2& point) {
    char text[64];
    std::snprintf(text, sizeof text, "(%.2f, %.2f)", static_cast<double>(fx_to_float(point.x)),
                  static_cast<double>(fx_to_float(point.y)));
    return text;
}

bool box_inside(const WallBox& inner, const WallBox& outer) {
    return inner.center.x - inner.half.x >= outer.center.x - outer.half.x &&
           inner.center.x + inner.half.x <= outer.center.x + outer.half.x &&
           inner.center.y - inner.half.y >= outer.center.y - outer.half.y &&
           inner.center.y + inner.half.y <= outer.center.y + outer.half.y;
}

bool point_in_box(const Vec2& point, const WallBox& box) {
    return fx_abs(point.x - box.center.x) <= box.half.x && fx_abs(point.y - box.center.y) <= box.half.y;
}

bool inside_arena(const Vec2& point, const World& world) {
    return (world.wrap_x != 0 || fx_abs(point.x) <= world.half_width) &&
           (world.wrap_y != 0 || fx_abs(point.y) <= world.half_height);
}

// ---- Top-down: a flood fill of where the body fits ------------------------

constexpr fx kCell = kFxHalf;

struct Grid {
    int columns = 0;
    int rows = 0;
    std::vector<std::uint8_t> open;
    std::vector<int> region;

    Vec2 center(int column, int row, const World& world) const {
        return {-world.half_width + kCell / 2 + kCell * column, -world.half_height + kCell / 2 + kCell * row};
    }
};

Grid flood(const World& world, const Shape& body) {
    Grid grid;
    grid.columns = std::max(1, static_cast<int>((world.half_width * 2) / kCell));
    grid.rows = std::max(1, static_cast<int>((world.half_height * 2) / kCell));
    const auto cells = static_cast<std::size_t>(grid.columns) * static_cast<std::size_t>(grid.rows);
    grid.open.assign(cells, 0);
    grid.region.assign(cells, -1);
    const fx reach_x = shape_extent(body, 0);
    const fx reach_y = shape_extent(body, 1);
    for (int row = 0; row < grid.rows; ++row) {
        for (int column = 0; column < grid.columns; ++column) {
            const Vec2 at = grid.center(column, row, world);
            const bool fits_x = world.wrap_x != 0 || fx_abs(at.x) + reach_x <= world.half_width;
            const bool fits_y = world.wrap_y != 0 || fx_abs(at.y) + reach_y <= world.half_height;
            grid.open[static_cast<std::size_t>(row * grid.columns + column)] =
                fits_x && fits_y && !overlaps_wall(at, body, world) ? 1 : 0;
        }
    }

    int regions = 0;
    for (std::size_t start = 0; start < cells; ++start) {
        if (grid.open[start] == 0 || grid.region[start] >= 0) continue;
        std::vector<int> stack{static_cast<int>(start)};
        grid.region[start] = regions;
        while (!stack.empty()) {
            const int cell = stack.back();
            stack.pop_back();
            const int column = cell % grid.columns;
            const int row = cell / grid.columns;
            const int steps[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& step : steps) {
                int next_column = column + step[0];
                int next_row = row + step[1];
                if (next_column < 0 || next_column >= grid.columns) {
                    if (world.wrap_x == 0) continue;
                    next_column = (next_column + grid.columns) % grid.columns;
                }
                if (next_row < 0 || next_row >= grid.rows) {
                    if (world.wrap_y == 0) continue;
                    next_row = (next_row + grid.rows) % grid.rows;
                }
                const int next = next_row * grid.columns + next_column;
                const auto index = static_cast<std::size_t>(next);
                if (grid.open[index] == 0 || grid.region[index] >= 0) continue;
                // A wall thinner than a cell can sit between two open cells.
                const Vec2 from = grid.center(column, row, world);
                const Vec2 between = wrap_position(from + shortest_delta(from, grid.center(next_column, next_row, world), world).scaled(kFxHalf), world);
                if (overlaps_wall(between, body, world)) continue;
                grid.region[index] = regions;
                stack.push_back(next);
            }
        }
        ++regions;
    }
    return grid;
}

// The region of the open cell nearest `point`, within a cell and a half, or
// -1 when the body fits nowhere near it.
int region_at(const Grid& grid, const Vec2& point, const World& world) {
    const int column = fx_floor_int(fx_div(point.x + world.half_width, kCell));
    const int row = fx_floor_int(fx_div(point.y + world.half_height, kCell));
    int best = -1;
    std::int64_t best_distance = 0;
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const int c = column + dx;
            const int r = row + dy;
            if (c < 0 || c >= grid.columns || r < 0 || r >= grid.rows) continue;
            const auto index = static_cast<std::size_t>(r * grid.columns + c);
            if (grid.open[index] == 0) continue;
            const std::int64_t distance = shortest_delta(point, grid.center(c, r, world), world).length_sq();
            if (best < 0 || distance < best_distance) {
                best = grid.region[index];
                best_distance = distance;
            }
        }
    }
    return best;
}

// ---- Under gravity: the movement code, run from every place to stand -----

// A short burst of input: walk, jump, air jump, dash, or drop, with the
// stick held across gravity in `direction` throughout, and then either kept
// held or let go while the player comes down.
struct Burst {
    int direction = 0;  // -1, 0, or 1 across gravity
    int length = 0;     // ticks of input before letting the player land
    int jump_hold = 0;  // ticks jump is held from the start; 0 for no jump
    int air_jump_at = -1;
    int dash_at = -1;
    int drift_after = 0;  // ticks before the stick is pushed
    bool drop = false;
    bool keep_steering = false;
    bool dash_up = false;  // the dash goes up, and across with the stick
};

std::vector<Burst> bursts() {
    std::vector<Burst> list;
    for (const int direction : {-1, 1}) {
        for (const int length : {8, 20, 40}) list.push_back(Burst{direction, length, 0, -1, -1, 0, false, false});
        list.push_back(Burst{direction, 6, 0, -1, 0, 0, false, false});
        for (const bool keep : {false, true}) {
            list.push_back(Burst{direction, 30, 0, -1, 0, 0, false, keep});
            list.push_back(Burst{direction, 30, 30, 14, 22, 0, false, keep});
            list.push_back(Burst{direction, 30, 30, 22, -1, 10, false, keep});
        }
    }
    for (const int direction : {-1, 0, 1}) {
        for (const int hold : {4, 30}) {
            for (const int air : {-1, 14, 24}) {
                for (const bool keep : {false, true}) {
                    if (direction == 0 && keep) continue;
                    list.push_back(Burst{direction, 30, hold, air, -1, 0, false, keep});
                }
            }
        }
        list.push_back(Burst{direction, 10, 0, -1, -1, 0, true, direction != 0});
        list.push_back(Burst{direction, 30, 30, 24, -1, 18, false, true});
        // The air dash as a second jump, up or up and across, early or at
        // the top of the jump.
        for (const int dash_at : {12, 22, 28}) {
            list.push_back(Burst{direction, 36, 30, -1, dash_at, 0, false, direction != 0, true});
        }
    }
    return list;
}

struct Steering {
    Vec2 down;
    PlayerInput across[3];  // stick pushed toward -1, 0, and +1 across gravity
    PlayerInput toward_floor;
    PlayerInput up[3];      // up, and up and across either way
};

std::int8_t stick(fx value) { return static_cast<std::int8_t>(value > kFxHalf / 2 ? 1 : (value < -kFxHalf / 2 ? -1 : 0)); }

Steering steering_for(const World& world) {
    Steering steering;
    steering.down = world.down();
    const Vec2 across(-steering.down.y, steering.down.x);
    for (int side = 0; side < 3; ++side) {
        const fx sign = fx_from_int(side - 1);
        steering.across[side].move_x = stick(fx_mul(across.x, sign));
        steering.across[side].move_y = stick(fx_mul(across.y, sign));
    }
    steering.toward_floor.move_x = stick(steering.down.x);
    steering.toward_floor.move_y = stick(steering.down.y);
    for (int side = 0; side < 3; ++side) {
        const Vec2 heading = across.scaled(fx_from_int(side - 1)) - steering.down;
        steering.up[side].move_x = stick(heading.normalized().x);
        steering.up[side].move_y = stick(heading.normalized().y);
    }
    return steering;
}

PlayerInput burst_input(const Burst& burst, const Steering& steering, int tick) {
    PlayerInput input;
    if (tick < burst.length || burst.keep_steering) {
        if (tick >= burst.drift_after) input = steering.across[burst.direction + 1];
    }
    if (tick < burst.length) {
        if (burst.drop && tick < 2) {
            input.move_x = steering.toward_floor.move_x;
            input.move_y = steering.toward_floor.move_y;
            input.buttons |= kButtonJump;
        }
        const bool first_jump = tick < std::min(burst.jump_hold, burst.air_jump_at < 0 ? burst.jump_hold : burst.air_jump_at - 1);
        const bool second_jump = burst.air_jump_at >= 0 && tick >= burst.air_jump_at;
        if (first_jump || second_jump) input.buttons |= kButtonJump;
        if (burst.dash_at >= 0 && tick == burst.dash_at) {
            input.buttons |= kButtonDash;
            if (burst.dash_up) {
                input.move_x = steering.up[burst.direction + 1].move_x;
                input.move_y = steering.up[burst.direction + 1].move_y;
            }
        }
    }
    return input;
}

struct Landing {
    GameState state;
    Vec2 position;
};

using Key = std::pair<int, int>;
Key key_of(const Vec2& position) { return {fx_floor_int(position.x * 2), fx_floor_int(position.y * 2)}; }

// Runs `state` with no input until the player stands still on something.
bool settle(GameState& state, const GameConfig& config, int limit) {
    PlayerInput inputs[kMaxPlayers] = {};
    for (int tick = 0; tick < limit; ++tick) {
        const PlayerState& player = state.players[0];
        if (player.grounded != 0 && player.velocity.length_sq() < fx_sq(kFxHalf)) return true;
        simulate_tick(state, config, inputs);
    }
    return false;
}

class Explorer {
public:
    Explorer(const GameConfig& config) : config_(config), list_(bursts()) {}

    // The landing a player put at `at` comes to, or -1 if they never land.
    int add_start(const GameState& blank, const Vec2& at) {
        GameState state = blank;
        state.players[0].position = at;
        state.players[0].velocity = Vec2();
        if (!settle(state, config_, 600)) return -1;
        return add(state);
    }

    void explore(std::size_t cap) {
        for (std::size_t next = 0; next < nodes_.size() && nodes_.size() < cap; ++next) {
            const Steering steering = steering_for(nodes_[next].state.world);
            for (const Burst& burst : list_) {
                GameState state = nodes_[next].state;
                PlayerInput inputs[kMaxPlayers] = {};
                int tick = 0;
                bool landed = false;
                for (; tick < 360; ++tick) {
                    inputs[0] = burst_input(burst, steering, tick);
                    simulate_tick(state, config_, inputs);
                    if (state.players[0].alive == 0) break;
                    if (tick >= burst.length && state.players[0].grounded != 0) {
                        landed = settle(state, config_, 120);
                        break;
                    }
                }
                if (!landed) continue;
                const int landing = add(state);
                edges_[next].push_back(landing);
            }
        }
    }

    // Nodes reachable from `from`, including standing places a short walk
    // along the same floor from one already reached.
    std::vector<bool> reachable(int from) const {
        std::vector<bool> seen(nodes_.size(), false);
        std::deque<int> queue{from};
        seen[static_cast<std::size_t>(from)] = true;
        while (!queue.empty()) {
            const int node = queue.front();
            queue.pop_front();
            auto visit = [&](int other) {
                if (seen[static_cast<std::size_t>(other)]) return;
                seen[static_cast<std::size_t>(other)] = true;
                queue.push_back(other);
            };
            for (const int other : edges_[static_cast<std::size_t>(node)]) visit(other);
            for (std::size_t other = 0; other < nodes_.size(); ++other) {
                if (same_floor(nodes_[static_cast<std::size_t>(node)], nodes_[other])) visit(static_cast<int>(other));
            }
        }
        return seen;
    }

    std::size_t size() const { return nodes_.size(); }

private:
    int add(const GameState& state) {
        const Vec2 position = state.players[0].position;
        const Key key = key_of(position);
        const auto found = index_.find(key);
        if (found != index_.end()) return found->second;
        const int index = static_cast<int>(nodes_.size());
        nodes_.push_back(Landing{state, position});
        edges_.emplace_back();
        index_[key] = index;
        return index;
    }

    bool same_floor(const Landing& a, const Landing& b) const {
        const World& world = a.state.world;
        const Vec2 delta = shortest_delta(a.position, b.position, world);
        const Vec2 down = world.down();
        const Vec2 across(-down.y, down.x);
        return fx_abs(delta.dot(down)) < kFxOne / 8 && fx_abs(delta.dot(across)) <= fx_from_int(1) + kFxHalf &&
               !wall_blocks(a.position, b.position, kFxOne / 4, world);
    }

    const GameConfig& config_;
    std::vector<Burst> list_;
    std::vector<Landing> nodes_;
    std::vector<std::vector<int>> edges_;
    std::map<Key, int> index_;
};

}  // namespace

std::vector<std::string> check_level(const GameConfig& level, int seats) {
    std::vector<std::string> problems;
    const World world = world_from_config(level);
    const auto walls = arena_walls(world);
    const auto platforms = arena_platforms(world);

    for (std::size_t i = 0; i < walls.size(); ++i) {
        const std::string name = "wall " + std::to_string(i + 1);
        if (!inside_arena(walls[i].center, world)) problems.push_back(name + " is outside the arena");
        for (std::size_t j = 0; j < walls.size(); ++j) {
            if (i == j || !box_inside(walls[i], walls[j])) continue;
            if (box_inside(walls[j], walls[i]) && j < i) continue;
            problems.push_back(name + " lies inside wall " + std::to_string(j + 1));
        }
    }
    for (std::size_t i = 0; i < platforms.size(); ++i) {
        const Platform& platform = platforms[i];
        const Vec2 along = platform.vertical != 0 ? Vec2(0, platform.half_width) : Vec2(platform.half_width, 0);
        if (!inside_arena(platform.center, world)) {
            problems.push_back("ledge " + std::to_string(i + 1) + " is outside the arena");
        }
        for (std::size_t j = 0; j < walls.size(); ++j) {
            if (point_in_box(platform.center - along, walls[j]) && point_in_box(platform.center + along, walls[j])) {
                problems.push_back("ledge " + std::to_string(i + 1) + " is buried in wall " + std::to_string(j + 1));
            }
        }
    }

    // Where players start: the listed spawns, or the default circle for as
    // many seats as the level is for.
    GameConfig seated = level;
    seated.player_count = std::max(1, std::min(seats, kMaxPlayers));
    const int spawn_count = level.spawn_count > 0 ? level.spawn_count : seated.active_players();
    std::vector<Vec2> spawns;
    for (int seat = 0; seat < spawn_count; ++seat) spawns.push_back(spawn_point(seated, seat));

    const Shape body = level.player(0).body();
    bool spawns_sound = true;
    for (std::size_t i = 0; i < spawns.size(); ++i) {
        const std::string name = "spawn " + std::to_string(i + 1) + " at " + format_point(spawns[i]);
        if (!inside_arena(spawns[i], world)) {
            problems.push_back(name + " is outside the arena");
            spawns_sound = false;
        } else if (overlaps_wall(spawns[i], body, world)) {
            problems.push_back(name + " is inside a wall");
            spawns_sound = false;
        }
    }
    for (int i = 0; i < level.monster_spawn_count; ++i) {
        const Vec2 at = level.monster_spawns[i];
        const std::string name = "monster entrance " + std::to_string(i + 1) + " at " + format_point(at);
        if (!inside_arena(at, world)) {
            problems.push_back(name + " is outside the arena");
        } else if (overlaps_wall(at, kFxOne / 4, world)) {
            problems.push_back(name + " is inside a wall");
        }
    }
    if (!spawns_sound || spawns.size() < 2) return problems;

    if (!world.platforming()) {
        const Grid grid = flood(world, body);
        const int home = region_at(grid, spawns[0], world);
        for (std::size_t i = 1; i < spawns.size(); ++i) {
            if (region_at(grid, spawns[i], world) != home) {
                problems.push_back("spawn " + std::to_string(i + 1) + " cannot be reached from spawn 1");
            }
        }
        if (level.pvm()) {
            for (int i = 0; i < level.monster_spawn_count; ++i) {
                if (region_at(grid, level.monster_spawns[i], world) != home) {
                    problems.push_back("monster entrance " + std::to_string(i + 1) +
                                       " cannot be reached from the players' spawns");
                }
            }
        }
        return problems;
    }

    // One player alone, in a match that never ends, in the level as the
    // round starts.
    GameConfig solo = level;
    solo.player_count = 1;
    solo.mode = kModePvp;
    solo.stage_count = 0;
    solo.round_time = 0;
    solo.pickup_interval = 0;
    solo.world_event_count = 0;
    GameState blank;
    game_state_reset(blank, solo, 1);

    Explorer explorer(solo);
    std::vector<int> starts;
    for (std::size_t i = 0; i < spawns.size(); ++i) {
        const int start = explorer.add_start(blank, spawns[i]);
        if (start < 0) problems.push_back("spawn " + std::to_string(i + 1) + " never lands anywhere");
        starts.push_back(start);
    }
    if (starts[0] < 0) return problems;
    explorer.explore(600);

    const std::vector<bool> from_first = explorer.reachable(starts[0]);
    for (std::size_t i = 1; i < starts.size(); ++i) {
        if (starts[i] < 0) continue;
        const std::string name = "spawn " + std::to_string(i + 1);
        if (!from_first[static_cast<std::size_t>(starts[i])]) {
            problems.push_back(name + " cannot be reached from spawn 1");
        } else if (!explorer.reachable(starts[i])[static_cast<std::size_t>(starts[0])]) {
            problems.push_back("spawn 1 cannot be reached from " + name);
        }
    }
    return problems;
}

}  // namespace keyumi
