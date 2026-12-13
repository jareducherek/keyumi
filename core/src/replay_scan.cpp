#include "keyumi/replay_scan.hpp"

#include <algorithm>
#include <cstdio>

#include "keyumi/simulation.hpp"

namespace keyumi {
namespace {

// Two seconds without coming half a unit nearer anyone, or moving more than
// three quarters of one, while out of reach of everyone and not attacking.
constexpr int kStuckTicks = 2 * kTickRate;
constexpr fx kStuckProgress = fx_lit(0.75);
constexpr fx kEngaged = fx_lit(1.5);
// How near a strike or an arrow has to come to count as a near miss.
constexpr fx kNearMargin = fx_lit(0.5);
// A facing counts as to one side once it is this far off straight up or down.
constexpr fx kSideThreshold = fx_lit(0.25);
// Slower than this across the arena, in units a second, is standing, not running either way.
constexpr fx kRunning = fx_lit(1.0);

constexpr const char* kNames[kMomentKindCount] = {"death", "hit",   "kill",  "stomp", "catch", "parry",
                                                   "dashjump", "wave", "stage", "stuck", "whiff", "nearmiss"};

bool is_monster(int id) { return id >= kMonsterIdBase && id < kMaxCombatants; }

bool is_strike(std::int32_t type) { return type == kAbilityMelee || type == kAbilitySlam || type == kAbilityLunge; }

float to_float(fx value) { return fx_to_float(value); }

// Edge-to-edge distance to the nearest living player, or -1 with none.
fx nearest_player_edge(const GameState& state, const GameConfig& config, const Monster& monster) {
    const fx reach = shape_bounding_radius(config.monster_kinds[monster.kind].body());
    fx best = -1;
    for (int seat = 0; seat < config.active_players(); ++seat) {
        const PlayerState& player = state.players[seat];
        if (player.present == 0 || player.alive == 0) continue;
        const fx edge = shortest_delta(monster.position, player.position, state.world).length() - reach -
                        shape_bounding_radius(config.player(seat).body());
        if (best < 0 || edge < best) best = fx_max(edge, 0);
    }
    return best;
}

}  // namespace

const char* moment_kind_name(MomentKind kind) {
    const int index = static_cast<int>(kind);
    return index >= 0 && index < kMomentKindCount ? kNames[index] : "?";
}

bool moment_kind_from_name(std::string_view name, MomentKind& kind) {
    for (int i = 0; i < kMomentKindCount; ++i) {
        if (name == kNames[i]) {
            kind = static_cast<MomentKind>(i);
            return true;
        }
    }
    return false;
}

void KindStats::add(const KindStats& other) {
    spawned += other.spawned;
    killed += other.killed;
    alive_ticks += other.alive_ticks;
    kill_ticks += other.kill_ticks;
    stuck_ticks += other.stuck_ticks;
    turns += other.turns;
    reversals += other.reversals;
    strikes += other.strikes;
    strikes_landed += other.strikes_landed;
    shots += other.shots;
    shots_landed += other.shots_landed;
    player_kills += other.player_kills;
    damage += other.damage;
}

MomentScanner::MomentScanner(const GameConfig& config) : config_(config), kinds_(kMaxMonsterKinds) {}

void MomentScanner::start_round(const GameState& state, int round) {
    finish_round();
    round_begin_ = moments_.size();
    round_ = round;
    tick_ = 0;
    for (int slot = 0; slot < kMaxMonsters; ++slot) {
        watches_[slot] = Watch{};
        if (state.monsters[slot].active != 0) watches_[slot].kind = state.monsters[slot].kind;
    }
    for (ArrowWatch& arrow : arrows_) arrow = ArrowWatch{};
    stage_index_ = state.stage.index;
    std::fill(std::begin(waves_seen_), std::end(waves_seen_), std::uint8_t{0});
}

void MomentScanner::finish_round() {
    std::stable_sort(moments_.begin() + static_cast<std::ptrdiff_t>(round_begin_), moments_.end(),
                     [](const Moment& a, const Moment& b) { return a.tick < b.tick; });
}

int MomentScanner::kind_in_slot(const GameState& state, int slot) const {
    const int kind = watches_[slot].kind;
    return kind >= 0 ? kind : state.monsters[slot].kind;
}

void MomentScanner::add(MomentKind kind, int seat, int other, int monster_kind, const Vec2& at, int tick) {
    Moment moment;
    moment.round = round_;
    moment.tick = tick;
    moment.kind = kind;
    moment.seat = seat;
    moment.other = other;
    moment.monster_kind = monster_kind;
    moment.x = to_float(at.x);
    moment.y = to_float(at.y);
    moments_.push_back(moment);
}

void MomentScanner::end_strike(const GameState& state, int slot, int tick) {
    Watch& watch = watches_[slot];
    const Monster& monster = state.monsters[slot];
    KindStats& stats = kinds_[monster.kind];
    ++stats.strikes;
    if (watch.hit_seats != 0) {
        ++stats.strikes_landed;
    } else {
        add(MomentKind::Whiff, -1, kMonsterIdBase + slot, monster.kind, monster.position, tick);
    }
    const std::uint32_t missed = watch.near_seats & ~watch.hit_seats;
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if ((missed & (1u << seat)) == 0) continue;
        add(MomentKind::NearMiss, seat, kMonsterIdBase + slot, monster.kind, state.players[seat].position, tick);
    }
    watch.striking = 0;
    watch.hit_seats = 0;
    watch.near_seats = 0;
}

