// The menu's match setup: arenas, players, the goal, and variants laid over
// a mode as it loads.

#include <algorithm>
#include <string>

#include "keyumi/config_io.hpp"
#include "keyumi/game_state.hpp"
#include "match_setup.hpp"
#include "test_harness.hpp"

using namespace keyumi;
using namespace keyumi::client;

namespace {

const std::string kConfig = std::string(KEYUMI_SOURCE_DIR) + "/config";

GameConfig load(const std::string& mode) {
    GameConfig config;
    ConfigParseResult result;
    config_load_file(kConfig + "/modes/" + mode + ".toml", config, result);
    return config;
}

int find(const std::vector<ArenaChoice>& arenas, const std::string& stem) {
    for (std::size_t i = 0; i < arenas.size(); ++i) {
        if (arenas[i].stem == stem) return static_cast<int>(i);
    }
    return -1;
}

}  // namespace

KEYUMI_TEST(arenas_are_the_versus_maps_with_the_standard_first) {
    const std::vector<ArenaChoice> arenas = find_arenas(kConfig + "/maps");
    CHECK(!arenas.empty());
    CHECK_EQ(arenas.front().stem, std::string("pillars"));
    CHECK(find(arenas, "thornwood") >= 0);
    CHECK(find(arenas, "crossroads") >= 0);
    // Nothing for monsters, campaign or trial.
    CHECK_EQ(find(arenas, "horde_field"), -1);
    CHECK_EQ(find(arenas, "glade"), -1);
    // Trial maps are listed, but only for Trials.
    const int trial = find(arenas, "trial_pillars");
    CHECK(trial >= 0);
    CHECK(arenas[static_cast<std::size_t>(trial)].trial);
    CHECK(!arena_fits(load("duel"), arenas[static_cast<std::size_t>(trial)]));
    CHECK(arena_fits(load("trials"), arenas[static_cast<std::size_t>(trial)]));
    CHECK(!arena_fits(load("trials"), arenas[static_cast<std::size_t>(find(arenas, "thornwood"))]));
    CHECK_EQ(arenas[static_cast<std::size_t>(find(arenas, "crossroads"))].max_players, 4);
}

KEYUMI_TEST(a_setup_swaps_the_arena_and_clamps_the_players) {
    const std::vector<ArenaChoice> arenas = find_arenas(kConfig + "/maps");
    GameConfig config = load("duel");
    MatchSetup setup;
    setup.arena = find(arenas, "drawbridge");
    setup.players = 4;
    CHECK(apply_setup(config, setup, arenas).empty());
    // Drawbridge seats two, so four is brought down to it.
    CHECK_EQ(config.player_count, 2);
    GameConfig drawbridge;
    ConfigParseResult result;
    config_load_file(kConfig + "/modes/drawbridge.toml", drawbridge, result);
    CHECK_EQ(config.wall_count, drawbridge.wall_count);

    config = load("duel");
    setup.arena = find(arenas, "crossroads");
    CHECK(apply_setup(config, setup, arenas).empty());
    CHECK_EQ(config.player_count, 4);
}

KEYUMI_TEST(a_team_mode_keeps_its_seats) {
    const std::vector<ArenaChoice> arenas = find_arenas(kConfig + "/maps");
    GameConfig config = load("teams_2v2");
    CHECK(!players_adjustable(config));
    MatchSetup setup;
    setup.players = 2;
    apply_setup(config, setup, arenas);
    CHECK_EQ(config.player_count, 4);
}

KEYUMI_TEST(the_goal_sets_rounds_or_kills) {
    const std::vector<ArenaChoice> arenas;
    GameConfig duel = load("duel");
    MatchSetup setup;
    setup.goal = 7;
    apply_setup(duel, setup, arenas);
    CHECK_EQ(duel.rounds_to_win, 7);
    CHECK_EQ(goal_of(duel), 7);

    GameConfig hunt = load("headhunters");
    setup.goal = 99;
    apply_setup(hunt, setup, arenas);
    CHECK_EQ(hunt.kills_to_win, goal_max(hunt));
    CHECK_EQ(hunt.rounds_to_win, 1);
}

KEYUMI_TEST(variants_reach_every_seat) {
    const std::vector<ArenaChoice> arenas;
    const auto with = [&](Variant variant) {
        GameConfig config = load("bow_vs_sword");
        MatchSetup setup;
        setup.variant = variant;
        apply_setup(config, setup, arenas);
        return config;
    };
    CHECK_EQ(with(Variant::NoSwords).player(1).has_sword, 0);
    CHECK_EQ(with(Variant::SwordsOnly).player(1).has_bow, 0);
    CHECK_EQ(with(Variant::Shields).player(0).start_shield, 1);
    CHECK_EQ(with(Variant::BombArrows).player(1).start_arrows, static_cast<int>(ArrowKind::Explosive));
    CHECK_EQ(with(Variant::Wings).player(0).start_wings, 1);
    CHECK_EQ(with(Variant::NoChests).pickup_interval, 0);
    for (int v = 0; v < static_cast<int>(Variant::Count); ++v) {
        CHECK(std::string(variant_title(static_cast<Variant>(v))).size() > 0);
    }
}

KEYUMI_TEST(a_trial_takes_any_trial_map) {
    const std::vector<ArenaChoice> arenas = find_arenas(kConfig + "/maps");
    GameConfig config = load("trials");
    CHECK(is_trial(config));
    CHECK(!is_trial(load("horde")));
    MatchSetup setup;
    setup.arena = find(arenas, "trial_thornwood");
    setup.variant = Variant::Wings;
    CHECK(apply_setup(config, setup, arenas).empty());
    GameConfig thornwood;
    ConfigParseResult result;
    config_load_file(kConfig + "/maps/trial_thornwood.toml", thornwood, result);
    CHECK_EQ(config.wall_count, thornwood.wall_count);
    CHECK_EQ(config.monster_spawn_count, 8);
    // Nothing else of the setup touches a trial.
    CHECK_EQ(config.player(0).start_wings, 0);
    CHECK_EQ(config.player_count, 1);

    // A versus arena is no trial's.
    GameConfig again = load("trials");
    setup.arena = find(arenas, "thornwood");
    apply_setup(again, setup, arenas);
    CHECK_EQ(again.monster_spawn_count, 8);
    CHECK_EQ(again.wall_count, load("trials").wall_count);
}

KEYUMI_TEST(a_mode_against_monsters_is_left_alone) {
    const std::vector<ArenaChoice> arenas = find_arenas(kConfig + "/maps");
    GameConfig config = load("horde");
    const std::uint64_t before = config.hash();
    MatchSetup setup;
    setup.arena = 0;
    setup.variant = Variant::Wings;
    apply_setup(config, setup, arenas);
    CHECK_EQ(config.hash(), before);
}

KEYUMI_TEST_MAIN("setup")
