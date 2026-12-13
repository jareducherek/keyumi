// What the menu works out again after each change, and in what order: the
// copies of this sequence once spread over the client disagreed, so a
// mission change left the ladder unchecked and a setup change remembered a
// bot chosen for the rules before it.

#include <array>
#include <cstddef>

#include "refresh.hpp"
#include "test_harness.hpp"

using namespace keyumi::client;

namespace {

constexpr std::array<Change, 8> kChanges = {Change::Mode,    Change::Setup,  Change::Mission, Change::Bots,
                                            Change::Players, Change::Online, Change::Files,   Change::Startup};

std::size_t position(Step step) {
    for (std::size_t index = 0; index < kRefreshOrder.size(); ++index) {
        if (kRefreshOrder[index] == step) return index;
    }
    return kRefreshOrder.size();
}

}  // namespace

KEYUMI_TEST(every_step_has_one_place_in_the_order) {
    for (std::size_t index = 0; index < kRefreshOrder.size(); ++index) {
        CHECK_EQ(static_cast<std::size_t>(kRefreshOrder[index]), index);
    }
    // Each step after what it reads: the setup before the rules, the rules
    // before the ladder and the bots, the bots before they are remembered,
    // and the menu after all of it.
    CHECK(position(Step::RecallSetup) < position(Step::LoadRules));
    CHECK(position(Step::LoadRules) < position(Step::CheckLadder));
    CHECK(position(Step::CheckLadder) < position(Step::ChooseBots));
    CHECK(position(Step::ChooseBots) < position(Step::Remember));
    CHECK(position(Step::Remember) < position(Step::RebuildMenu));
    CHECK(position(Step::RebuildBoards) < position(Step::RebuildMenu));
}

KEYUMI_TEST(reading_the_rules_runs_everything_made_from_them) {
    for (const Change change : kChanges) {
        if (!refresh_runs(change, Step::LoadRules)) continue;
        CHECK(refresh_runs(change, Step::CheckLadder));
        CHECK(refresh_runs(change, Step::FollowMode));
        CHECK(refresh_runs(change, Step::ChooseBots));
        CHECK(refresh_runs(change, Step::RebuildMenu));
        CHECK(refresh_runs(change, Step::ResetBackdrop));
    }
}

KEYUMI_TEST(every_change_rebuilds_the_menu) {
    for (const Change change : kChanges) CHECK(refresh_runs(change, Step::RebuildMenu));
}

KEYUMI_TEST(a_mission_change_checks_the_ladder_and_chooses_bots) {
    CHECK(refresh_runs(Change::Mission, Step::LoadRules));
    CHECK(refresh_runs(Change::Mission, Step::CheckLadder));
    CHECK(refresh_runs(Change::Mission, Step::ChooseBots));
    CHECK(refresh_runs(Change::Mission, Step::Remember));
}

KEYUMI_TEST(only_a_new_mode_recalls_its_setup) {
    for (const Change change : kChanges) {
        CHECK_EQ(refresh_runs(change, Step::RecallSetup), change == Change::Mode);
    }
    CHECK(refresh_recalls_bots(Change::Mode));
    CHECK(!refresh_recalls_bots(Change::Setup));
    CHECK(!refresh_recalls_bots(Change::Mission));
}

KEYUMI_TEST(only_the_players_choices_are_remembered) {
    CHECK(refresh_runs(Change::Mode, Step::Remember));
    CHECK(refresh_runs(Change::Setup, Step::Remember));
    CHECK(refresh_runs(Change::Mission, Step::Remember));
    CHECK(refresh_runs(Change::Bots, Step::Remember));
    CHECK(!refresh_runs(Change::Players, Step::Remember));
    CHECK(!refresh_runs(Change::Online, Step::Remember));
    CHECK(!refresh_runs(Change::Files, Step::Remember));
    CHECK(!refresh_runs(Change::Startup, Step::Remember));
}

KEYUMI_TEST(a_bot_changes_only_what_shows_it) {
    for (const Step step : kRefreshOrder) {
        const bool runs = refresh_runs(Change::Bots, step);
        CHECK_EQ(runs, step == Step::Remember || step == Step::RebuildMenu);
    }
}

KEYUMI_TEST(only_the_files_rebuild_the_boards) {
    for (const Change change : kChanges) {
        CHECK_EQ(refresh_runs(change, Step::RebuildBoards), change == Change::Files);
    }
}

KEYUMI_TEST(the_rules_news_is_said_where_it_matters) {
    CHECK(refresh_news(Change::Files) == RulesNews::Always);
    CHECK(refresh_news(Change::Online) == RulesNews::Never);
    CHECK(refresh_news(Change::Mode) == RulesNews::Problems);
    CHECK(refresh_news(Change::Setup) == RulesNews::Problems);
}

KEYUMI_TEST_MAIN("refresh")