void MomentScanner::watch_strike(const GameState& state, int slot) {
    Watch& watch = watches_[slot];
    const Monster& monster = state.monsters[slot];
    const MonsterRules& kind = config_.monster_kinds[monster.kind];
    if (watch.striking != 0 && (monster.phase != MonsterPhase::Active || monster.ability != watch.ability)) {
        end_strike(state, slot, tick_);
    }
    if (monster.phase != MonsterPhase::Active || monster.ability == 0 || monster.ability > kind.ability_count) return;
    const AbilityRules& ability = config_.ability_of(kind, monster.ability - 1);
    if (!is_strike(ability.type)) return;
    watch.striking = 1;
    watch.ability = monster.ability;
    watch.ability_type = static_cast<std::uint8_t>(ability.type);

    const fx body = shape_bounding_radius(kind.body());
    const fx reach = ability.type == kAbilityLunge ? fx_lit(0.1) : ability.reach;
    const Vec2 facing = vec_from_angle(monster.facing);
    for (int seat = 0; seat < config_.active_players(); ++seat) {
        const PlayerState& player = state.players[seat];
        if (player.present == 0 || player.alive == 0 || (watch.hit_seats & (1u << seat)) != 0) continue;
        const Vec2 offset = shortest_delta(monster.position, player.position, state.world);
        if (ability.type == kAbilityMelee && offset.dot(facing) < 0) continue;
        const fx gap = offset.length() - body - reach - shape_bounding_radius(config_.player(seat).body());
        if (gap >= 0 && gap < kNearMargin) watch.near_seats |= 1u << seat;
    }
}

void MomentScanner::watch_progress(const GameState& state, int slot) {
    Watch& watch = watches_[slot];
    const Monster& monster = state.monsters[slot];
    if (config_.monster_kinds[monster.kind].locomotion == kLocomotionStill || monster.emerging > 0) return;
    const fx edge = nearest_player_edge(state, config_, monster);
    const bool moved = shortest_delta(watch.anchor, monster.position, state.world).length() > kStuckProgress;
    const bool nearer = watch.anchor_distance - edge > kStuckProgress;
    if (edge < 0 || edge < kEngaged || monster.phase != MonsterPhase::Idle || moved || nearer) {
        watch.anchor = monster.position;
        watch.anchor_distance = edge;
        watch.anchor_tick = tick_;
        watch.stuck = 0;
        return;
    }
    if (tick_ - watch.anchor_tick < kStuckTicks) return;
    KindStats& stats = kinds_[monster.kind];
    if (watch.stuck == 0) {
        watch.stuck = 1;
        stats.stuck_ticks += kStuckTicks;
        add(MomentKind::Stuck, -1, kMonsterIdBase + slot, monster.kind, watch.anchor, watch.anchor_tick);
    } else {
        ++stats.stuck_ticks;
    }
}

