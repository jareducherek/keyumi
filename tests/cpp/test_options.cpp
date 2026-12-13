// The client's command line: every flag lands where the game reads it, and a
// mistake stops it with an exit code rather than starting something else.

#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include "keyumi/lobby.hpp"
#include "options.hpp"
#include "test_harness.hpp"

using namespace keyumi;
using namespace keyumi::client;

namespace {

struct Parsed {
    Options options;
    std::optional<int> exit;
};

Parsed parse(std::initializer_list<const char*> arguments) {
    std::vector<std::string> owned = {"keyumi_client"};
    for (const char* argument : arguments) owned.emplace_back(argument);
    std::vector<char*> argv;
    for (std::string& argument : owned) argv.push_back(argument.data());
    Parsed parsed;
    parsed.exit = parse_options(static_cast<int>(argv.size()), argv.data(), parsed.options);
    return parsed;
}

}  // namespace

KEYUMI_TEST(no_flags_open_the_menu_with_the_defaults) {
    const Parsed parsed = parse({});
    CHECK(!parsed.exit);
    CHECK(!parsed.options.skip_menu);
    CHECK_EQ(parsed.options.cli_specs[0], std::string("human"));
    CHECK_EQ(parsed.options.best_of, 3);
    CHECK(!parsed.options.best_of_given);
    CHECK(parsed.options.record);
    CHECK_EQ(parsed.options.seed, std::uint64_t{1});
    CHECK_EQ(parsed.options.settings_path, default_settings_path());
}

KEYUMI_TEST(a_seat_flag_names_the_seat_and_skips_the_menu) {
    const Parsed parsed = parse({"--p1", "bot:0.5", "--p8", "mlp:bots/hero.kmlp", "--mode", "ffa4"});
    CHECK(!parsed.exit);
    CHECK(parsed.options.skip_menu);
    CHECK_EQ(parsed.options.cli_specs[0], std::string("bot:0.5"));
    CHECK_EQ(parsed.options.cli_specs[7], std::string("mlp:bots/hero.kmlp"));
    CHECK_EQ(parsed.options.mode_request, std::string("ffa4"));
    // --config is --mode's older name.
    CHECK_EQ(parse({"--config", "duel"}).options.mode_request, std::string("duel"));
    // There is no ninth seat.
    CHECK_EQ(parse({"--p9", "bot"}).exit, std::optional<int>(2));
}

KEYUMI_TEST(numbers_are_read_and_kept_in_range) {
    const Parsed parsed = parse({"--seed", "12345678901234", "--best-of", "0", "--quit-after", "-5", "--width",
                                 "1600", "--height", "900", "--perf", "0", "--autostart", "0", "--round", "-2"});
    CHECK(!parsed.exit);
    CHECK_EQ(parsed.options.seed, std::uint64_t{12345678901234});
    CHECK_EQ(parsed.options.best_of, 1);
    CHECK(parsed.options.best_of_given);
    CHECK_EQ(parsed.options.quit_after, 1);
    CHECK_EQ(*parsed.options.width_flag, 1600);
    CHECK_EQ(*parsed.options.height_flag, 900);
    CHECK_EQ(parsed.options.perf_frames, 1);
    CHECK_EQ(parsed.options.autostart, 1);
    CHECK_EQ(parsed.options.replay_round, 1);
}

KEYUMI_TEST(replay_flags_seek_to_a_moment) {
    const Parsed parsed = parse({"--replay", "replays/x.kreplay", "--seek", "1:23.5", "--play", "--quit-at-end", "-3"});
    CHECK(!parsed.exit);
    CHECK_EQ(parsed.options.replay_path, std::string("replays/x.kreplay"));
    CHECK_EQ(parsed.options.replay_tick, static_cast<int>(83.5 * kTickRate + 0.5));
    CHECK(parsed.options.replay_play);
    CHECK(parsed.options.quit_at_end == 0.0);
    CHECK_EQ(parse({"--seek", "83"}).options.replay_tick, 83 * kTickRate);
    CHECK_EQ(parse({}).options.replay_tick, -1);
}

