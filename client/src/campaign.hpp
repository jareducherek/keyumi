// The campaign: missions against monsters, played in order, each unlocking
// the next.
//
// config/campaign.toml lists the missions:
//
//   [campaign]
//   name = "The Long Road"
//   description = "..."
//
//   [[missions]]
//   mode = "01_the_yard"       config/campaign/01_the_yard.toml
//   title = "The Yard"
//   brief = "Grunts are coming over the wall. Hold the yard."
//   rival = "ladder:Hero"      who plays its rivals, if not the built-in bot
//
// Each mission is a mode file like any other, a PvM ruleset that names its
// map and lays out its stages and waves, kept in config/campaign rather than
// config/modes so the mode list stays for free play.
//
// Progress is kept beside the settings file, in campaign.toml, the same way:
// written whole and renamed into place, with the copy before kept as
// campaign.toml.bak; a missing file is a fresh start, and one that will not
// parse is reported and never written over.

#pragma once

#include <map>
#include <string>
#include <vector>

namespace keyumi::client {

struct Mission {
    std::string stem;   // its file's name, which progress is kept under
    std::string path;   // the mode file
    std::string title;
    std::string brief;
    // Who plays the mission's rivals, as a seat spec such as "ladder:Hero";
    // empty is the built-in bot at the mission's rival_skill.
    std::string rival;
};

struct Campaign {
    std::string name;
    std::string description;
    std::vector<Mission> missions;
};

// Reads the campaign file; mission paths are resolved beside it, in
// campaign/. Problems are appended; returns false if it cannot be read.
bool load_campaign(const std::string& path, Campaign& campaign, std::vector<std::string>& problems);

struct MissionRecord {
    bool cleared = false;
    int attempts = 0;
    int best_ticks = 0;     // the fastest clear, 0 before the first
    int fewest_deaths = 0;  // across the team, on the clears
    int longest_ticks = 0;  // the longest run, for modes that are about lasting
};

struct CampaignProgress {
    std::map<std::string, MissionRecord> missions;

    [[nodiscard]] MissionRecord record(const std::string& stem) const {
        const auto found = missions.find(stem);
        return found == missions.end() ? MissionRecord{} : found->second;
    }
    // The first mission is always open; every other opens when the one
    // before it is cleared.
    [[nodiscard]] bool unlocked(const Campaign& campaign, int index) const;
    // How many are cleared, in order from the first.
    [[nodiscard]] int cleared(const Campaign& campaign) const;
    // A clear: marks the mission and keeps the best time and fewest deaths.
    // Returns true when this is the first time it was cleared.
    bool clear(const std::string& stem, int ticks, int deaths);
    // A run that ended, however: keeps the longest. Returns true for a new one.
    bool lasted(const std::string& stem, int ticks);
};

// campaign.toml in the directory the settings file is in.
std::string progress_path_beside(const std::string& settings_path);
bool load_progress(const std::string& path, CampaignProgress& progress, std::vector<std::string>& problems);
bool save_progress(const std::string& path, const CampaignProgress& progress, std::string& error);

}  // namespace keyumi::client