void MomentScanner::watch_arrows(const GameState& state, std::uint32_t arrow_met) {
    for (int index = 0; index < kMaxArrows; ++index) {
        const Arrow& arrow = state.arrows[index];
        ArrowWatch& watch = arrows_[index];
        const bool flying = arrow.flying() && is_monster(arrow.owner);
        if (watch.flying != 0 && (!flying || arrow.owner != watch.owner)) {
            // It came down. A player it came close to, and did not hit on the
            // way down, dodged it; one that sent it back parried it instead.
            const std::uint32_t missed = arrow.owner == watch.owner ? watch.near_seats & ~arrow_met : 0;
            for (int seat = 0; seat < kMaxPlayers; ++seat) {
                if ((missed & (1u << seat)) == 0) continue;
                add(MomentKind::NearMiss, seat, watch.owner, watch.kind, watch.near_at[seat], watch.near_tick[seat]);
            }
            watch = ArrowWatch{};
        }
        if (!flying) continue;
        if (watch.flying == 0) {
            watch.flying = 1;
            watch.owner = arrow.owner;
            watch.kind = kind_in_slot(state, arrow.owner - kMonsterIdBase);
        }
        for (int seat = 0; seat < config_.active_players(); ++seat) {
            const PlayerState& player = state.players[seat];
            if (player.present == 0 || player.alive == 0 || (watch.near_seats & (1u << seat)) != 0) continue;
            const fx gap = shortest_delta(arrow.position, player.position, state.world).length() -
                           shape_bounding_radius(config_.player(seat).body()) - config_.arrow_radius;
            if (gap >= kNearMargin) continue;
            watch.near_seats |= 1u << seat;
            watch.near_at[seat] = player.position;
            watch.near_tick[seat] = tick_;
        }
    }
}

