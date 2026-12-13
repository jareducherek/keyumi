#include "match_setup.hpp"

#include <algorithm>
#include <filesystem>
#include <string_view>

#include "keyumi/game_state.hpp"
#include "keyumi/map.hpp"

namespace keyumi::client {

std::vector<ArenaChoice> find_arenas(const std::string& directory) {
    std::vector<std::filesystem::path> files;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (entry.is_regular_file() && entry.path().extension() == ".toml") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());

    std::vector<ArenaChoice> arenas;
    for (const auto& file : files) {
        GameConfig config;
        MapInfo info;
        std::vector<std::string> problems;
        if (!map_load_file(file.string(), config, &info, problems) || !problems.empty()) continue;
        const auto tagged = [&](const char* tag) {
            return std::find(info.tags.begin(), info.tags.end(), tag) != info.tags.end();
        };
        const bool trial = tagged("trials");
        if (!trial && (tagged("pvm") || !(tagged("duel") || tagged("lobby") || tagged("teams")))) continue;
        ArenaChoice arena;
        arena.title = info.name.empty() ? file.stem().string() : info.name;
        arena.path = file.string();
        arena.stem = file.stem().string();
        arena.theme = info.theme;
        const int spawns = config.spawn_count > 0 ? config.spawn_count : kMaxPlayers;
        arena.max_players = std::max(1, std::min(spawns, info.max_players));
        arena.trial = trial;
        arenas.push_back(std::move(arena));
    }
    // The standard arena first, as the default game is played on it.
    std::stable_partition(arenas.begin(), arenas.end(), [](const ArenaChoice& arena) { return arena.stem == "pillars"; });
    return arenas;
}

const char* variant_title(Variant variant) {
    switch (variant) {
        case Variant::Standard: return "Standard";
        case Variant::NoSwords: return "No swords";
        case Variant::SwordsOnly: return "Swords only";
        case Variant::Shields: return "Shields on";
        case Variant::BombArrows: return "Bomb arrows";
        case Variant::RicochetArrows: return "Ricochet arrows";
        case Variant::Wings: return "Wings";
        case Variant::NoChests: return "No chests";
        case Variant::Count: break;
    }
    return "";
}

const char* variant_detail(Variant variant) {
    switch (variant) {
        case Variant::Standard: return "the mode's own rules";
        case Variant::NoSwords: return "bows, stomps, and dashes only";
        case Variant::SwordsOnly: return "no bows, so nothing to catch: blades, stomps, and shields";
        case Variant::Shields: return "every life starts behind a shield that takes one hit";
        case Variant::BombArrows: return "every life starts with a quiver of explosive arrows";
        case Variant::RicochetArrows: return "every life starts with a quiver of arrows that bounce off walls";
        case Variant::Wings: return "every life starts with wings: jump in the air to beat them, as often as you like";
        case Variant::NoChests: return "nothing but the arrows you start with and the ones lying about";
        case Variant::Count: break;
    }
    return "";
}

bool setup_applies(const GameConfig& config) { return !config.pvm(); }

bool is_trial(const GameConfig& config) {
    if (!config.pvm() || config.stage_count != 1) return false;
    const StageRules& stage = config.stages[0];
    if (stage.entry_count <= 0) return false;
    for (int e = 0; e < stage.entry_count && e < kMaxStageEntries; ++e) {
        const int kind = stage.entries[e].kind;
        if (kind < 0 || kind >= config.monster_kind_count) return false;
        if (std::string_view(config.monster_kinds[kind].name) != "target") return false;
    }
    return true;
}

bool arena_fits(const GameConfig& config, const ArenaChoice& arena) {
    return is_trial(config) ? arena.trial : setup_applies(config) && !arena.trial;
}

int goal_min(const GameConfig& config) { return config.kills_to_win > 0 ? 3 : 1; }
int goal_max(const GameConfig& config) { return config.kills_to_win > 0 ? 20 : 10; }
int goal_of(const GameConfig& config) {
    if (config.kills_to_win > 0) return config.kills_to_win;
    return config.rounds_to_win > 0 ? config.rounds_to_win : 2;
}

bool players_adjustable(const GameConfig& config) {
    if (!setup_applies(config)) return false;
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if (config.player(seat).team >= 0) return false;
    }
    return true;
}

int setup_max_players(const GameConfig& config, const MatchSetup& setup, const std::vector<ArenaChoice>& arenas) {
    if (setup.arena >= 0 && setup.arena < static_cast<int>(arenas.size())) {
        return arenas[static_cast<std::size_t>(setup.arena)].max_players;
    }
    return config.spawn_count > 0 ? std::min(config.spawn_count, kMaxPlayers) : kMaxPlayers;
}

bool party_adjustable(const GameConfig& config) {
    return config.pvm() && !is_trial(config) && config.party_size() > 1;
}

std::string apply_setup(GameConfig& config, const MatchSetup& setup, const std::vector<ArenaChoice>& arenas) {
    const bool trial = is_trial(config);
    // Against monsters, a party smaller than the mode's: its waves scale with
    // the players.
    if (party_adjustable(config) && setup.players > 0) {
        config.player_count = std::clamp(setup.players, 1, config.party_size()) + config.rivals();
    }
    if (!setup_applies(config) && !trial) return {};
    std::string problem;
    if (setup.arena >= 0 && setup.arena < static_cast<int>(arenas.size()) &&
        arena_fits(config, arenas[static_cast<std::size_t>(setup.arena)])) {
        std::vector<std::string> problems;
        const ArenaChoice& arena = arenas[static_cast<std::size_t>(setup.arena)];
        if (!map_load_file(arena.path, config, nullptr, problems)) problem = "can't load the arena " + arena.path;
        if (problem.empty() && !problems.empty()) problem = problems.front();
    }
    // A trial takes its arena and nothing else.
    if (trial) return problem;
    if (players_adjustable(config) && setup.players > 0) config.player_count = setup.players;
    const int most = setup_max_players(config, setup, arenas);
    config.player_count = std::clamp(config.player_count, std::min(2, most), most);

    if (setup.goal > 0) {
        const int goal = std::clamp(setup.goal, goal_min(config), goal_max(config));
        (config.kills_to_win > 0 ? config.kills_to_win : config.rounds_to_win) = goal;
    }
    if (setup.variant == Variant::NoChests) config.pickup_interval = 0;
    for (PlayerRules& rules : config.players) {
        switch (setup.variant) {
            case Variant::NoSwords: rules.has_sword = 0; break;
            case Variant::SwordsOnly: rules.has_bow = 0; break;
            case Variant::Shields: rules.start_shield = 1; break;
            case Variant::BombArrows: rules.start_arrows = static_cast<int>(ArrowKind::Explosive); break;
            case Variant::RicochetArrows: rules.start_arrows = static_cast<int>(ArrowKind::Ricochet); break;
            case Variant::Wings: rules.start_wings = 1; break;
            default: break;
        }
    }
    return problem;
}

}  // namespace keyumi::client
