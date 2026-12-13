#include "options.hpp"


#include "keyumi/lobby.hpp"

namespace keyumi::client {
namespace {

// "1:23.5", "83.5", or "83" seconds into a round, as ticks.
int parse_seek(const std::string& text) {
    const auto colon = text.find(':');
    double seconds = 0.0;
    if (colon == std::string::npos) {
        seconds = std::strtod(text.c_str(), nullptr);
    } else {
        seconds = 60.0 * std::strtod(text.substr(0, colon).c_str(), nullptr) +
                  std::strtod(text.substr(colon + 1).c_str(), nullptr);
    }
    return std::max(0, static_cast<int>(seconds * kTickRate + 0.5));
}

}  // namespace

std::optional<int> parse_options(int argc, char** argv, Options& options) {
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        const bool has_value = i + 1 < argc;
        int seat_flag = -1;
        if (argument.size() == 4 && argument.rfind("--p", 0) == 0 && argument[3] >= '1' && argument[3] <= '8') {
            seat_flag = argument[3] - '1';
        }
        if (seat_flag >= 0 && has_value) {
            options.cli_specs[static_cast<std::size_t>(seat_flag)] = argv[++i];
            options.skip_menu = true;
        } else if ((argument == "--mode" || argument == "--config") && has_value) {
            options.mode_request = argv[++i];
        } else if (argument == "--perf" && has_value) {
            // Unpaced frames, measured, then a report and quit.
            options.perf_frames = std::max(1, std::atoi(argv[++i]));
        } else if (argument == "--crash-test") {
            // Crashes on purpose, to check what crash.log records.
            options.crash_test = true;
            if (has_value && std::string(argv[i + 1]) == "stack") {
                options.crash_stack = true;
                ++i;
            }
        } else if (argument == "--mission" && has_value) {
            options.mission_request = argv[++i];
        } else if (argument == "--ladder" && has_value) {
            options.ladder_path = argv[++i];
        } else if (argument == "--assets" && has_value) {
            options.assets_path = argv[++i];
        } else if (argument == "--seed" && has_value) {
            options.seed = std::strtoull(argv[++i], nullptr, 10);
        } else if (argument == "--best-of" && has_value) {
            options.best_of = std::max(1, std::atoi(argv[++i]));
            options.best_of_given = true;
        } else if (argument == "--width" && has_value) {
            options.width_flag = std::atoi(argv[++i]);
        } else if (argument == "--height" && has_value) {
            options.height_flag = std::atoi(argv[++i]);
        } else if (argument == "--settings" && has_value) {
            options.settings_path = argv[++i];
        } else if (argument == "--mute") {
            options.mute = true;
        } else if (argument == "--hidden") {
            options.hidden = true;
        } else if (argument == "--screenshot" && has_value) {
            options.screenshot_path = argv[++i];
        } else if (argument == "--quit-after" && has_value) {
            options.quit_after = std::max(1, std::atoi(argv[++i]));
        } else if (argument == "--replay" && has_value) {
            options.replay_path = argv[++i];
        } else if (argument == "--quit-at-end" && has_value) {
            options.quit_at_end = std::max(0.0, std::strtod(argv[++i], nullptr));
        } else if (argument == "--no-record") {
            options.record = false;
        } else if (argument == "--brains") {
            options.show_brains = true;
        } else if (argument == "--netsim" && has_value) {
            // MS[:LOSS]: one-way latency, with jitter up to half as much again.
            const std::string value = argv[++i];
            LoopbackNetwork::Conditions conditions;
            conditions.latency_ms = std::strtod(value.c_str(), nullptr);
            conditions.jitter_ms = conditions.latency_ms / 2.0;
            const auto colon = value.find(':');
            conditions.loss = colon == std::string::npos ? 0.05 : std::strtod(value.c_str() + colon + 1, nullptr);
            options.netsim = conditions;
        } else if (argument == "--host") {
            options.host_port = kDefaultPort;
            if (has_value && std::isdigit(static_cast<unsigned char>(argv[i + 1][0]))) {
                options.host_port = static_cast<std::uint16_t>(std::atoi(argv[++i]));
            }
        } else if (argument == "--join" && has_value) {
            options.join_address = argv[++i];
        } else if (argument == "--name" && has_value) {
            options.name_flag = argv[++i];
        } else if (argument == "--autostart" && has_value) {
            options.autostart = std::max(1, std::atoi(argv[++i]));
        } else if (argument == "--round" && has_value) {
            options.replay_round = std::max(1, std::atoi(argv[++i]));
        } else if (argument == "--seek" && has_value) {
            options.replay_tick = parse_seek(argv[++i]);
        } else if (argument == "--play") {
            options.replay_play = true;
        } else if (argument == "--playlist" && has_value) {
            options.playlist_path = argv[++i];
        } else if (argument == "--input" && has_value) {
            options.input_script = argv[++i];
        } else if (argument == "--replays") {
            options.open_replays = true;
        } else if (argument == "--menu" && has_value) {
            options.menu_page = argv[++i];
        } else if (argument == "--maps") {
            options.open_maps = true;
            if (has_value && argv[i + 1][0] != '-') options.maps_pick = argv[++i];
        } else if (argument == "--viewer") {
            options.open_viewer = true;
        } else if (argument == "--view" && has_value) {
            options.open_viewer = true;
            options.viewer_pick = argv[++i];
        } else if (argument == "--help" || argument == "-h") {
            std::puts("keyumi_client [--mode NAME|PATH] [--p1 SPEC] ... [--p8 SPEC] [--seed N]");
            std::puts("              [--ladder PATH] [--assets PATH] [--best-of N] [--mute]");
            std::puts("              [--quit-after FRAMES] [--screenshot PATH] [--hidden]");
            std::puts("              [--no-record] [--replay PATH [--round N] [--seek M:SS] [--play] [--quit-at-end S]] [--brains]");
            std::puts("              [--playlist PATH]");
            std::puts("              [--viewer] [--view SPRITE[:ANIM]] [--netsim MS[:LOSS]]");
            std::puts("              [--host [PORT]] [--join ADDRESS[:PORT]|lan] [--name NAME] [--autostart N]");
            std::puts("              [--width W] [--height H] [--settings PATH] [--maps [MAP]] [--crash-test [stack]]");
            std::puts("              [--menu join|local|online|hiscores|tools|help|campaign|settings|controls] [--replays] [--mission NAME]");
            std::puts("  Matches are recorded to replays/ unless --no-record; --replay plays one back,");
            std::puts("  and --seek starts it paused at that moment, for screenshots (--play plays on from");
            std::puts("  it, so effects that need the frames before show); --quit-at-end closes");
            std::puts("  it S seconds after its last round ends. --playlist plays the moments a playlist");
            std::puts("  lists (python -m keyumi.training.moments writes them) one after another.");
            std::puts("  --viewer opens the sprite viewer; --view opens it on one sprite and animation.");
            std::puts("  --netsim plays seat 1 against the rest over a simulated connection with that");
            std::puts("  one-way latency in ms (plus up to half again of jitter) and loss, default 0.05.");
            std::puts("  --host opens a lobby for the mode on PORT (default 47820); --join enters one,");
            std::puts("  by address or by searching the local network with 'lan'. For trying it out");
            std::puts("  unattended, --autostart N has a host start once N guests are ready, and rematch");
            std::puts("  after each match; a guest with it is ready at once. --p1 SPEC plays your own");
            std::puts("  seat online as SPEC, such as bot:0.8.");
            std::puts("  Settings (volume, window, name, keys) are kept in");
            std::puts(("  " + default_settings_path() + ", or --settings PATH.").c_str());
            std::puts("  SPEC: human | mouse | keys | pad[:N] | bot[:SKILL] | mlp:PATH | ladder:NAME | idle");
            std::puts("  NAME: a file in config/modes, e.g. duel, sword_duel, platform_duel, coop_stages");
            return 0;
        } else {
            options.problem = "Unknown command line argument '" + argument + "': try --help.";
            return 2;
        }
    }
    return std::nullopt;
}

bool unattended_run(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--hidden" || argument == "--quit-after" || argument == "--perf") return true;
    }
    return false;
}

}  // namespace keyumi::client
