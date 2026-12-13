#include "campaign.hpp"

#include <algorithm>
#include <filesystem>
#include <sstream>

#include "keyumi/file_io.hpp"
#include "toml_file.hpp"

namespace keyumi::client {
namespace {

std::string where(const std::string& path, const toml::node& node) {
    return path + ":" + std::to_string(node.source().begin.line) + ": ";
}

}  // namespace

bool load_campaign(const std::string& path, Campaign& campaign, std::vector<std::string>& problems) {
    toml::table table;
    if (!read_toml(path, table, problems)) return false;
    campaign = Campaign{};
    const std::filesystem::path directory = std::filesystem::path(path).parent_path() / "campaign";
    for (auto&& [key, node] : table) {
        if (key.str() == "campaign") {
            const toml::table* about = node.as_table();
            if (about == nullptr) {
                problems.push_back(where(path, node) + "'campaign' should be a table");
                continue;
            }
            campaign.name = about->get("name") ? about->get("name")->value_or(std::string()) : std::string();
            campaign.description =
                about->get("description") ? about->get("description")->value_or(std::string()) : std::string();
        } else if (key.str() == "missions") {
            const toml::array* missions = node.as_array();
            if (missions == nullptr) {
                problems.push_back(where(path, node) + "'missions' should be a list, each written [[missions]]");
                continue;
            }
            for (const toml::node& item : *missions) {
                const toml::table* entry = item.as_table();
                if (entry == nullptr) {
                    problems.push_back(where(path, item) + "each mission should be a table");
                    continue;
                }
                Mission mission;
                for (auto&& [field, value] : *entry) {
                    const std::string text = value.value_or(std::string());
                    if (field.str() == "mode") {
                        mission.stem = text;
                    } else if (field.str() == "title") {
                        mission.title = text;
                    } else if (field.str() == "brief") {
                        mission.brief = text;
                    } else if (field.str() == "rival") {
                        mission.rival = text;
                    } else {
                        problems.push_back(where(path, value) + "unknown key '" + std::string(field.str()) +
                                           "' in a mission (expected mode, title, brief, rival)");
                    }
                }
                if (mission.stem.empty()) {
                    problems.push_back(where(path, item) + "a mission needs 'mode', the file in campaign/ it plays");
                    continue;
                }
                const bool repeated = std::any_of(campaign.missions.begin(), campaign.missions.end(),
                                                  [&](const Mission& other) { return other.stem == mission.stem; });
                if (repeated) {
                    problems.push_back(where(path, item) + "'" + mission.stem + "' is listed twice");
                    continue;
                }
                mission.path = (directory / (mission.stem + ".toml")).string();
                if (mission.title.empty()) mission.title = mission.stem;
                campaign.missions.push_back(std::move(mission));
            }
        } else {
            problems.push_back(where(path, node) + "unknown key '" + std::string(key.str()) +
                               "' (expected [campaign] and [[missions]])");
        }
    }
    return true;
}

bool CampaignProgress::unlocked(const Campaign& campaign, int index) const {
    if (index <= 0) return index == 0;
    if (index >= static_cast<int>(campaign.missions.size())) return false;
    return record(campaign.missions[static_cast<std::size_t>(index - 1)].stem).cleared;
}

int CampaignProgress::cleared(const Campaign& campaign) const {
    int count = 0;
    for (const Mission& mission : campaign.missions) {
        if (!record(mission.stem).cleared) break;
        ++count;
    }
    return count;
}

bool CampaignProgress::lasted(const std::string& stem, int ticks) {
    MissionRecord& record = missions[stem];
    ++record.attempts;
    if (ticks <= record.longest_ticks) return false;
    record.longest_ticks = ticks;
    return true;
}

bool CampaignProgress::clear(const std::string& stem, int ticks, int deaths) {
    MissionRecord& record = missions[stem];
    const bool first = !record.cleared;
    record.cleared = true;
    if (first || ticks < record.best_ticks) record.best_ticks = ticks;
    if (first || deaths < record.fewest_deaths) record.fewest_deaths = deaths;
    return first;
}

std::string progress_path_beside(const std::string& settings_path) {
    const std::filesystem::path settings(settings_path);
    return (settings.has_parent_path() ? settings.parent_path() / "campaign.toml" : std::filesystem::path("campaign.toml"))
        .string();
}

bool load_progress(const std::string& path, CampaignProgress& progress, std::vector<std::string>& problems) {
    std::error_code missing;
    if (!std::filesystem::exists(path, missing)) return true;
    toml::table table;
    if (!read_toml(path, table, problems)) return false;
    const toml::table* missions = table.get_as<toml::table>("missions");
    for (auto&& [key, node] : table) {
        if (key.str() != "missions") problems.push_back(std::string(key.str()) + " is not part of campaign progress");
    }
    if (missions == nullptr) return true;
    for (auto&& [stem, node] : *missions) {
        const toml::table* entry = node.as_table();
        if (entry == nullptr) {
            problems.push_back("missions." + std::string(stem.str()) + " should be a table");
            continue;
        }
        MissionRecord record;
        record.cleared = entry->get("cleared") ? entry->get("cleared")->value_or(false) : false;
        const auto number = [&](const char* name) {
            const toml::node* value = entry->get(name);
            return value ? static_cast<int>(std::max<std::int64_t>(0, value->value_or(std::int64_t{0}))) : 0;
        };
        record.attempts = number("attempts");
        record.best_ticks = number("best_ticks");
        record.fewest_deaths = number("fewest_deaths");
        record.longest_ticks = number("longest_ticks");
        progress.missions[std::string(stem.str())] = record;
    }
    return true;
}

bool save_progress(const std::string& path, const CampaignProgress& progress, std::string& error) {
    std::ostringstream out;
    out << "# Keyumi's campaign progress, written as missions are played. Times are\n"
           "# in ticks, 60 a second. Delete a mission's table to play it fresh.\n";
    for (const auto& [stem, record] : progress.missions) {
        out << "\n[missions." << toml::value<std::string>(stem) << "]\n";
        out << "cleared = " << (record.cleared ? "true" : "false") << "\n";
        out << "attempts = " << record.attempts << "\n";
        out << "best_ticks = " << record.best_ticks << "\n";
        out << "fewest_deaths = " << record.fewest_deaths << "\n";
        if (record.longest_ticks > 0) out << "longest_ticks = " << record.longest_ticks << "\n";
    }
    return write_file_atomically(path, out.str(), error, KeepBackup::Yes);
}

}  // namespace keyumi::client
