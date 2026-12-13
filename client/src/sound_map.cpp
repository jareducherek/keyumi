#include "sound_map.hpp"

#include <algorithm>

#include "toml_file.hpp"

namespace keyumi::client {
namespace {

// Indexed by FxKind.
constexpr const char* kEventKeys[] = {
    "arrow_fired", "arrow_hit",     "arrow_broke",   "wall_bounce",     "sword_swing",    "sword_hit",
    "parry",       "dash",          "explosion",     "pickup_spawned",  "pickup_taken",   "death",
    "jump",        "land",          "monster_spawned", "monster_windup", "monster_strike", "stage_cleared",
    "stage_started", "world_changed", "arrow_stuck", "arrow_collected", "arrow_caught",   "stomp",
    "shield_broke", "respawn",      "arrow_clash",   "dash_jump",       "monster_hurt",   "monster_dazed",
    "head_clash",
};
static_assert(sizeof(kEventKeys) / sizeof(kEventKeys[0]) == kFxKindCount, "a name for every FxKind");

constexpr const char* kUiKeys[kUiCueCount] = {"move", "confirm", "back", "unlock"};
constexpr const char* kTrackKeys[kTrackCount] = {"menu", "match", "boss"};
constexpr const char* kStingerKeys[kStingerCount] = {"countdown", "round_won", "match_won", "stage_cleared", "defeat"};

int index_of(const char* const* keys, int count, std::string_view key) {
    for (int index = 0; index < count; ++index) {
        if (key == keys[index]) return index;
    }
    return -1;
}

int event_index(std::string_view key) { return index_of(kEventKeys, kFxKindCount, key); }

void set(SoundPick& pick, const char* file, float gain, float pitch = 1.0f) {
    pick.file = file;
    pick.gain = gain;
    pick.pitch = pitch;
}

void set_event(SoundMap& map, FxKind kind, const char* file, float gain) {
    set(map.events[static_cast<std::size_t>(kind)], file, gain);
}

// A sound from the file: "sfx/x.wav", or { file = ..., pitch = ..., gain = ... }.
bool read_pick(const toml::node& node, const std::string& where, SoundPick& pick, std::vector<std::string>& problems) {
    if (const auto file = node.value<std::string>()) {
        pick = SoundPick{*file};
        return true;
    }
    const toml::table* fields = node.as_table();
    if (fields == nullptr) {
        problems.push_back(where + " should be a file name or a table with one");
        return false;
    }
    pick = SoundPick{};
    for (auto&& [key, value] : *fields) {
        const std::string_view name = key.str();
        const auto file = value.value<std::string>();
        const auto number = value.value<double>();
        if (name == "file" && file) {
            pick.file = *file;
        } else if (name == "pitch" && number) {
            pick.pitch = std::clamp(static_cast<float>(*number), 0.25f, 4.0f);
        } else if (name == "gain" && number) {
            pick.gain = std::clamp(static_cast<float>(*number), 0.0f, 1.0f);
        } else if (name == "file" || name == "pitch" || name == "gain") {
            problems.push_back(where + "." + std::string(name) + " has the wrong type");
        } else {
            problems.push_back(where + "." + std::string(name) + " is not file, pitch, or gain");
        }
    }
    return true;
}

// One entry of a section whose sounds are named by `keys`, into its place in
// `picks`, which runs in the same order.
template <typename Picks>
void read_entry(std::string_view key, const toml::node& node, const std::string& where, const char* const* keys,
                int count, Picks& picks, std::vector<std::string>& problems) {
    const int index = index_of(keys, count, key);
    if (index < 0) {
        problems.push_back(where + "." + std::string(key) + " is not a sound here");
        return;
    }
    SoundPick pick;
    if (read_pick(node, where + "." + std::string(key), pick, problems)) picks[static_cast<std::size_t>(index)] = pick;
}

}  // namespace

const char* fx_kind_key(FxKind kind) {
    const auto index = static_cast<std::size_t>(kind);
    return index < static_cast<std::size_t>(kFxKindCount) ? kEventKeys[index] : "";
}

const SoundPick& SoundMap::pick(FxKind event, const char* kind) const {
    const auto index = static_cast<std::size_t>(event);
    if (kind != nullptr) {
        if (const auto own = kinds.find(std::string_view(kind)); own != kinds.end() && own->second[index]) {
            return *own->second[index];
        }
        if (monster[index]) return *monster[index];
    }
    return events[index];
}

std::vector<std::string> SoundMap::files() const {
    std::vector<std::string> named;
    const auto add = [&](const SoundPick& pick) {
        if (!pick.file.empty() && std::find(named.begin(), named.end(), pick.file) == named.end()) {
            named.push_back(pick.file);
        }
    };
    const auto add_optional = [&](const EventPicks& picks) {
        for (const auto& pick : picks) {
            if (pick) add(*pick);
        }
    };
    for (const SoundPick& pick : events) add(pick);
    add_optional(monster);
    for (const auto& [name, picks] : kinds) add_optional(picks);
    add(dry_fire);
    add(wall_slide);
    for (const SoundPick& pick : ui) add(pick);
    for (const SoundPick& pick : music) add(pick);
    for (const SoundPick& pick : stingers) add(pick);
    return named;
}

SoundMap default_sound_map() {
    SoundMap map;
    set_event(map, FxKind::ArrowFired, "sfx/arrow_fire.wav", 0.6f);
    set_event(map, FxKind::ArrowHit, "sfx/arrow_hit.wav", 1.0f);
    set_event(map, FxKind::ArrowBroke, "sfx/arrow_break.wav", 0.5f);
    set_event(map, FxKind::WallBounce, "sfx/bounce.wav", 0.5f);
    set_event(map, FxKind::SwordSwing, "sfx/swing.wav", 0.55f);
    set_event(map, FxKind::SwordHit, "sfx/sword_hit.wav", 1.0f);
    set_event(map, FxKind::Parry, "sfx/parry.wav", 0.85f);
    set_event(map, FxKind::Dash, "sfx/dash.wav", 0.6f);
    set_event(map, FxKind::Explosion, "sfx/explosion.wav", 1.0f);
    set_event(map, FxKind::PickupSpawned, "sfx/pickup_spawn.wav", 0.6f);
    set_event(map, FxKind::PickupTaken, "sfx/pickup.wav", 0.8f);
    set_event(map, FxKind::Death, "sfx/death.wav", 1.0f);
    set_event(map, FxKind::Jump, "sfx/jump.wav", 0.4f);
    set_event(map, FxKind::Land, "sfx/land.wav", 0.35f);
    set_event(map, FxKind::MonsterSpawned, "sfx/monster_spawn.wav", 0.45f);
    set_event(map, FxKind::MonsterWindup, "sfx/monster_windup.wav", 0.6f);
    set_event(map, FxKind::MonsterStrike, "sfx/monster_strike.wav", 0.8f);
    set_event(map, FxKind::StageCleared, "", 1.0f);
    set_event(map, FxKind::StageStarted, "sfx/stage_start.wav", 0.7f);
    set_event(map, FxKind::WorldChanged, "sfx/world_shift.wav", 0.8f);
    set_event(map, FxKind::ArrowStuck, "sfx/arrow_stick.wav", 0.5f);
    set_event(map, FxKind::ArrowCollected, "sfx/arrow_collect.wav", 0.55f);
    set_event(map, FxKind::ArrowCaught, "sfx/arrow_catch.wav", 0.8f);
    set_event(map, FxKind::Stomp, "sfx/stomp.wav", 0.85f);
    set_event(map, FxKind::ShieldBroke, "sfx/shield_pop.wav", 0.85f);
    set_event(map, FxKind::Respawn, "sfx/respawn.wav", 0.7f);
    set_event(map, FxKind::ArrowClash, "sfx/arrow_clash.wav", 0.7f);
    set_event(map, FxKind::DashJump, "sfx/dash_jump.wav", 0.6f);
    set_event(map, FxKind::MonsterHurt, "sfx/monster_hurt.wav", 0.55f);
    set_event(map, FxKind::MonsterDazed, "sfx/monster_dazed.wav", 0.7f);
    set_event(map, FxKind::HeadClash, "sfx/bounce.wav", 0.85f);

    map.monster[static_cast<std::size_t>(FxKind::Jump)] = SoundPick{"sfx/jump.wav", 0.85f, 0.15f};
    map.monster[static_cast<std::size_t>(FxKind::Land)] = SoundPick{"sfx/land.wav", 0.75f, 0.15f};
    map.monster[static_cast<std::size_t>(FxKind::Death)] = SoundPick{"sfx/monster_death.wav", 1.0f, 0.55f};

    set(map.dry_fire, "sfx/dry_fire.wav", 0.45f);
    set(map.wall_slide, "sfx/wall_slide.wav", 0.3f);
    set(map.ui[0], "sfx/ui_move.wav", 0.35f);
    set(map.ui[1], "sfx/ui_confirm.wav", 0.5f);
    set(map.ui[2], "sfx/ui_back.wav", 0.5f);
    set(map.ui[3], "sfx/unlock.wav", 0.85f);
    for (int index = 0; index < kTrackCount; ++index) {
        map.music[static_cast<std::size_t>(index)].file = std::string("music/") + kTrackKeys[index] + ".wav";
    }
    map.bosses = {"warlord"};
    for (int index = 0; index < kStingerCount; ++index) {
        map.stingers[static_cast<std::size_t>(index)].file = std::string("music/") + kStingerKeys[index] + ".wav";
    }
    return map;
}

bool load_sound_map(const std::string& path, SoundMap& map, std::vector<std::string>& problems) {
    toml::table table;
    if (!read_toml(path, table, problems)) return false;
    const std::string name = "sounds.toml";
    for (auto&& [key, node] : table) {
        const std::string_view section = key.str();
        const toml::table* entries = node.as_table();
        if (entries == nullptr) {
            problems.push_back(name + ": " + std::string(section) + " should be a table");
            continue;
        }
        const std::string where = name + ": " + std::string(section);
        if (section == "events") {
            for (auto&& [entry, value] : *entries) {
                read_entry(entry.str(), value, where, kEventKeys, kFxKindCount, map.events, problems);
            }
        } else if (section == "monster") {
            // An event is every monster's; any other table is one kind's.
            for (auto&& [entry, value] : *entries) {
                const std::string kind(entry.str());
                if (event_index(kind) >= 0 || !value.is_table()) {
                    read_entry(kind, value, where, kEventKeys, kFxKindCount, map.monster, problems);
                    continue;
                }
                EventPicks& picks = map.kinds[kind];
                for (auto&& [event, pick] : *value.as_table()) {
                    read_entry(event.str(), pick, where + "." + kind, kEventKeys, kFxKindCount, picks, problems);
                }
            }
        } else if (section == "client") {
            const char* keys[] = {"dry_fire", "wall_slide"};
            std::array<SoundPick, 2> picks = {map.dry_fire, map.wall_slide};
            for (auto&& [entry, value] : *entries) read_entry(entry.str(), value, where, keys, 2, picks, problems);
            map.dry_fire = picks[0];
            map.wall_slide = picks[1];
        } else if (section == "ui") {
            for (auto&& [entry, value] : *entries) {
                read_entry(entry.str(), value, where, kUiKeys, kUiCueCount, map.ui, problems);
            }
        } else if (section == "music") {
            for (auto&& [entry, value] : *entries) {
                if (entry.str() != "bosses") {
                    read_entry(entry.str(), value, where, kTrackKeys, kTrackCount, map.music, problems);
                    continue;
                }
                map.bosses.clear();
                const toml::array* kinds = value.as_array();
                if (kinds == nullptr) problems.push_back(where + ".bosses should be a list of monster kinds");
                for (std::size_t index = 0; kinds != nullptr && index < kinds->size(); ++index) {
                    if (const auto kind = (*kinds)[index].value<std::string>()) map.bosses.push_back(*kind);
                }
            }
        } else if (section == "stingers") {
            for (auto&& [entry, value] : *entries) {
                read_entry(entry.str(), value, where, kStingerKeys, kStingerCount, map.stingers, problems);
            }
        } else {
            problems.push_back(where + " is not a section of sounds.toml");
        }
    }
    return true;
}

}  // namespace keyumi::client
