// The campaign: every mission listed loads as a PvM mode whose level passes
// the map checker, and progress survives being saved, read back, missing,
// or broken, with each mission unlocking the next.

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "campaign.hpp"
#include "keyumi/config_io.hpp"
#include "keyumi/map_check.hpp"
#include "keyumi/match.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/simulation.hpp"
#include "test_harness.hpp"

using namespace keyumi;
using namespace keyumi::client;

namespace {

const std::string kConfigDir = std::string(KEYUMI_SOURCE_DIR) + "/config";

std::string temp_path(const std::string& name) {
    return (std::filesystem::temp_directory_path() / name).string();
}

Campaign three_missions() {
    Campaign campaign;
    for (const char* stem : {"a", "b", "c"}) campaign.missions.push_back(Mission{stem, "", stem, "", ""});
    return campaign;
}

}  // namespace

KEYUMI_TEST(every_mission_loads_as_a_sound_pvm_mode) {
    Campaign campaign;
    std::vector<std::string> problems;
    CHECK(load_campaign(kConfigDir + "/campaign.toml", campaign, problems));
    for (const std::string& problem : problems) std::printf("      %s\n", problem.c_str());
    CHECK(problems.empty());
    CHECK(!campaign.name.empty());
    CHECK(campaign.missions.size() >= 3u);
    for (const Mission& mission : campaign.missions) {
        CHECK(!mission.title.empty());
        CHECK(!mission.brief.empty());
        GameConfig config;
        ConfigParseResult result;
        if (!config_load_file(mission.path, config, result) || !result.ok) {
            std::printf("      %s does not load\n", mission.path.c_str());
            for (const std::string& error : result.errors) std::printf("      %s\n", error.c_str());
            CHECK(false);
            continue;
        }
        CHECK(config.pvm());
        CHECK(config.stage_count > 0);
        for (const std::string& problem : check_level(config, config.active_players())) {
            std::printf("      %s: %s\n", mission.stem.c_str(), problem.c_str());
            CHECK(false);
        }
    }

    // Every mission file is listed, so none is left out of the order.
    int files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(kConfigDir + "/campaign")) {
        if (entry.path().extension() == ".toml") ++files;
    }
    CHECK_EQ(files, static_cast<int>(campaign.missions.size()));
}

KEYUMI_TEST(top_bots_clear_the_first_five_missions) {
    // The opening missions teach; two scripted bots at full skill clear
    // them, as a player would: through the match, so a wipe starts the
    // mission again, within ten minutes. Later ones are for people to judge
    // (checks.md).
    Campaign campaign;
    std::vector<std::string> problems;
    CHECK(load_campaign(kConfigDir + "/campaign.toml", campaign, problems));
    CHECK(campaign.missions.size() >= 10u);
    CHECK(campaign.missions.size() <= 20u);
    for (std::size_t index = 0; index < 5 && index < campaign.missions.size(); ++index) {
        GameConfig config;
        ConfigParseResult result;
        CHECK(config_load_file(campaign.missions[index].path, config, result));
        for (std::uint64_t seed = 1; seed <= 3; ++seed) {
            static Match match;
            const MatchRules rules;
            match_start(match, config, rules, seed);
            // The party at full skill; a rival plays at the skill its
            // mission gives it, as it does in the client.
            std::vector<ScriptedPolicy> bots;
            for (int seat = 0; seat < config.active_players(); ++seat) {
                bots.emplace_back(config.is_rival(seat) ? static_cast<double>(fx_to_float(config.rival_skill)) : 1.0);
            }
            int round = match.round;
            const auto reset_bots = [&] {
                for (int seat = 0; seat < config.active_players(); ++seat) {
                    bots[static_cast<std::size_t>(seat)].reset(seed * 31 + static_cast<std::uint64_t>(seat + round * 7));
                }
            };
            reset_bots();
            for (int tick = 0; tick < 10 * 60 * kTickRate && !match.over(); ++tick) {
                PlayerInput inputs[kMaxPlayers] = {};
                if (match.fighting()) {
                    for (int seat = 0; seat < config.active_players(); ++seat) {
                        inputs[seat] = bots[static_cast<std::size_t>(seat)].act(match.game, config, seat);
                    }
                }
                match_tick(match, config, rules, inputs);
                if (match.round != round) {
                    round = match.round;
                    reset_bots();
                }
            }
            const bool cleared = match.over() && match.round_winner == config.team_of_player(0);
            std::printf("      %s, seed %llu: %s, %d retries, %.0f s\n", campaign.missions[index].stem.c_str(),
                        static_cast<unsigned long long>(seed), cleared ? "cleared" : "not cleared", match.retries,
                        static_cast<double>(match.tick) / kTickRate);
            CHECK(cleared);
        }
    }
}

