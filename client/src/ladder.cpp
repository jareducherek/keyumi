#include "ladder.hpp"

#include "paths.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include "keyumi/mlp_policy.hpp"
#include "kv_file.hpp"
#include "raylib.h"

namespace keyumi::client {
namespace {

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool path_is_absolute(const std::string& path) {
    if (path.empty()) return false;
    if (path.front() == '/' || path.front() == '\\') return true;
    return path.size() >= 3 && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && (path[2] == '/' || path[2] == '\\');
}

std::string directory_of(const std::string& path) {
    const auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string(".") : path.substr(0, slash);
}

}  // namespace

std::string resolve_ladder_path(const std::string& requested) {
    if (!requested.empty()) return requested;
    const std::string found = data_path("bots/ladder.txt");
    return FileExists(found.c_str()) ? found : std::string();
}

bool load_ladder(const std::string& path, Ladder& ladder, std::string& error) {
    ladder = Ladder{};
    ladder.source = path;

    std::vector<KvSection> sections;
    if (path.empty() || !read_kv_file(path, sections)) {
        error = path.empty() ? "no ladder found" : "cannot read " + path;
        return false;
    }

    const std::string root = directory_of(path);
    for (const KvSection& section : sections) {
        if (section.name != "tier") continue;
        LadderTier tier;
        tier.name = section.get("name");
        tier.elo = section.number("elo", 0.0);
        tier.scripted = section.get("kind", "scripted") != "mlp";
        tier.skill = section.number("skill", tier.skill);
        tier.temperature = section.number("temperature", 0.0);
        tier.ruleset_hash = std::strtoull(section.get("ruleset_hash", "0").c_str(), nullptr, 0);
        if (!tier.scripted) {
            const std::string file = section.get("path");
            tier.path = path_is_absolute(file) ? file : root + "/" + file;
            const std::string lobby = section.get("lobby_path");
            if (!lobby.empty()) tier.lobby_path = path_is_absolute(lobby) ? lobby : root + "/" + lobby;
            const std::string team = section.get("team_path");
            if (!team.empty()) tier.team_path = path_is_absolute(team) ? team : root + "/" + team;
            const std::string monsters = section.get("monsters_path");
            if (!monsters.empty()) tier.monsters_path = path_is_absolute(monsters) ? monsters : root + "/" + monsters;
            const std::string solo = section.get("solo_path");
            if (!solo.empty()) tier.solo_path = path_is_absolute(solo) ? solo : root + "/" + solo;
        }
        if (tier.name.empty()) continue;
        ladder.tiers.push_back(std::move(tier));
    }

    std::sort(ladder.tiers.begin(), ladder.tiers.end(),
              [](const LadderTier& a, const LadderTier& b) { return a.elo < b.elo; });
    if (ladder.tiers.empty()) {
        error = path + " lists no tiers";
        return false;
    }
    // Every policy is read through once, here: the files are megabytes, and
    // they do not change while the game runs, though the rules often do.
    for (LadderTier& tier : ladder.tiers) {
        if (tier.scripted) continue;
        MlpPolicy probe;
        if (!probe.load(tier.path, tier.problem)) tier.playable = false;
        for (const std::string* other : {&tier.lobby_path, &tier.team_path, &tier.monsters_path, &tier.solo_path}) {
            MlpPolicy extra;
            if (tier.playable && !other->empty() && !extra.load(*other, tier.problem)) tier.playable = false;
        }
    }
    return true;
}

void check_ladder(Ladder& ladder, const GameConfig& config) {
    const std::uint64_t current = config.hash();
    for (LadderTier& tier : ladder.tiers) tier.stale = tier.ruleset_hash != 0 && tier.ruleset_hash != current;
}

const LadderTier* find_tier(const Ladder& ladder, const std::string& name) {
    const std::string wanted = lower(name);
    for (const LadderTier& tier : ladder.tiers) {
        if (lower(tier.name) == wanted) return &tier;
    }
    return nullptr;
}

std::unique_ptr<IPolicy> make_tier_policy(const LadderTier& tier, std::string& error, TierTable table) {
    if (tier.scripted) return std::make_unique<ScriptedPolicy>(tier.skill);
    if (table == TierTable::Solo) table = tier.solo_path.empty() ? TierTable::Monsters : TierTable::Solo;
    if (table == TierTable::Monsters && tier.monsters_path.empty()) return std::make_unique<ScriptedPolicy>(1.0);

    std::string path = tier.path;
    if (table == TierTable::Lobby && !tier.lobby_path.empty()) path = tier.lobby_path;
    if (table == TierTable::Teams && !tier.team_path.empty()) path = tier.team_path;
    if (table == TierTable::Monsters) path = tier.monsters_path;
    if (table == TierTable::Solo) path = tier.solo_path;
    auto policy = std::make_unique<MlpPolicy>();
    if (!policy->load(path, error)) return nullptr;
    policy->set_temperature(static_cast<float>(tier.temperature));
    return policy;
}

}  // namespace keyumi::client