void MomentScanner::observe(const GameState& state) {
    ++tick_;
    // Players an arrow reached this tick, hurting them or caught by them,
    // which is not a near miss.
    std::uint32_t arrow_met = 0;

    for (int e = 0; e < state.events.fx_count; ++e) {
        const FxEvent& fx = state.events.fx[e];
        const int source = fx.seat;
        const int detail = fx.detail;
        const int source_kind = is_monster(source) ? kind_in_slot(state, source - kMonsterIdBase) : -1;
        const int detail_kind = is_monster(detail) ? kind_in_slot(state, detail - kMonsterIdBase) : -1;
        switch (fx.kind) {
            case FxKind::Death:
                if (source < kMaxPlayers) {
                    if (detail_kind >= 0) {
                        ++stats_of(detail_kind).player_kills;
                        arrow_met |= 1u << source;
                    }
                    add(MomentKind::Death, source, detail, detail_kind, fx.position, tick_);
                } else if (is_monster(source)) {
                    Watch& watch = watches_[source - kMonsterIdBase];
                    KindStats& stats = stats_of(source_kind);
                    ++stats.killed;
                    stats.kill_ticks += tick_ - watch.born;
                    watch.active = 0;
                    add(MomentKind::Kill, detail < kMaxPlayers ? detail : -1, source, source_kind, fx.position, tick_);
                }
                break;
            case FxKind::MonsterSpawned:
                // Whatever had the slot is gone; the events after this are
                // about the newcomer, whose kind the spawn names.
                if (is_monster(source)) {
                    watches_[source - kMonsterIdBase].active = 0;
                    watches_[source - kMonsterIdBase].kind = detail;
                }
                break;
            case FxKind::MonsterWindup:
                if (is_monster(source)) {
                    const int slot = source - kMonsterIdBase;
                    if (watches_[slot].striking != 0) end_strike(state, slot, tick_);
                    watches_[slot].hit_seats = 0;
                    watches_[slot].near_seats = 0;
                    watches_[slot].ability = state.monsters[slot].ability;
                }
                break;
            case FxKind::MonsterStrike:
                if (is_monster(source) && detail < kMaxPlayers) {
                    stats_of(source_kind).damage += fx.amount;
                    watches_[source - kMonsterIdBase].hit_seats |= 1u << detail;
                    if (state.players[detail].alive != 0) add(MomentKind::Hit, detail, source, source_kind, fx.position, tick_);
                }
                break;
            case FxKind::ArrowFired:
                if (source_kind >= 0) ++stats_of(source_kind).shots;
                break;
            case FxKind::ArrowHit:
            case FxKind::SwordHit:
                if (detail >= kMaxPlayers) break;
                if (source_kind >= 0) {
                    stats_of(source_kind).damage += fx.amount;
                    if (fx.kind == FxKind::ArrowHit) {
                        ++stats_of(source_kind).shots_landed;
                        arrow_met |= 1u << detail;
                    }
                }
                if (state.players[detail].alive != 0) add(MomentKind::Hit, detail, source, source_kind, fx.position, tick_);
                break;
            case FxKind::ShieldBroke:
                if (source < kMaxPlayers) {
                    arrow_met |= 1u << source;
                    add(MomentKind::Hit, source, detail, detail_kind, fx.position, tick_);
                }
                break;
            case FxKind::Stomp:
                add(MomentKind::Stomp, source, detail, detail_kind, fx.position, tick_);
                break;
            case FxKind::ArrowCaught:
                if (source < kMaxPlayers) arrow_met |= 1u << source;
                add(MomentKind::Catch, source, -1, -1, fx.position, tick_);
                break;
            case FxKind::Parry: add(MomentKind::Parry, source, -1, -1, fx.position, tick_); break;
            case FxKind::DashJump: add(MomentKind::DashJump, source, -1, -1, fx.position, tick_); break;
            case FxKind::StageCleared: add(MomentKind::StageCleared, -1, detail, -1, fx.position, tick_); break;
            default: break;
        }
    }

    // Waves, by the stage's own record of when each began.
    // Between stages the last one's record stands until the next begins.
    if (state.stage.index != stage_index_) {
        stage_index_ = state.stage.index;
        std::fill(std::begin(waves_seen_), std::end(waves_seen_), std::uint8_t{0});
    }
    if (config_.pvm() && state.stage.index < config_.stage_count && state.stage.intermission == 0) {
        for (int wave = 0; wave < kMaxStageWaves; ++wave) {
            if (waves_seen_[wave] != 0 || state.stage.wave_started[wave] < 0) continue;
            waves_seen_[wave] = 1;
            add(MomentKind::WaveStarted, -1, wave, -1, Vec2(), tick_);
        }
    }

    const Vec2 down = state.world.platforming() ? state.world.down() : Vec2(0, -kFxOne);
    const Vec2 across(-down.y, down.x);
    for (int slot = 0; slot < kMaxMonsters; ++slot) {
        const Monster& monster = state.monsters[slot];
        Watch& watch = watches_[slot];
        if (monster.active == 0) {
            watch.active = 0;
            continue;
        }
        if (watch.active == 0) {
            watch = Watch{};
            watch.active = 1;
            watch.kind = monster.kind;
            watch.born = tick_;
            watch.anchor = monster.position;
            watch.anchor_tick = tick_;
            watch.anchor_distance = -1;
            ++kinds_[monster.kind].spawned;
        }
        if (monster.emerging > 0) continue;
        KindStats& stats = kinds_[monster.kind];
        ++stats.alive_ticks;

        if (monster.phase == MonsterPhase::Idle) {
            const fx side = vec_from_angle(monster.facing).dot(across);
            const std::int8_t now = side > kSideThreshold ? 1 : (side < -kSideThreshold ? -1 : 0);
            if (now != 0) {
                if (watch.side != 0 && now != watch.side) ++stats.turns;
                watch.side = now;
            }
            const fx running = monster.velocity.dot(across);
            const std::int8_t heading = running > kRunning ? 1 : (running < -kRunning ? -1 : 0);
            if (heading != 0) {
                if (watch.heading != 0 && heading != watch.heading) ++stats.reversals;
                watch.heading = heading;
            }
        }
        watch_strike(state, slot);
        watch_progress(state, slot);
    }
    watch_arrows(state, arrow_met);
}

