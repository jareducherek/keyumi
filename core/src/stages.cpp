// The PvM stage director.
//
// A stage is a sequence of waves. Wave 0 begins with the stage; each later
// wave begins when its trigger fires - some frames into the stage, once
// earlier waves are dead, or once only a few are left - and never before the
// wave ahead of it. Each wave's spawns bring their monsters in on their
// own schedule, at spawn points in a named group when they ask for one, and
// wait whenever the stage's cap on living monsters is reached. A stage is
// cleared once every wave has started, every line has spawned, and nothing
// is left alive, rivals included.

#include <algorithm>

#include "sim_internal.hpp"

namespace keyumi::detail {
namespace {

// Brings fallen players back and tops up the living between stages.
void restore_players(GameState& state, const GameConfig& config) {
    for (int seat = 0; seat < config.party_size(); ++seat) {
        PlayerState& player = state.players[seat];
        const PlayerRules& rules = config.player(seat);
        if (player.alive != 0) {
            player.hp = std::min(rules.max_hp, player.hp + std::max(config.stage_heal, 0));
        } else if (config.stage_revive != 0) {
            respawn_player(state, config, seat, std::max(rules.max_hp / 2, 1));
        }
    }
}

void begin_stage(StageState& stage) {
    stage.elapsed = 0;
    for (std::int32_t& started : stage.wave_started) started = -1;
    for (std::int32_t& spawned : stage.spawned) spawned = 0;
}

// True when every line of the waves before `wave` has finished spawning.
bool earlier_waves_spawned(const StageState& stage, const StageRules& rules, int wave, int players) {
    for (int e = 0; e < rules.entry_count && e < kMaxStageEntries; ++e) {
        const StageEntry& entry = rules.entries[e];
        if (entry.wave < wave && stage.spawned[e] < rules.entry_total(entry, players)) return false;
    }
    return true;
}

bool wave_ready(const GameState& state, const GameConfig& config, const StageRules& rules, int wave) {
    if (wave == 0) return true;
    const StageWave& trigger = rules.waves[wave];
    const int players = config.party_size();
    switch (trigger.trigger) {
        case kWaveStart: return true;
        case kWaveAfter: return state.stage.elapsed >= trigger.value;
        // Only earlier waves can have anything alive yet, so "everything from
        // earlier waves" is everything on the field, summons included.
        case kWaveCleared:
            return earlier_waves_spawned(state.stage, rules, wave, players) && monsters_alive(state) == 0;
        case kWaveRemaining:
            return earlier_waves_spawned(state.stage, rules, wave, players) && monsters_alive(state) <= trigger.value;
        default: return true;
    }
}

// Where a line's next monster comes in: a spawn point in its group, any
// spawn point if the group has none or none was asked for, or a random clear
// spot away from the players when the level lists no spawn points at all.
bool spawn_entry(GameState& state, const GameConfig& config, const StageEntry& entry) {
    const MonsterRules& kind = config.monster_kinds[entry.kind];
    int candidates[kMaxMonsterSpawns];
    int count = 0;
    const int points = std::min(config.monster_spawn_count, kMaxMonsterSpawns);
    for (int i = 0; i < points; ++i) {
        if (entry.group < 0 || config.monster_spawn_groups[i] == entry.group) candidates[count++] = i;
    }
    if (count == 0) {
        for (int i = 0; i < points; ++i) candidates[count++] = i;
    }

    Vec2 position;
    if (count > 0) {
        // Jittered so a wave from one spawn point does not arrive stacked.
        const fx jitter = fx_lit(0.4);
        position = config.monster_spawns[candidates[state.rng.below(static_cast<std::uint32_t>(count))]] +
                   Vec2(state.rng.range(-jitter, jitter), state.rng.range(-jitter, jitter));
    } else if (!find_clear_spot(state, config, shape_bounding_radius(kind.body()) + fx_lit(0.3),
                                fx_from_int(6), position)) {
        return false;
    }
    return place_monster(state, config, entry.kind, position, static_cast<std::uint8_t>(entry.wave), kNobody) >= 0;
}

}  // namespace

void update_stage(GameState& state, const GameConfig& config) {
    if (!config.pvm() || config.stage_count <= 0) return;
    StageState& stage = state.stage;
    const int stage_count = std::min(config.stage_count, kMaxStages);
    if (stage.index >= stage_count) return;

    if (stage.intermission > 0) {
        if (--stage.intermission > 0) return;
        begin_stage(stage);
    }
    if (stage.elapsed == 0) emit_fx(state, FxKind::StageStarted, 0, Vec2(), 0, 0, stage.index);
    // The rivals' stage: they are on their way, once, from its start.
    if (stage.elapsed == 0 && stage.index == config.rival_stage_index()) {
        for (int seat = config.party_size(); seat < config.active_players(); ++seat) {
            if (state.players[seat].present == 0) state.respawn_timers[seat] = std::max(config.rival_delay, 1);
        }
    }

    const StageRules& rules = config.stages[stage.index];
    const int waves = std::clamp(rules.wave_count, 1, kMaxStageWaves);
    for (int wave = 0; wave < waves; ++wave) {
        if (stage.wave_started[wave] >= 0) continue;
        if (!wave_ready(state, config, rules, wave)) break;
        stage.wave_started[wave] = stage.elapsed;
    }

    const int players = config.party_size();
    int alive = monsters_alive(state);
    bool pending = false;
    for (int e = 0; e < rules.entry_count && e < kMaxStageEntries; ++e) {
        const StageEntry& entry = rules.entries[e];
        const std::int32_t total = rules.entry_total(entry, players);
        std::int32_t& spawned = stage.spawned[e];
        const int wave = std::clamp(entry.wave, 0, waves - 1);
        if (stage.wave_started[wave] < 0) {
            pending = pending || spawned < total;
            continue;
        }
        const std::int32_t since = stage.elapsed - stage.wave_started[wave];
        const std::int32_t interval = std::max(entry.interval, 0);
        // In 64 bits: a long interval times many spawns passes what an int32 holds.
        while (spawned < total && std::int64_t{since} >= std::int64_t{entry.delay} + std::int64_t{spawned} * interval) {
            // A full pool, the stage's cap, or no clear spot holds the spawn
            // for a later frame.
            if (rules.max_alive > 0 && alive >= rules.max_alive) break;
            if (entry.kind < 0 || entry.kind >= config.monster_kind_count || !spawn_entry(state, config, entry)) break;
            ++spawned;
            ++alive;
        }
        if (spawned < total) pending = true;
    }
    ++stage.elapsed;

    const bool all_started = stage.wave_started[waves - 1] >= 0;
    bool rival_left = false;
    for (int seat = config.party_size(); seat < config.active_players(); ++seat) {
        rival_left = rival_left || state.players[seat].alive != 0 || state.respawn_timers[seat] > 0;
    }
    if (pending || !all_started || rival_left || monsters_alive(state) > 0) return;

    emit_fx(state, FxKind::StageCleared, 0, Vec2(), 0, 0, stage.index);
    for (int seat = 0; seat < config.party_size(); ++seat) ++state.events.stages_cleared[seat];
    ++stage.index;
    restore_players(state, config);
    if (stage.index < stage_count) stage.intermission = std::max(config.stage_intermission, 1);
}

}  // namespace keyumi::detail
