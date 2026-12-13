#include "keyumi/game_state.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

#include "keyumi/simulation.hpp"

namespace keyumi {
namespace {

constexpr std::uint64_t kFnvOffsetBasis = 1469598103934665603ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

constexpr void hash_mix(std::uint64_t& digest, std::uint64_t value) {
    for (int byte = 0; byte < 8; ++byte) {
        digest ^= (value >> (byte * 8)) & 0xFFu;
        digest *= kFnvPrime;
    }
}

constexpr void hash_mix(std::uint64_t& digest, const Vec2& value) {
    hash_mix(digest, static_cast<std::uint64_t>(static_cast<std::uint32_t>(value.x)));
    hash_mix(digest, static_cast<std::uint64_t>(static_cast<std::uint32_t>(value.y)));
}

constexpr void hash_int(std::uint64_t& digest, std::int32_t value) {
    hash_mix(digest, static_cast<std::uint64_t>(static_cast<std::uint32_t>(value)));
}

}  // namespace

std::uint64_t GameState::hash() const {
    // Fields are hashed explicitly rather than as raw bytes so that struct
    // padding, which memcpy preserves but value-initialization does not, can
    // never influence the digest. TickEvents is excluded on purpose: it is
    // output from the last tick, not input to the next one.
    std::uint64_t digest = kFnvOffsetBasis;

    hash_mix(digest, tick);
    hash_mix(digest, static_cast<std::uint64_t>(phase));
    hash_mix(digest, static_cast<std::uint64_t>(static_cast<std::uint8_t>(winner)));
    hash_mix(digest, rng.state);
    hash_mix(digest, arrow_cursor);

    if (world.revision != 0) {
        hash_mix(digest, world.revision);
        hash_int(digest, world.half_width);
        hash_int(digest, world.half_height);
        hash_int(digest, world.wrap_x);
        hash_int(digest, world.wrap_y);
        hash_int(digest, world.gravity_player);
        hash_int(digest, world.gravity_arrow);
        hash_int(digest, world.terminal_speed);
        hash_mix(digest, world.gravity_angle);
        hash_int(digest, world.wall_count);
        for (const WallBox& box : arena_walls(world)) {
            hash_mix(digest, box.center);
            hash_mix(digest, box.half);
        }
        hash_int(digest, world.platform_count);
        for (const Platform& platform : arena_platforms(world)) {
            hash_mix(digest, platform.center);
            hash_int(digest, platform.half_width);
        }
    }

    for (const PlayerState& player : players) {
        if (player.present == 0) {
            hash_mix(digest, 0);
            continue;
        }
        hash_mix(digest, player.position);
        hash_mix(digest, player.velocity);
        hash_mix(digest, player.dash_direction);
        hash_int(digest, player.hp);
        hash_int(digest, player.ammo);
        hash_int(digest, player.ammo_timer);
        hash_int(digest, player.bow_timer);
        hash_int(digest, player.sword_timer);
        hash_int(digest, player.sword_lockout);
        hash_int(digest, player.dash_timer);
        hash_int(digest, player.dash_lockout);
        hash_int(digest, player.special_ammo);
        hash_int(digest, player.air_jumps_left);
        hash_int(digest, player.air_dashes_left);
        hash_int(digest, player.coyote_timer);
        hash_int(digest, player.stomp_timer);
        hash_int(digest, player.jump_buffer);
        hash_int(digest, player.dash_buffer);
        hash_int(digest, player.drop_timer);
        hash_mix(digest, player.sword_hits);
        hash_int(digest, player.sword_hit_count);
        hash_mix(digest, player.aim);
        hash_mix(digest, player.sword_aim);
        hash_mix(digest, static_cast<std::uint64_t>(player.sword_phase));
        hash_mix(digest, player.alive);
        hash_mix(digest, player.grounded);
        hash_mix(digest, player.on_platform);
        hash_mix(digest, player.jumping);
        hash_mix(digest, player.held_buttons);
        hash_int(digest, player.wall_lock);
        hash_int(digest, player.shield_timer);
        hash_mix(digest, player.shield);
        hash_mix(digest, player.wings);
        hash_mix(digest, player.dash_jump_grace);
        hash_mix(digest, static_cast<std::uint64_t>(static_cast<std::uint8_t>(player.wall_side)));
        hash_mix(digest, static_cast<std::uint64_t>(player.special_kind));
    }

    hash_int(digest, pickup_timer);
    for (const std::int32_t score : scores) hash_int(digest, score);
    for (const std::int32_t timer : respawn_timers) hash_int(digest, timer);
    for (const std::uint8_t slot : spawn_slot) hash_mix(digest, slot);
    for (const Pickup& pickup : pickups) {
        if (pickup.active == 0) {
            hash_mix(digest, 0);
            continue;
        }
        hash_mix(digest, pickup.position);
        hash_mix(digest, pickup.velocity);
        hash_int(digest, pickup.life);
        hash_mix(digest, static_cast<std::uint64_t>(pickup.kind));
        hash_mix(digest, static_cast<std::uint64_t>(pickup.type));
    }

    for (const Arrow& arrow : arrows) {
        // Inactive slots retain stale values; skipping them keeps the digest
        // dependent only on what the simulation can still observe.
        if (arrow.active == 0) {
            hash_mix(digest, 0);
            continue;
        }
        hash_mix(digest, arrow.position);
        hash_mix(digest, arrow.velocity);
        hash_int(digest, arrow.life);
        hash_int(digest, arrow.damage);
        hash_int(digest, arrow.bounces);
        hash_mix(digest, arrow.owner);
        hash_mix(digest, arrow.active);
        hash_mix(digest, static_cast<std::uint64_t>(arrow.kind));
        hash_mix(digest, static_cast<std::uint64_t>(arrow.state));
    }

    for (const Monster& monster : monsters) {
        if (monster.active == 0) {
            hash_mix(digest, 0);
            continue;
        }
        hash_mix(digest, monster.position);
        hash_mix(digest, monster.velocity);
        hash_int(digest, monster.hp);
        hash_int(digest, monster.timer);
        for (const std::int32_t cooldown : monster.cooldowns) hash_int(digest, cooldown);
        hash_int(digest, monster.move_timer);
        hash_int(digest, monster.contact_timer);
        hash_int(digest, monster.stun);
        hash_int(digest, monster.drop_timer);
        for (const std::int32_t memory : monster.memory) hash_int(digest, memory);
        hash_mix(digest, monster.facing);
        hash_mix(digest, static_cast<std::uint64_t>(monster.phase));
        hash_mix(digest, monster.kind);
        hash_mix(digest, monster.ability);
        hash_mix(digest, monster.grounded);
        hash_mix(digest, monster.hit_mask);
        hash_mix(digest, monster.wave);
        hash_mix(digest, monster.summoner);
        hash_mix(digest, monster.last_attacker);
        hash_mix(digest, monster.emerging);
    }

    hash_int(digest, stage.index);
    hash_int(digest, stage.elapsed);
    hash_int(digest, stage.intermission);
    for (const std::int32_t started : stage.wave_started) hash_int(digest, started);
    for (const std::int32_t spawned : stage.spawned) hash_int(digest, spawned);

    return digest;
}

Vec2 seat_spawn(const GameState& state, const GameConfig& config, int seat) {
    if (config.spawn_count <= 0) return spawn_point(config, seat);
    return config.spawns[std::min<int>(state.spawn_slot[seat], std::min(config.spawn_count, kMaxPlayers) - 1)];
}

void respawn_player(GameState& state, const GameConfig& config, int seat, std::int32_t hp) {
    respawn_player_at(state, config, seat, hp, seat_spawn(state, config, seat));
}

void respawn_player_at(GameState& state, const GameConfig& config, int seat, std::int32_t hp, const Vec2& position) {
    PlayerState& player = state.players[seat];
    const PlayerRules& rules = config.player(seat);

    // Zeroed rather than assigned from a temporary, so a respawned player is
    // byte-identical to a freshly reset one.
    std::memset(&player, 0, sizeof(player));
    player.present = 1;
    player.position = position;
    // Face the center, or straight ahead for a spawn that sits on it.
    const Vec2 to_center(-position.x, -position.y);
    player.aim = to_center.length_sq() > 0 ? angle_from_vec(to_center) : angle_t{0};
    player.sword_aim = player.aim;
    player.hp = hp > rules.max_hp ? rules.max_hp : hp;
    player.ammo = rules.bow_max_ammo;
    if (rules.start_arrows > 0 && rules.start_arrows < kArrowKindCount) {
        player.special_kind = static_cast<ArrowKind>(rules.start_arrows);
        player.special_ammo = rules.bow_max_ammo;
    }
    player.air_jumps_left = rules.air_jumps;
    player.air_dashes_left = rules.air_dashes;
    player.shield = static_cast<std::uint8_t>(rules.start_shield < 0 ? 0 : (rules.start_shield > 255 ? 255 : rules.start_shield));
    player.wings = rules.start_wings != 0 ? 1 : 0;
    player.sword_phase = SwordPhase::Idle;
    player.alive = 1;
}

void game_state_reset(GameState& state, const GameConfig& config, std::uint64_t seed) {
    // Zeroing first means padding bytes are defined, so a memcpy snapshot
    // compares equal to a freshly reset state with the same contents.
    std::memset(&state, 0, sizeof(state));

    state.tick = 0;
    state.phase = MatchPhase::Playing;
    state.winner = -1;
    state.arrow_cursor = 0;
    state.rng.seed(seed);
    state.world = world_from_config(config);
    state.pickup_timer = config.pickup_interval;
    for (std::int32_t& started : state.stage.wave_started) started = -1;

    const int count = config.active_players();
    for (int seat = 0; seat < kMaxPlayers; ++seat) state.spawn_slot[seat] = static_cast<std::uint8_t>(seat);
    bool free_for_all = !config.pvm() && count >= 3 && config.spawn_count >= count;
    for (int seat = 0; seat < count; ++seat) free_for_all = free_for_all && config.player(seat).team < 0;
    if (free_for_all) {
        const int slots = std::min(config.spawn_count, kMaxPlayers);
        std::uint8_t order[kMaxPlayers];
        for (int slot = 0; slot < slots; ++slot) order[slot] = static_cast<std::uint8_t>(slot);
        for (int slot = slots - 1; slot > 0; --slot) {
            const int other = static_cast<int>(state.rng.below(static_cast<std::uint32_t>(slot + 1)));
            std::swap(order[slot], order[other]);
        }
        for (int seat = 0; seat < count; ++seat) state.spawn_slot[seat] = order[seat];
    }
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if (seat < count && !config.is_rival(seat)) {
            respawn_player(state, config, seat, config.player(seat).max_hp);
        } else {
            // Past the player count, or a rival not yet come in.
            PlayerState& absent = state.players[seat];
            absent.present = 0;
            absent.alive = 0;
        }
    }
}

}  // namespace keyumi
