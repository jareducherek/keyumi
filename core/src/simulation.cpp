// The tick order and the rules for when a round is over. The mechanics live
// beside this file, split by concern; see sim_internal.hpp for the map.

#include "keyumi/simulation.hpp"

#include <algorithm>
#include <limits>

#include "keyumi/brains.hpp"
#include "sim_internal.hpp"

namespace keyumi {
namespace detail {

void emit_fx(GameState& state, FxKind kind, int source, const Vec2& position, angle_t direction, std::int32_t amount,
             int detail) {
    TickEvents& events = state.events;
    if (events.fx_count >= kMaxFxEvents) return;
    FxEvent& fx = events.fx[events.fx_count++];
    fx.position = position;
    fx.kind = kind;
    fx.seat = static_cast<std::uint8_t>(source);
    fx.detail = static_cast<std::uint8_t>(detail);
    fx.direction = direction;
    fx.amount = static_cast<std::int16_t>(amount);
}

}  // namespace detail

namespace {

void finish(GameState& state, int winner) {
    state.phase = MatchPhase::Finished;
    state.winner = static_cast<std::int8_t>(winner);
}

// Players against monsters: everyone down is a loss, every stage cleared is
// a win, and running out the clock counts for the monsters.
void check_pvm_end(GameState& state, const GameConfig& config) {
    bool anyone_alive = false;
    for (int seat = 0; seat < config.party_size(); ++seat) anyone_alive |= state.players[seat].alive != 0;
    if (!anyone_alive) {
        finish(state, kTeamMonsters);
        return;
    }
    if (config.stage_count > 0 && state.stage.index >= config.stage_count) {
        finish(state, config.team_of_player(0));
        return;
    }
    if (config.round_time > 0 && static_cast<std::int32_t>(state.tick) >= config.round_time) {
        finish(state, kTeamMonsters);
    }
}

// Headhunters: the first team to the kills wins, and the clock goes to the
// team with the most. Nobody stays down, so standing counts for nothing.
void check_headhunters_end(GameState& state, const GameConfig& config) {
    std::int32_t score[kMaxPlayers] = {};
    bool present[kMaxPlayers] = {};
    for (int seat = 0; seat < config.active_players(); ++seat) {
        const int team = config.team_of_player(seat);
        present[team] = true;
        score[team] += state.scores[seat];
    }
    std::int32_t best = std::numeric_limits<std::int32_t>::min();
    int leader = -1;
    bool tied = false;
    for (int team = 0; team < kMaxPlayers; ++team) {
        if (!present[team]) continue;
        if (score[team] > best) {
            best = score[team];
            leader = team;
            tied = false;
        } else if (score[team] == best) {
            tied = true;
        }
    }
    const bool timed_out = config.round_time > 0 && static_cast<std::int32_t>(state.tick) >= config.round_time;
    if (best >= config.kills_to_win || timed_out) finish(state, tied ? -1 : leader);
}

// Headhunters: a fallen player comes back once its timer runs out, at the
// spawn farthest from every foe still standing, untouchable for a moment. A
// rival comes in the same way, through the monsters' entrances.
void respawn_fallen(GameState& state, const GameConfig& config) {
    for (int seat = 0; seat < config.active_players(); ++seat) {
        if (state.players[seat].alive != 0 || state.respawn_timers[seat] <= 0) continue;
        if (--state.respawn_timers[seat] > 0) continue;

        const bool rival = config.is_rival(seat);
        const bool entrances = rival && config.monster_spawn_count > 0;
        const int spots = entrances              ? std::min(config.monster_spawn_count, kMaxMonsterSpawns)
                          : config.spawn_count > 0 ? std::min(config.spawn_count, kMaxPlayers)
                                                   : config.active_players();
        const Vec2 own = seat_spawn(state, config, seat);
        Vec2 best_spot = own;
        std::int64_t best = -1;
        std::int64_t best_home = std::numeric_limits<std::int64_t>::max();
        for (int spot = 0; spot < spots; ++spot) {
            const Vec2 at = entrances               ? config.monster_spawns[spot]
                            : config.spawn_count > 0 ? config.spawns[spot]
                                                     : spawn_point(config, spot);
            if (entrances && overlaps_wall(at, config.player(seat).body(), state.world)) continue;
            std::int64_t nearest = std::numeric_limits<std::int64_t>::max();
            for (int other = 0; other < config.active_players(); ++other) {
                if (other == seat || state.players[other].alive == 0) continue;
                if (config.team_of_player(other) == config.team_of_player(seat)) continue;
                nearest = std::min(nearest, shortest_delta(at, state.players[other].position, state.world).length_sq());
            }
            // A tie goes to the spot nearer the seat's own spawn, which a
            // mirrored match mirrors, rather than to whichever is listed first.
            const std::int64_t home = shortest_delta(at, own, state.world).length_sq();
            if (nearest > best || (nearest == best && home < best_home)) {
                best = nearest;
                best_home = home;
                best_spot = at;
            }
        }
        const PlayerRules& rules = config.player(seat);
        respawn_player_at(state, config, seat, rules.max_hp, best_spot);
        state.players[seat].shield_timer = std::max(rules.shield_invulnerable, kTickRate);
        if (rival) {
            PlayerState& arrived = state.players[seat];
            arrived.shield = static_cast<std::uint8_t>(std::clamp(config.rival_shields, 0, 255));
            if (config.rival_arrows > 0 && config.rival_arrows < kArrowKindCount) {
                arrived.special_kind = static_cast<ArrowKind>(config.rival_arrows);
                arrived.special_ammo = rules.bow_max_ammo;
            }
            if (config.rival_wings != 0) arrived.wings = 1;
        }
        detail::emit_fx(state, FxKind::Respawn, seat, best_spot);
    }
}

// Players against each other: the last team standing wins, and a timeout
// goes to the team with the most health left between them.
void check_pvp_end(GameState& state, const GameConfig& config) {
    if (config.kills_to_win > 0) {
        check_headhunters_end(state, config);
        return;
    }
    bool present[kMaxPlayers] = {};
    bool standing[kMaxPlayers] = {};
    std::int32_t health[kMaxPlayers] = {};
    for (int seat = 0; seat < config.active_players(); ++seat) {
        const int team = config.team_of_player(seat);
        present[team] = true;
        if (state.players[seat].alive != 0) {
            standing[team] = true;
            health[team] += state.players[seat].hp;
        }
    }

    int teams = 0;
    int teams_standing = 0;
    int last_standing = -1;
    for (int team = 0; team < kMaxPlayers; ++team) {
        teams += present[team] ? 1 : 0;
        if (standing[team]) {
            ++teams_standing;
            last_standing = team;
        }
    }

    // A match with one team in it is practice: nobody can be the last one
    // standing, so it only ends on the clock.
    if (teams >= 2 && teams_standing <= 1) {
        finish(state, teams_standing == 1 ? last_standing : -1);
        return;
    }

    if (config.round_time > 0 && static_cast<std::int32_t>(state.tick) >= config.round_time) {
        std::int32_t best = -1;
        int leader = -1;
        bool tied = false;
        for (int team = 0; team < kMaxPlayers; ++team) {
            if (!present[team]) continue;
            if (health[team] > best) {
                best = health[team];
                leader = team;
                tied = false;
            } else if (health[team] == best) {
                tied = true;
            }
        }
        finish(state, tied ? -1 : leader);
    }
}

}  // namespace

void simulate_tick(GameState& state, const GameConfig& config, const PlayerInput* inputs) {
    if (state.finished()) return;
    MonsterInput monster_inputs[kMaxMonsters];
    think_monsters(state, config, monster_inputs);
    simulate_tick(state, config, inputs, monster_inputs);
}

void simulate_tick(GameState& state, const GameConfig& config, const PlayerInput* inputs,
                   const MonsterInput* monster_inputs) {
    if (state.finished()) return;

    state.events = TickEvents{};
    const int players = config.active_players();

    // A press is the frame a button goes down. Recorded once, up front, so
    // movement and actions agree about which presses are new.
    std::uint8_t pressed[kMaxPlayers] = {};
    for (int seat = 0; seat < players; ++seat) {
        PlayerState& player = state.players[seat];
        pressed[seat] = static_cast<std::uint8_t>(inputs[seat].buttons & ~player.held_buttons);
        player.held_buttons = inputs[seat].buttons;
    }
    detail::update_world(state, config);

    for (int seat = 0; seat < players; ++seat) {
        detail::advance_player_timers(state, config, seat);
    }
    if ((config.kills_to_win > 0 && !config.pvm()) || config.rivals() > 0) respawn_fallen(state, config);

    for (int seat = 0; seat < players; ++seat) {
        if (!state.players[seat].alive) continue;
        detail::move_player(state, config, seat, inputs[seat], pressed[seat]);
    }

    detail::update_monsters(state, config, monster_inputs);
    detail::resolve_stomps(state, config);
    detail::separate_bodies(state, config);
    detail::update_pickups(state, config);

    for (int seat = 0; seat < players; ++seat) {
        if (!state.players[seat].alive) continue;
        detail::start_player_actions(state, config, seat, inputs[seat], pressed[seat]);
    }

    detail::update_stage(state, config);
    detail::advance_arrows(state, config);
    detail::resolve_swords(state, config);

    ++state.tick;
    if (config.pvm()) {
        check_pvm_end(state, config);
    } else {
        check_pvp_end(state, config);
    }
}

}  // namespace keyumi