void scan_replay_round(const Replay& replay, const GameConfig& config, int round, MomentScanner& scanner) {
    GameState state;
    replay_seek(replay, config, round, 0, state);
    scanner.start_round(state, round);
    const int ticks = replay.ticks(round);
    for (int tick = 0; tick < ticks; ++tick) {
        replay_step(replay, config, round, tick, state);
        scanner.observe(state);
    }
    scanner.finish_round();
}

bool scan_replay(const Replay& replay, std::vector<Moment>& moments, std::vector<KindStats>& kinds,
                 std::string& error) {
    GameConfig config;
    if (!replay_config(replay, config, error)) return false;
    MomentScanner scanner(config);
    for (int round = 0; round < static_cast<int>(replay.rounds.size()); ++round) {
        scan_replay_round(replay, config, round, scanner);
    }
    moments = scanner.moments();
    kinds = scanner.kinds();
    return true;
}

std::string format_kind_stats(const GameConfig& config, const std::vector<KindStats>& kinds, int games) {
    std::string out;
    char line[256];
    std::snprintf(line, sizeof(line), "  %-12s %7s %7s %9s %9s %11s %8s %8s %8s %8s\n", "monsters", "spawned",
                  "killed", "stuck/min", "turns/min", "reverse/min", "strikes", "shots", "kill in", "felled");
    out += line;
    const double per_game = 1.0 / std::max(games, 1);
    for (int index = 0; index < config.monster_kind_count && index < static_cast<int>(kinds.size()); ++index) {
        const KindStats& stats = kinds[static_cast<std::size_t>(index)];
        if (stats.spawned == 0) continue;
        const double minutes = std::max(static_cast<double>(stats.alive_ticks) / (60.0 * kTickRate), 1e-9);
        char strikes[16] = "-";
        char shots[16] = "-";
        char kill_in[16] = "-";
        if (stats.strikes > 0) std::snprintf(strikes, sizeof(strikes), "%.0f%%", 100.0 * stats.strikes_landed / stats.strikes);
        if (stats.shots > 0) std::snprintf(shots, sizeof(shots), "%.0f%%", 100.0 * stats.shots_landed / stats.shots);
        if (stats.killed > 0) {
            std::snprintf(kill_in, sizeof(kill_in), "%.1fs",
                          static_cast<double>(stats.kill_ticks) / kTickRate / stats.killed);
        }
        std::snprintf(line, sizeof(line), "  %-12s %7.1f %7.1f %8.1fs %9.1f %11.1f %8s %8s %8s %8.2f\n",
                      config.monster_kinds[index].name, stats.spawned * per_game, stats.killed * per_game,
                      static_cast<double>(stats.stuck_ticks) / kTickRate / minutes,
                      static_cast<double>(stats.turns) / minutes, static_cast<double>(stats.reversals) / minutes,
                      strikes, shots, kill_in,
                      stats.player_kills * per_game);
        out += line;
    }
    return out;
}

}  // namespace keyumi