KEYUMI_TEST(online_flags_take_an_optional_port) {
    CHECK_EQ(*parse({"--host"}).options.host_port, kDefaultPort);
    CHECK_EQ(*parse({"--host", "5000"}).options.host_port, std::uint16_t{5000});
    // A flag after --host is a flag, not a port.
    const Parsed hosting = parse({"--host", "--name", "Robin", "--autostart", "2"});
    CHECK(!hosting.exit);
    CHECK_EQ(*hosting.options.host_port, kDefaultPort);
    CHECK_EQ(*hosting.options.name_flag, std::string("Robin"));
    CHECK_EQ(hosting.options.autostart, 2);
    CHECK_EQ(*parse({"--join", "lan"}).options.join_address, std::string("lan"));
    CHECK(!parse({}).options.join_address);
}

KEYUMI_TEST(netsim_reads_latency_and_loss) {
    const Parsed default_loss = parse({"--netsim", "80"});
    CHECK(default_loss.options.netsim.has_value());
    CHECK(default_loss.options.netsim->latency_ms == 80.0);
    CHECK(default_loss.options.netsim->jitter_ms == 40.0);
    CHECK(default_loss.options.netsim->loss == 0.05);
    CHECK(parse({"--netsim", "120:0.2"}).options.netsim->loss == 0.2);
}

KEYUMI_TEST(screens_open_with_or_without_a_pick) {
    const Parsed maps = parse({"--maps"});
    CHECK(maps.options.open_maps && maps.options.maps_pick.empty());
    CHECK_EQ(parse({"--maps", "pillars"}).options.maps_pick, std::string("pillars"));
    const Parsed then_flag = parse({"--maps", "--mute"});
    CHECK(then_flag.options.maps_pick.empty() && then_flag.options.mute);
    const Parsed viewer = parse({"--view", "archer:run"});
    CHECK(viewer.options.open_viewer);
    CHECK_EQ(viewer.options.viewer_pick, std::string("archer:run"));
    CHECK_EQ(parse({"--menu", "settings"}).options.menu_page, std::string("settings"));
    CHECK(parse({"--replays"}).options.open_replays);
}

KEYUMI_TEST(switches_turn_things_on_and_off) {
    const Parsed parsed = parse({"--mute", "--hidden", "--no-record", "--brains", "--crash-test", "--screenshot",
                                 "shot.png", "--settings", "/tmp/keyumi.toml", "--ladder", "l.txt", "--assets", "a",
                                 "--mission", "05_crypt_of_imps", "--playlist", "p.toml"});
    CHECK(!parsed.exit);
    CHECK(parsed.options.mute && parsed.options.hidden && parsed.options.show_brains && parsed.options.crash_test);
    CHECK(!parsed.options.record);
    CHECK_EQ(parsed.options.screenshot_path, std::string("shot.png"));
    CHECK_EQ(parsed.options.settings_path, std::string("/tmp/keyumi.toml"));
    CHECK_EQ(parsed.options.ladder_path, std::string("l.txt"));
    CHECK_EQ(parsed.options.assets_path, std::string("a"));
    CHECK_EQ(parsed.options.mission_request, std::string("05_crypt_of_imps"));
    CHECK_EQ(parsed.options.playlist_path, std::string("p.toml"));
}

KEYUMI_TEST(mistakes_and_help_stop_with_an_exit_code) {
    CHECK_EQ(parse({"--no-such-flag"}).exit, std::optional<int>(2));
    // A flag that needs a value and is given none is a mistake too.
    CHECK_EQ(parse({"--mode"}).exit, std::optional<int>(2));
    CHECK_EQ(parse({"--p2"}).exit, std::optional<int>(2));
    CHECK_EQ(parse({"--help"}).exit, std::optional<int>(0));
    CHECK_EQ(parse({"-h"}).exit, std::optional<int>(0));
}

KEYUMI_TEST_MAIN("options")
