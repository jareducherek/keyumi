// Keyumi client: local play, the opponent ladder, game modes, and the
// playtest loop.
//
//   keyumi_client [--mode NAME|PATH] [--p1 SPEC] ... [--p8 SPEC] [--config PATH]
//                 [--seed N] [--ladder PATH] [--assets PATH] [--best-of N] [--mute]
//
// With no seat flags the client opens on a menu: pick a mode at the top, then
// an opponent (or, in PvM, a partner) from the bot ladder. Any seat flag skips
// the menu and starts a match straight away; seats the mode has but the flags
// do not mention are played by the scripted bot.
//
// --mode takes a file in config/modes by name (e.g. --mode coop_stages) or a
// path. --config is the same thing under its older name.
//
// --netsim MS[:LOSS] plays seat 1 on this side of a simulated connection and
// every other seat on the far side, through the rollback netcode.
//
// SPEC is one of:
//   human        mouse and keyboard for seat 1, then gamepads or the arrow keys
//   mouse        WASD plus mouse aim (only one seat can hold the mouse)
//   keys         arrow keys with auto-aim
//   pad[:N]      gamepad N
//   bot[:SKILL]  the scripted bot, skill in [0, 1]
//   mlp:PATH     a trained policy exported to .kmlp
//   ladder:NAME  a tier from bots/ladder.txt, by name
//   idle         stands still
//
// The simulation runs on its own fixed 60 Hz clock regardless of the render
// rate, because every tick has to be reproducible.

#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "keyumi/game_state.hpp"
#include "keyumi/netplay.hpp"
#include "seat_spec.hpp"
#include "settings.hpp"

namespace keyumi::client {

struct Options {
    SeatSpecs cli_specs = {"human", "human"};
    bool skip_menu = false;
    std::string mission_request;
    bool crash_test = false;
    // --crash-test stack overflows the stack instead, to check that the
    // handler still runs on a stack of its own.
    bool crash_stack = false;
    int perf_frames = 0;
    std::string mode_request;
    std::string ladder_path;
    std::string assets_path;
    std::uint64_t seed = 1;
    std::optional<int> width_flag;
    std::optional<int> height_flag;
    std::string settings_path = default_settings_path();
    int best_of = 3;
    bool best_of_given = false;
    bool mute = false;
    // No window on screen, for unattended runs that only want a screenshot.
    bool hidden = false;
    std::string screenshot_path;
    int quit_after = 0;
    std::string replay_path;
    // With --replay, seconds to stay on once the last round ends before
    // closing; below zero stays.
    double quit_at_end = -1.0;
    bool record = true;
    bool show_brains = false;
    std::optional<LoopbackNetwork::Conditions> netsim;
    int replay_round = 1;
    int replay_tick = -1;
    bool replay_play = false;  // plays on from --seek rather than pausing there
    std::string playlist_path;
    // --host and --join go straight to a lobby.
    std::optional<std::uint16_t> host_port;
    std::optional<std::string> join_address;
    std::optional<std::string> name_flag;
    // --autostart N, for trying online play without anyone at the keys: a
    // host starts once N guests are ready, and a rematch a few seconds after
    // each match ends; a guest is ready as soon as it joins. With --p1 SPEC
    // the player's own seat is played by SPEC, a bot say, rather than a human.
    int autostart = 0;
    bool open_viewer = false;
    // --maps opens the map browser, on one map when named.
    bool open_maps = false;
    // --menu opens the menu on one of its pages.
    std::string menu_page;
    bool open_replays = false;
    std::string maps_pick;
    std::string viewer_pick;
    // --input: keys and clicks scripted frame by frame (input_script.hpp).
    std::string input_script;
    // Why the command line was refused, when parse_options returns 2.
    std::string problem;

    // Nobody waits at the screen: a hidden window, a run for a screenshot,
    // or a measured one. Such a run never stops on a message box.
    [[nodiscard]] bool unattended() const { return hidden || quit_after > 0 || perf_frames > 0; }
};

// Reads the command line into `options`; an exit code when the client should
// stop at once, for --help or a mistake, which `options.problem` then says.
std::optional<int> parse_options(int argc, char** argv, Options& options);
// Whether the command line asks for an unattended run, read on its own so it
// is known even when parse_options stopped at a mistake before those flags.
bool unattended_run(int argc, char** argv);

}  // namespace keyumi::client