KEYUMI_TEST(a_bad_campaign_file_says_what_is_wrong) {
    const std::string path = temp_path("keyumi_campaign_bad.toml");
    std::ofstream(path) << "[campaign]\nname = \"x\"\n"
                           "[[missions]]\ntitle = \"no mode\"\n"
                           "[[missions]]\nmode = \"a\"\nbreif = \"typo\"\n"
                           "[[missions]]\nmode = \"a\"\n";
    Campaign campaign;
    std::vector<std::string> problems;
    CHECK(load_campaign(path, campaign, problems));
    for (const std::string& problem : problems) std::printf("      %s\n", problem.c_str());
    CHECK_EQ(problems.size(), std::size_t{3});
    CHECK_EQ(campaign.missions.size(), std::size_t{1});
}

KEYUMI_TEST(each_mission_unlocks_the_next) {
    const Campaign campaign = three_missions();
    CampaignProgress progress;
    CHECK(progress.unlocked(campaign, 0));
    CHECK(!progress.unlocked(campaign, 1));
    CHECK(!progress.unlocked(campaign, 3));
    CHECK_EQ(progress.cleared(campaign), 0);

    CHECK(progress.clear("a", 600, 2));
    CHECK(progress.unlocked(campaign, 1));
    CHECK(!progress.unlocked(campaign, 2));
    CHECK_EQ(progress.cleared(campaign), 1);

    // A second clear is not a first, and keeps the best of each.
    CHECK(!progress.clear("a", 900, 0));
    CHECK_EQ(progress.record("a").best_ticks, 600);
    CHECK_EQ(progress.record("a").fewest_deaths, 0);
}

KEYUMI_TEST(progress_is_saved_and_read_back) {
    const std::string path = temp_path("keyumi_progress/campaign.toml");
    std::filesystem::remove_all(std::filesystem::path(path).parent_path());
    CampaignProgress progress;
    progress.clear("01_first_blood", 1234, 1);
    progress.missions["02_wolf_run"].attempts = 3;
    std::string error;
    CHECK(save_progress(path, progress, error));

    CampaignProgress read;
    std::vector<std::string> problems;
    CHECK(load_progress(path, read, problems));
    CHECK(problems.empty());
    CHECK(read.record("01_first_blood").cleared);
    CHECK_EQ(read.record("01_first_blood").best_ticks, 1234);
    CHECK_EQ(read.record("01_first_blood").fewest_deaths, 1);
    CHECK(!read.record("02_wolf_run").cleared);
    CHECK_EQ(read.record("02_wolf_run").attempts, 3);
}

KEYUMI_TEST(a_survival_run_keeps_the_longest) {
    const std::string path = temp_path("keyumi_progress_lasted/campaign.toml");
    std::filesystem::remove_all(std::filesystem::path(path).parent_path());
    CampaignProgress progress;
    CHECK(progress.lasted("horde", 900));
    CHECK(!progress.lasted("horde", 600));
    CHECK(progress.lasted("horde", 1500));
    CHECK_EQ(progress.record("horde").longest_ticks, 1500);
    CHECK_EQ(progress.record("horde").attempts, 3);
    std::string error;
    CHECK(save_progress(path, progress, error));
    CampaignProgress read;
    std::vector<std::string> problems;
    CHECK(load_progress(path, read, problems));
    CHECK_EQ(read.record("horde").longest_ticks, 1500);
}

KEYUMI_TEST(missing_progress_is_a_fresh_start_and_broken_progress_is_kept) {
    CampaignProgress progress;
    std::vector<std::string> problems;
    CHECK(load_progress(temp_path("keyumi_no_such_progress.toml"), progress, problems));
    CHECK(problems.empty());
    CHECK(progress.missions.empty());

    // Not TOML: reported, and load says not to write over it.
    const std::string broken = temp_path("keyumi_broken_progress.toml");
    std::ofstream(broken) << "[missions.a\ncleared = true\n";
    CHECK(!load_progress(broken, progress, problems));
    CHECK_EQ(problems.size(), std::size_t{1});

    // TOML with a stray entry: the rest still reads.
    problems.clear();
    const std::string stray = temp_path("keyumi_stray_progress.toml");
    std::ofstream(stray) << "level = 3\n[missions.a]\ncleared = true\n";
    CHECK(load_progress(stray, progress, problems));
    CHECK_EQ(problems.size(), std::size_t{1});
    CHECK(progress.record("a").cleared);
}

KEYUMI_TEST(progress_lives_beside_the_settings) {
    CHECK_EQ(progress_path_beside("/x/Keyumi/settings.toml"),
             (std::filesystem::path("/x/Keyumi") / "campaign.toml").string());
    CHECK_EQ(progress_path_beside("settings.toml"), std::string("campaign.toml"));
}

KEYUMI_TEST_MAIN("campaign")
