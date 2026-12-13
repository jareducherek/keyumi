// The bot ladder as the client reads it, from a ladder.txt that Python's
// writer (keyumi.training.build_ladder.write_ladder) wrote: the fixture in
// tests/fixtures/ladder, which tests/python/test_tools.py checks the writer
// still writes byte for byte. Between them the two sides cannot drift apart.

#include <memory>
#include <string>

#include "keyumi/config.hpp"
#include "ladder.hpp"
#include "test_harness.hpp"

using namespace keyumi;
using namespace keyumi::client;

namespace {

const std::string kFolder = std::string(KEYUMI_SOURCE_DIR) + "/tests/fixtures/ladder";
const std::string kFixture = kFolder + "/ladder.txt";
constexpr std::uint64_t kHash = 0x0123456789abcdefull;

Ladder load() {
    Ladder ladder;
    std::string error;
    CHECK(load_ladder(kFixture, ladder, error));
    CHECK(error.empty());
    return ladder;
}

}  // namespace

KEYUMI_TEST(every_tier_python_wrote_is_read_weakest_first) {
    const Ladder ladder = load();
    CHECK_EQ(ladder.source, kFixture);
    CHECK_EQ(ladder.tiers.size(), std::size_t{4});
    if (ladder.tiers.size() != 4) return;
    // Written Novice, Adept, Mythic, Champion; read in order of Elo.
    CHECK_EQ(ladder.tiers[0].name, std::string("Novice"));
    CHECK_EQ(ladder.tiers[1].name, std::string("Adept"));
    CHECK_EQ(ladder.tiers[2].name, std::string("Champion"));
    CHECK_EQ(ladder.tiers[3].name, std::string("Mythic"));
    CHECK(ladder.tiers[0].elo == 1123.0 && ladder.tiers[3].elo == 1991.0);
    for (const LadderTier& tier : ladder.tiers) CHECK_EQ(tier.ruleset_hash, kHash);
}

KEYUMI_TEST(scripted_tiers_carry_their_skill) {
    const Ladder ladder = load();
    if (ladder.tiers.size() != 4) return;
    const LadderTier& novice = ladder.tiers[0];
    const LadderTier& adept = ladder.tiers[1];
    CHECK(novice.scripted && adept.scripted);
    CHECK(novice.skill == 0.0 && adept.skill == 0.6);
    CHECK(novice.path.empty() && novice.lobby_path.empty());
}

KEYUMI_TEST(trained_tiers_name_their_policies_beside_the_ladder) {
    const Ladder ladder = load();
    if (ladder.tiers.size() != 4) return;
    const LadderTier& champion = ladder.tiers[2];
    CHECK(!champion.scripted);
    CHECK_EQ(champion.path, kFolder + "/champion.kmlp");
    CHECK_EQ(champion.lobby_path, kFolder + "/champion-lobby.kmlp");
    // The writer's partner role is the client's monsters policy.
    CHECK_EQ(champion.monsters_path, kFolder + "/champion-partner.kmlp");
    CHECK_EQ(champion.solo_path, kFolder + "/champion-solo.kmlp");
    // No team candidates were given, so no team policy.
    CHECK(champion.team_path.empty());
    CHECK(champion.temperature == 0.0);
    const LadderTier& mythic = ladder.tiers[3];
    CHECK_EQ(mythic.path, kFolder + "/mythic.kmlp");
    CHECK(mythic.temperature == 0.5);
}

KEYUMI_TEST(tiers_are_found_by_name_in_any_case) {
    const Ladder ladder = load();
    const LadderTier* found = find_tier(ladder, "mYtHiC");
    CHECK(found != nullptr);
    if (found != nullptr) CHECK_EQ(found->name, std::string("Mythic"));
    CHECK(find_tier(ladder, "Nobody") == nullptr);
}

KEYUMI_TEST(a_tier_rated_under_other_rules_is_stale_and_a_missing_policy_unplayable) {
    Ladder ladder = load();
    if (ladder.tiers.size() != 4) return;
    const GameConfig config;  // whose hash is not the fixture's
    CHECK(config.hash() != kHash);
    check_ladder(ladder, config);
    for (const LadderTier& tier : ladder.tiers) CHECK(tier.stale);
    // The fixture ships no policies, so the trained tiers cannot be played.
    CHECK(ladder.tiers[0].playable && ladder.tiers[1].playable);
    CHECK(!ladder.tiers[2].playable && !ladder.tiers[2].problem.empty());
    std::string error;
    CHECK(make_tier_policy(ladder.tiers[1], error) != nullptr);
    CHECK(make_tier_policy(ladder.tiers[2], error) == nullptr);
    CHECK(!error.empty());
}

KEYUMI_TEST(a_missing_or_empty_ladder_is_an_error) {
    Ladder ladder;
    std::string error;
    CHECK(!load_ladder(kFolder + "/no-such-ladder.txt", ladder, error));
    CHECK(!error.empty());
    CHECK(!load_ladder("", ladder, error));
    CHECK_EQ(error, std::string("no ladder found"));
    CHECK_EQ(resolve_ladder_path("given.txt"), std::string("given.txt"));
}

KEYUMI_TEST_MAIN("ladder")
