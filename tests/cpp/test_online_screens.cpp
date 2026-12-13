// The online screens, worked out in one place from the lobby's phase and a
// guest's stage, and a match's failure said from structured codes rather
// than read out of another machine's words.

#include <string>

#include "keyumi/config.hpp"
#include "keyumi/netplay.hpp"
#include "online.hpp"
#include "test_harness.hpp"

using namespace keyumi;
using namespace keyumi::client;

namespace {

NetMismatch mismatch_between(const GameConfig& left, std::uint64_t left_seed, const GameConfig& right,
                             std::uint64_t right_seed, const MatchRules& left_rules = MatchRules{}) {
    LoopbackNetwork network(2, LoopbackNetwork::Conditions{20.0, 0.0, 0.0, 0.0}, 1);
    NetSession a(left, left_rules, left_seed, 0b01, {NetPeer{1, 0b10}}, network.endpoint(0));
    NetSession b(right, MatchRules{}, right_seed, 0b10, {NetPeer{0, 0b01}}, network.endpoint(1));
    for (int i = 0; i < 30; ++i) {
        network.advance(16.0);
        a.poll(network.now());
        b.poll(network.now());
    }
    return a.mismatch();
}

}  // namespace

KEYUMI_TEST(each_phase_and_stage_has_one_screen) {
    using Stage = LobbyGuest::Stage;
    const Stage joining = Stage::Joining;
    const Stage downloading = Stage::Downloading;
    const Stage waiting = Stage::Waiting;
    const Stage playing = Stage::Playing;
    const Stage refused = Stage::Refused;
    const Stage lost = Stage::Lost;
    CHECK(online_screen(Online::Phase::Searching, false, nullptr) == OnlineScreen::Searching);
    CHECK(online_screen(Online::Phase::Lobby, true, nullptr) == OnlineScreen::Resolving);
    CHECK(online_screen(Online::Phase::Lobby, false, &joining) == OnlineScreen::Connecting);
    CHECK(online_screen(Online::Phase::Lobby, false, &downloading) == OnlineScreen::Lobby);
    CHECK(online_screen(Online::Phase::Lobby, false, &waiting) == OnlineScreen::Lobby);
    CHECK(online_screen(Online::Phase::Playing, false, &playing) == OnlineScreen::Playing);
    CHECK(online_screen(Online::Phase::Lobby, false, &refused) == OnlineScreen::Failed);
    CHECK(online_screen(Online::Phase::Playing, false, &lost) == OnlineScreen::Failed);
    CHECK(online_screen(Online::Phase::Failed, false, &waiting) == OnlineScreen::Failed);
    // The host has no guest stage of its own.
    CHECK(online_screen(Online::Phase::Lobby, false, nullptr) == OnlineScreen::Lobby);
    CHECK(online_screen(Online::Phase::Playing, false, nullptr) == OnlineScreen::Playing);
}

KEYUMI_TEST(a_mismatch_is_named_by_its_code) {
    const std::string tail = "; you both need the same build and rules";
    CHECK_EQ(describe_net_problem(NetProblem::SetupMismatch, NetMismatch::Ruleset, "", "GuestK", "peer 1 has", true),
             "GuestK has a different ruleset" + tail);
    CHECK_EQ(describe_net_problem(NetProblem::SetupMismatch, NetMismatch::Build, "0.3.0", "HostJ", "", false),
             "HostJ has a different build (Keyumi 0.3.0)" + tail);
    CHECK_EQ(describe_net_problem(NetProblem::SetupMismatch, NetMismatch::Build, "", "HostJ", "", false),
             "HostJ has a different build" + tail);
    CHECK_EQ(describe_net_problem(NetProblem::SetupMismatch, NetMismatch::InputDelay, "", "A", "", false),
             "A has a different input delay" + tail);
    // Whatever the other machine wrote in its detail, the words are ours.
    CHECK_EQ(describe_net_problem(NetProblem::SetupMismatch, NetMismatch::Seats, "", "A", "different nonsense", false),
             "A has a different seats" + tail);
    CHECK_EQ(describe_net_problem(NetProblem::SetupMismatch, NetMismatch::None, "", "A", "", false),
             "A has a different setup" + tail);
}

KEYUMI_TEST(other_problems_say_whose_they_were) {
    CHECK_EQ(describe_net_problem(NetProblem::Desync, NetMismatch::None, "", "GuestK", "", true),
             std::string("the host's match fell out of step with GuestK, so it stopped rather than play two different games"));
    CHECK_EQ(describe_net_problem(NetProblem::Unreachable, NetMismatch::None, "", "GuestK", "", true),
             std::string("the host lost touch with GuestK"));
    CHECK_EQ(describe_net_problem(NetProblem::Unreachable, NetMismatch::None, "", "x", "never heard from HostJ", false),
             std::string("never heard from HostJ"));
    CHECK_EQ(describe_net_problem(NetProblem::None, NetMismatch::None, "", "x", "", false),
             std::string("the match could not go on"));
}

KEYUMI_TEST(a_session_names_what_differed) {
    GameConfig config;
    GameConfig other = config;
    other.players[0].sword_damage += 1;
    CHECK(mismatch_between(config, 5, other, 5) == NetMismatch::Ruleset);
    CHECK(mismatch_between(config, 5, config, 6) == NetMismatch::Seed);
    MatchRules longer;
    longer.best_of += 2;
    CHECK(mismatch_between(config, 5, config, 5, longer) == NetMismatch::MatchRules);
    CHECK(mismatch_between(config, 5, config, 5) == NetMismatch::None);
}

KEYUMI_TEST_MAIN("online_screens")
