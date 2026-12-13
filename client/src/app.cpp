// The client's session: starting up, the frame loop, and the mode the menu has chosen.

#include "app.hpp"

#include <csignal>

#include "campaign_screen.hpp"
#include "crash.hpp"
#include "ghost.hpp"
#include "join.hpp"
#include "paths.hpp"
#include "playback.hpp"
#include "renderer.hpp"
#include "rlgl.h"
#include "scenes.hpp"
#include "tuning.hpp"
#include "ui.hpp"

namespace keyumi::client {

namespace {

// For --crash-test stack: calls itself until the stack runs out, each call
// keeping a page of it, and adding after the call so none can be a jump.
volatile int crash_depth = 1 << 30;
int overflow_stack(int depth) {
    volatile char page[4096];
    page[static_cast<std::size_t>(depth) % sizeof(page)] = static_cast<char>(depth);
    if (depth < crash_depth) return overflow_stack(depth + 1) + page[0];
    return page[0];
}

// The first problem of a file's, or its path when it had none.
std::string first(const std::vector<std::string>& problems, const std::string& path) {
    return problems.empty() ? path : problems.front();
}

}  // namespace

App::App(Options given)
    : options(std::move(given)),
      services(Assets::resolve_root(options.assets_path)),
      playback(std::make_unique<Playback>()),
      join(std::make_unique<JoinScreen>()),
      mission_result(std::make_unique<MissionResult>()),
      tuner(std::make_unique<Tuner>()) {}

// Here, where everything the session holds by pointer is known.
App::~App() = default;

int App::run() {
    // Held from here on but while a frame waits on the display; see online_lock.
    frame_holds.lock();
    if (const int failed = start(); failed != 0) {
        stop_network();
        return failed;
    }
    while (!WindowShouldClose() && !quit) frame();
    stop_network();
    if (showing() == SceneKind::Match) {
        const std::string saved = save_recording(match);
        if (!saved.empty()) std::puts(saved.c_str());
    }
    report_perf();

    // Unattended runs, for screenshots and tests, leave the settings alone.
    if (options.quit_after == 0 && settings_writable) {
        capture_settings();
        save_settings_now();
    }
    // The scenes go before what they draw with.
    scenes.reset(nullptr);
    scenes.collect();
    services.audio.shutdown();
    set_pixel_font(nullptr);
    services.assets.unload_all();
    services.audio.close();
    release_scene();
    CloseWindow();
    return 0;
}

void App::report_perf() const {
    if (perf_times.empty()) return;
    std::vector<double> sorted = perf_times;
    std::sort(sorted.begin(), sorted.end());
    const auto at = [&](double fraction) {
        return sorted[std::min(sorted.size() - 1, static_cast<std::size_t>(fraction * static_cast<double>(sorted.size())))];
    };
    double total = 0.0;
    for (const double time : perf_times) total += time;
    double sim = 0.0;
    for (const double time : perf_sim) sim += time;
    const double mean = total / static_cast<double>(perf_times.size());
    std::printf("perf: %zu frames, mean %.2f ms (%.0f fps), median %.2f, 95th %.2f, 99th %.2f, worst %.2f ms; "
                "simulation %.2f ms a frame\n",
                perf_times.size(), mean, 1000.0 / mean, at(0.5), at(0.95), at(0.99), sorted.back(),
                sim / static_cast<double>(perf_sim.size()));
}

// Everything before the first frame: the player's files, the menu and its
// mode, the window and what it draws with, and the scenes to open on.
int App::start() {
    // A crash or a fatal error leaves crash.log beside the settings.
    install_crash_log(std::filesystem::path(options.settings_path).has_parent_path()
                          ? std::filesystem::path(options.settings_path).parent_path().string()
                          : std::string("."));
    if (options.crash_test && options.crash_stack) overflow_stack(0);
    if (options.crash_test) std::raise(SIGSEGV);
    if (std::string bad; !input_script.parse(options.input_script, bad)) {
        report_fatal("--input does not read at '" + bad + "'.", interactive());
        return 1;
    }
    if (!load_player_files()) return 1;
    find_menu_modes();
    if (!open_window()) return 1;
    load_art();
    if (!open_first_scenes()) return 1;
    // The first scene fades in from black, as every later change of scene does.
    shown_base = scenes.base();

    // Counted once, file by file, here; after this, saves and deletes keep it.
    replays_used = replay_usage(replays_directory());
    keep_replays_in_budget();
    apply_display_settings();
    // The settings as they start, which later changes are told from.
    capture_settings();
    settings_written = settings_text(services.settings);
    settings_seen = settings_written;
    return 0;
}

// The settings, the campaign and this player's progress through it, the run
// log, the replay or playlist asked for, and the bot ladder; false when one
// of them is a mistake to stop on.
bool App::load_player_files() {
    load_settings_file();
    load_campaign_progress();
    load_run_log();
    if (!open_replay_files()) return false;
    // The sandbox's tuning is the player's, kept beside the settings.
    tuner->save_to(tuning_path(options.settings_path));
    load_ladder(resolve_ladder_path(options.ladder_path), services.ladder, services.ladder_error);
    return true;
}

void App::load_settings_file() {
    Settings& settings = services.settings;
    std::vector<std::string> settings_problems;
    // A file that does not parse is the player's to fix, not ours to replace.
    settings_writable = load_settings(options.settings_path, settings, settings_problems);
    for (const std::string& problem : settings_problems) std::fprintf(stderr, "settings: %s\n", problem.c_str());
    if (!settings_writable) {
        notify("settings won't be saved until this is fixed: " + first(settings_problems, options.settings_path));
    }
    set_key_layouts(settings.mouse_keys, settings.arrow_keys);
    set_ui_preference(settings.ui_scale);
    if (options.name_flag) settings.name = *options.name_flag;
    player_name = settings.name;
    if (const char* user = std::getenv("USER"); player_name.empty() && user) player_name = user;
    if (const char* user = std::getenv("USERNAME"); player_name.empty() && user) player_name = user;
    if (player_name.empty()) player_name = "player";
    // A file that will not parse has its notice; lesser problems pass by.
    if (settings_writable && !settings_problems.empty()) {
        services.status.say("settings: " + settings_problems.front(), 8.0);
    }
}

// The campaign, and how far this player has got.
void App::load_campaign_progress() {
    std::vector<std::string> campaign_problems;
    load_campaign(data_path("config/campaign.toml"), campaign, campaign_problems);
    for (const std::string& problem : campaign_problems) std::fprintf(stderr, "campaign: %s\n", problem.c_str());
    progress_path = progress_path_beside(options.settings_path);
    std::vector<std::string> progress_problems;
    // Like the settings: broken progress is the player's to fix, and a run
    // for a screenshot keeps out of the real file.
    const bool progress_readable = load_progress(progress_path, progress, progress_problems);
    progress_writable =
        progress_readable && (options.quit_after == 0 || options.settings_path != default_settings_path());
    for (const std::string& problem : progress_problems) std::fprintf(stderr, "campaign progress: %s\n", problem.c_str());
    if (!progress_readable) {
        notify("campaign progress won't be saved until this is fixed: " + first(progress_problems, progress_path));
    }
}

// The run log: every run against the clock, the bots' beside. A run for a
// screenshot keeps out of the real file, as with progress.
void App::load_run_log() {
    RunLog& run_log = services.run_log;
    const bool run_log_writable = options.quit_after == 0 || options.settings_path != default_settings_path();
    const std::string run_log_path = run_log_writable ? run_log_path_beside(options.settings_path) : std::string();
    std::vector<std::string> run_log_problems;
    // A log that ends in a run cut short as it was written has that run moved
    // aside and goes on; one that will not parse otherwise is the player's
    // to fix: left alone, and no runs are added to it until it is.
    const bool run_log_readable =
        run_log.load(run_log_path_beside(options.settings_path), run_log_problems, run_log_writable);
    if (!run_log_readable && run_log_writable) {
        notify("runs won't be logged until this is fixed: " +
               first(run_log_problems, run_log_path_beside(options.settings_path)));
    }
    if (!run_log.set_aside().empty()) {
        notify("the last run in the log was cut short as it was written; it is kept in " + run_log.set_aside() +
               ", and the log goes on");
    }
    run_log.load_bots(data_path("bots/hiscores.toml"), run_log_problems);
    // Runs go to the boards through a score service: this machine's log for
    // now, an online board later beside it.
    services.scores.emplace(run_log, run_log_readable ? run_log_path : std::string());
    for (const std::string& problem : run_log_problems) std::fprintf(stderr, "runs: %s\n", problem.c_str());
}

// The replay or playlist asked for, and the art; false when one asked for
// will not open.
bool App::open_replay_files() {
    if (!options.playlist_path.empty()) {
        std::string error;
        if (!playback->open_playlist(options.playlist_path, error)) {
            report_fatal("Could not play the playlist " + options.playlist_path + ": " + error, interactive());
            return false;
        }
    } else if (!options.replay_path.empty()) {
        std::string error;
        if (!playback->open(options.replay_path, error)) {
            report_fatal("Could not play the replay " + options.replay_path + ": " + error, interactive());
            return false;
        }
        if (options.replay_tick >= 0 || options.replay_round > 1) {
            const int round = options.replay_round - 1;
            const int tick = std::max(options.replay_tick, 0);
            if (options.replay_play) {
                playback->play_from(round, tick);
            } else {
                playback->pause_at(round, tick);
            }
        }
    }

    // Art asked for by --assets that is not there is a mistake to stop on;
    // none found at all still plays, in plain shapes, and says so.
    if (services.assets.root().empty() && !options.assets_path.empty()) {
        report_fatal("There is no art folder at " + options.assets_path + " (from --assets).", interactive());
        return false;
    }
    if (services.assets.root().empty()) {
        notify("the art folder was not found beside the game, so everything is drawn in plain shapes: " +
               data_path("assets"));
    }
    return true;
}

// The menu's modes, the campaign first among them, and the one to start on:
// what --mode asks for, else the mode played last, else the plain duel.
void App::find_menu_modes() {
    menu.modes = find_modes();
    // The campaign is a mode like the rest, first in the list.
    if (!campaign.missions.empty()) {
        ModeChoice quest;
        quest.title = "Campaign";
        quest.stem = "campaign";
        quest.campaign = true;
        menu.modes.insert(menu.modes.begin() + (menu.modes.empty() ? 0 : 1), quest);
    }
    if (!options.mode_request.empty()) {
        bool found = false;
        for (std::size_t index = 0; index < menu.modes.size(); ++index) {
            if (menu.modes[index].stem == options.mode_request || menu.modes[index].path == options.mode_request) {
                menu.mode = static_cast<int>(index);
                found = true;
            }
        }
        if (!found) {
            // A path outside config/modes is still a ruleset worth playing.
            ModeChoice custom = describe_mode(options.mode_request);
            menu.modes.push_back(custom);
            menu.mode = static_cast<int>(menu.modes.size()) - 1;
        }
    } else {
        // The mode played last, or the plain duel, the default game.
        for (std::size_t index = 0; index < menu.modes.size(); ++index) {
            if (menu.modes[index].stem == "duel") menu.mode = static_cast<int>(index);
        }
        for (std::size_t index = 0; index < menu.modes.size(); ++index) {
            if (menu.modes[index].listed && menu.modes[index].stem == services.settings.last_mode) {
                menu.mode = static_cast<int>(index);
            }
        }
    }
    menu.arenas = find_arenas(data_path("config/maps"));
    rebuild_boards();
    // The menu remembers each mode's choices, but the first mode of a run
    // started from the command line plays what the flags ask for.
    setup_for_mode(options.mode_request.empty() && !options.skip_menu);
    // --best-of says how long the match is, over the mode's own goal.
    if (options.best_of_given) menu.setup.goal = options.best_of / 2 + 1;
    // A clean load needs no news; a problem does, over any lesser news but
    // the settings' own.
    const std::string loaded = load_mode();
    if (loaded.rfind("loaded ", 0) != 0 && services.status.shown().empty()) services.status.say(loaded, 3.0);
    if (!services.ladder.tiers.empty()) check_ladder(services.ladder, config);
}

// The window, at the display's own resolution; false when there is none.
bool App::open_window() {
    const int width = options.width_flag.value_or(services.settings.width);
    const int height = options.height_flag.value_or(services.settings.height);
    // The window has to exist before textures load or gamepad availability
    // can be queried, so everything that needs it comes after InitWindow.
    // It draws at the display's own resolution: on a Retina screen raylib's
    // coordinates stay in points, two pixels to each, and the scene and the
    // screenshots are made at the pixels.
    SetConfigFlags(FLAG_MSAA_4X_HINT | FLAG_WINDOW_HIGHDPI | (options.perf_frames > 0 ? 0u : FLAG_VSYNC_HINT) |
                   FLAG_WINDOW_RESIZABLE | (options.hidden ? FLAG_WINDOW_HIDDEN | FLAG_WINDOW_UNFOCUSED : 0u));
    InitWindow(width, height, "Keyumi");
    // A hidden window has no display to pace it, so it keeps time itself.
    if (options.hidden && options.perf_frames == 0) SetTargetFPS(60);
    if (!IsWindowReady()) {
        report_fatal("Could not open a window: is a display available, and do its graphics drivers support OpenGL 3.3?",
                     interactive());
        return false;
    }
    // Escape backs out of a match to the menu, so it is handled by hand.
    SetExitKey(KEY_NULL);
    return true;
}

// What draws and sounds, which needs the window, and the showcase behind the menu.
void App::load_art() {
    Services& with = services;
    with.sprites.load(with.assets);
    with.themes.load(with.assets);
    with.logo = with.assets.texture("sprites/logo.png");
    set_pixel_font(with.assets.font("sprites/font.png"));
    with.vfx.load(with.assets, &with.sprites);
    if (!options.mute) {
        with.audio.init(with.assets);
        with.audio.set_volume(with.settings.volume);
        with.audio.set_levels(with.settings.music_volume, with.settings.effects_volume);
    }
    // A window size given on the command line is for this run, windowed.
    if (with.settings.fullscreen && !options.width_flag && !options.height_flag) ToggleBorderlessWindowed();

    // Behind the menu: the campaign's missions played by bots, starting from
    // the one this player is up to.
    std::vector<std::string> paths;
    const int count = static_cast<int>(campaign.missions.size());
    for (int offset = 0; offset < count; ++offset) {
        paths.push_back(campaign.missions[static_cast<std::size_t>((progress.cleared(campaign) + offset) % count)].path);
    }
    with.showcase.open(paths, options.seed);
}

// The scenes the session opens on: the menu at the bottom, with whatever the
// command line asked for over it, or that alone when it is the whole session.
bool App::open_first_scenes() {
    if (options.menu_page == "local" || options.menu_page == "play" || options.menu_page == "watch" ||
        options.menu_page == "campaign") {
        menu.page = MenuPage::Local;
    }
    if (options.menu_page == "online") menu.page = MenuPage::Online;
    if (options.menu_page == "tools") menu.page = MenuPage::Tools;
    choose_bots(options.mode_request.empty() && !options.skip_menu);
    rebuild_menu();

    match.rules.best_of = options.best_of;
    match.seed = options.seed;
    match.netsim_conditions = options.netsim;
    match.record = options.record;
    match.mode_name = menu.modes.empty() ? "match" : menu.modes[static_cast<std::size_t>(menu.mode)].stem;
    follow_mode();
    brains = options.show_brains;

    // Scenes that are the whole session: closing them ends it.
    if (!options.replay_path.empty() || !options.playlist_path.empty()) {
        scenes.push(make_replay_scene(*this, true));
        return true;
    }
    if (options.open_replays) {
        game_state_reset(match.backdrop, config, options.seed);
        scenes.push(make_replays_scene(*this));
        return true;
    }
    if (options.open_maps) {
        scenes.push(make_maps_scene(*this, options.maps_pick));
        return true;
    }
    if (options.open_viewer) {
        scenes.push(make_viewer_scene(*this, options.viewer_pick));
        return true;
    }

    // A backdrop for the menu: an empty arena.
    game_state_reset(match.backdrop, config, options.seed);
    scenes.push(make_menu_scene(*this));
    if (options.host_port || options.join_address) {
        go_online(options.host_port.has_value(), options.join_address.value_or(""),
                  options.host_port.value_or(kDefaultPort));
    } else if (!options.mission_request.empty()) {
        // Straight into a mission, in the campaign, whether or not it is
        // unlocked: seat 1 as --p1 says, the rest bot allies.
        int found = -1;
        for (int index = 0; index < static_cast<int>(campaign.missions.size()); ++index) {
            if (campaign.missions[static_cast<std::size_t>(index)].stem == options.mission_request) found = index;
        }
        if (found < 0 || !select_campaign(false)) {
            report_fatal("There is no mission named " + options.mission_request + " in the campaign.", interactive());
            return false;
        }
        menu.mission = found;
        refresh_after(Change::Startup);
        SeatSpecs specs;
        specs.fill("bot:0.85");
        specs[0] = options.cli_specs[0];
        for (std::size_t seat = 1; options.skip_menu && seat < specs.size(); ++seat) {
            if (!options.cli_specs[seat].empty() && options.cli_specs[seat] != "human") specs[seat] = options.cli_specs[seat];
        }
        start_match(match, specs, services.ladder, config, services.vfx);
        count_attempt();
        scenes.push(make_match_scene(*this));
    } else if (options.skip_menu) {
        // Seats the flags leave out are bots, except that a lone --p1 keeps
        // the old two-human default for seat 2.
        for (std::size_t seat = 2; seat < options.cli_specs.size(); ++seat) {
            if (options.cli_specs[seat].empty()) options.cli_specs[seat] = "bot";
        }
        start_match(match, options.cli_specs, services.ladder, config, services.vfx);
        // --menu pause opens it with its pause menu up, for screenshots of the menu.
        scenes.push(make_match_scene(*this, options.menu_page == "pause"));
    } else if (options.menu_page == "hiscores" || options.menu_page.rfind("board:", 0) == 0) {
        // board:KEY opens on that board's page.
        const bool page = options.menu_page.rfind("board:", 0) == 0;
        scenes.push(make_hiscores_scene(*this, page ? options.menu_page.substr(6) : "", page));
    } else if (options.menu_page == "join") {
        scenes.push(make_join_scene(*this, false));
    } else if (options.menu_page == "campaign" && select_campaign(true)) {
        refresh_after(Change::Startup);
    } else if (options.menu_page == "help") {
        scenes.push(make_help_panel(*this));
    } else if (options.menu_page == "settings" || options.menu_page == "controls") {
        scenes.push(make_settings_panel(*this));
        if (options.menu_page == "controls") scenes.push(make_controls_panel(*this));
    }
    return true;
}

void App::frame() {
    if (!input_script.empty()) input_script.play(frames_run);
    ++frames_run;
    begin_frame();
    keep_pace();
    if (scenes.empty()) {
        quit = true;
        return;
    }
    if (showing() == SceneKind::Match || showing() == SceneKind::Replay) {
        if (IsKeyPressed(KEY_F1)) debug = !debug;
        if (IsKeyPressed(KEY_F3)) brains = !brains;
    }
    // A frame that opens or closes a scene draws nothing: input is read when
    // a frame ends, so the next scene would see the same key pressed. The
    // session ends when its last scene closes.
    if (scenes.update()) {
        scenes.collect();
        if (scenes.empty()) quit = true;
        skip_frame();
        return;
    }
    BeginDrawing();
    scenes.draw();
    finish_frame();
    scenes.collect();
}

SceneKind App::showing() const {
    const Scene* base = scenes.base();
    return base != nullptr ? base->kind() : SceneKind::Menu;
}

void App::reset_to_menu() { scenes.reset(make_menu_scene(*this)); }

// A problem with the player's files: on stderr, and on the title page until
// it is dismissed, once however often it happens.
void App::notify(const std::string& notice) {
    std::fprintf(stderr, "%s\n", notice.c_str());
    // On one line, though a parser's message may run onto another.
    std::string line = notice;
    std::replace(line.begin(), line.end(), '\n', ' ');
    if (std::find(notices.begin(), notices.end(), line) == notices.end()) notices.push_back(line);
}

// What the settings keep that lives elsewhere while the game runs: the
// volume, fullscreen, the interface size, and the window's size.
void App::capture_settings() {
    Settings& settings = services.settings;
    if (services.audio.ready()) settings.volume = services.audio.volume();
    settings.fullscreen = IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE);
    settings.ui_scale = ui_preference();
    if (!settings.fullscreen && !options.width_flag && !options.height_flag) {
        settings.width = GetScreenWidth();
        settings.height = GetScreenHeight();
    }
}

void App::save_settings_now() {
    // Written or not, these are the settings the file was asked to hold, so
    // a disk that refuses them is not asked again until they change.
    settings_written = settings_text(services.settings);
    std::string error;
    if (!save_settings(options.settings_path, services.settings, error)) notify("settings not saved: " + error);
}

// Settings are written soon after they change, once they have stood still
// for a second (a held volume key or a window dragged to size is one
// change), and at once when the settings panel closes, so a crash loses no
// rebinding. Unattended runs leave them alone, as they do on exit.
void App::keep_settings_saved() {
    if (options.quit_after != 0 || !settings_writable) return;
    const bool panel = scenes.find(SceneKind::Settings) != nullptr;
    const bool closed = settings_panel_was_open && !panel;
    settings_panel_was_open = panel;
    settings_check -= static_cast<double>(services.frame_seconds);
    if (settings_check > 0.0 && !closed) return;
    settings_check = 0.25;
    capture_settings();
    const std::string text = settings_text(services.settings);
    if (text != settings_seen) {
        settings_seen = text;
        settings_changed_at = GetTime();
    }
    if (text != settings_written && (closed || GetTime() - settings_changed_at >= 1.0)) save_settings_now();
}

void App::save_campaign_progress() {
    std::string error;
    if (progress_writable && !save_progress(progress_path, progress, error)) {
        notify("campaign progress not saved: " + error);
    }
}

std::uintmax_t App::replay_budget_bytes() {
    return static_cast<std::uintmax_t>(services.settings.replay_budget_mb) * 1024 * 1024;
}

bool App::in_campaign() {
    return !menu.modes.empty() && menu.modes[static_cast<std::size_t>(menu.mode)].campaign;
}

std::string App::mode_path() {
    if (in_campaign()) return campaign.missions[static_cast<std::size_t>(menu.mission)].path;
    return menu.modes[static_cast<std::size_t>(menu.mode)].path;
}

std::string App::mode_stem() {
    return menu.modes[static_cast<std::size_t>(menu.mode)].stem;
}

// The missions open to play: the first, and each after one cleared.
bool App::mission_open(int index) {
    return index >= 0 && index < static_cast<int>(campaign.missions.size()) && progress.unlocked(campaign, index);
}

// A mode starts as it was last left, or on its own map and seat count.
void App::setup_for_mode(bool recall) {
    menu.setup = MatchSetup{};
    const auto remembered = services.settings.modes.find(mode_stem());
    const bool recalled = recall && remembered != services.settings.modes.end();
    if (in_campaign()) {
        // The mission left on, or the first not yet cleared.
        menu.mission = std::min(progress.cleared(campaign), static_cast<int>(campaign.missions.size()) - 1);
        for (int index = 0; recalled && index < static_cast<int>(campaign.missions.size()); ++index) {
            if (campaign.missions[static_cast<std::size_t>(index)].stem == remembered->second.mission &&
                mission_open(index)) {
                menu.mission = index;
            }
        }
    }
    const std::string named = recalled && !remembered->second.arena.empty() ? remembered->second.arena
                                                                             : named_map_of(mode_path());
    for (std::size_t index = 0; index < menu.arenas.size(); ++index) {
        if (menu.arenas[index].stem == named) menu.setup.arena = static_cast<int>(index);
    }
    if (!recalled) return;
    const ModeMemory& memory = remembered->second;
    menu.setup.players = std::clamp(memory.players, 0, kMaxPlayers);
    menu.setup.goal = std::max(memory.goal, 0);
    for (int variant = 0; variant < static_cast<int>(Variant::Count); ++variant) {
        if (memory.variant == variant_title(static_cast<Variant>(variant))) menu.setup.variant = static_cast<Variant>(variant);
    }
}

// Writes the menu's choices for this mode down, to start from next time.
void App::remember() {
    if (menu.modes.empty()) return;
    ModeMemory& memory = services.settings.modes[mode_stem()];
    const int arena = menu.setup.arena;
    memory.arena = arena >= 0 && arena < static_cast<int>(menu.arenas.size())
                       ? menu.arenas[static_cast<std::size_t>(arena)].stem
                       : "";
    memory.players = menu.setup.players;
    memory.goal = menu.setup.goal;
    memory.variant = variant_title(menu.setup.variant);
    memory.bots = chosen_bot_spec(menu);
    memory.mission = in_campaign() ? campaign.missions[static_cast<std::size_t>(menu.mission)].stem : "";
    if (menu.modes[static_cast<std::size_t>(menu.mode)].listed) services.settings.last_mode = mode_stem();
}

// The menu's mode, with the arena, seats, and variant chosen over it.
std::string App::load_mode() {
    campaign_mission = in_campaign() ? menu.mission : -1;
    std::string loaded = load_ruleset(mode_path(), config);
    menu.mode_seats = config.player_count;
    menu.party_seats = party_adjustable(config) ? config.party_size() : 0;
    // Seats enough for everyone here, where the mode lets the count change.
    if (menu.party_seats > 0 && menu.setup.players > 0) menu.setup.players = std::max(menu.setup.players, menu.humans);
    if (players_adjustable(config) && menu.humans > config.player_count) {
        menu.setup.players = std::max(menu.setup.players, menu.humans);
    }
    std::string problem = apply_setup(config, menu.setup, menu.arenas);
    if (problem.empty() && mode_stem() == "sandbox") {
        problem = Tuner::apply_file(tuning_source(options.settings_path), config);
    }
    return problem.empty() ? loaded : problem;
}

// The bots the rules can be played with, landing on the one the mode was
// left with when recalling, else the one chosen now, else the default.
void App::choose_bots(bool recall) {
    std::string wanted = menu.bots.empty() ? std::string() : chosen_bot_spec(menu);
    if (recall) {
        const auto remembered = services.settings.modes.find(mode_stem());
        wanted = remembered != services.settings.modes.end() ? remembered->second.bots : std::string();
    }
    menu.bots = bot_choices(services.ladder, config.pvm(), is_trial(config));
    menu.bot = default_bot(menu.bots, services.ladder, config.pvm());
    for (int index = 0; index < static_cast<int>(menu.bots.size()); ++index) {
        const BotChoice& bot = menu.bots[static_cast<std::size_t>(index)];
        if (bot.enabled && !wanted.empty() && bot.spec == wanted) menu.bot = index;
    }
}

// A campaign ally: the best trained partner there is, else the scripted bot.
std::string App::campaign_ally() {
    std::string ally = "bot:0.90";
    for (const LadderTier& tier : services.ladder.tiers) {
        if (!tier.monsters_path.empty() && tier.playable) ally = "ladder:" + tier.name;
    }
    return ally;
}

void App::rebuild_menu() {
    choose_bots(false);
    if (in_campaign()) {
        const Mission& mission = campaign.missions[static_cast<std::size_t>(menu.mission)];
        menu.mission_title = "Mission " + std::to_string(menu.mission + 1) + ": " + mission.title;
    }
    build_menu(menu, services.ladder_error, config);
}

// Works out again what follows from a change to the menu's choices, each
// step in its place in one order (refresh.hpp).
void App::refresh_after(Change change) {
    for (const Step step : kRefreshOrder) {
        if (!refresh_runs(change, step)) continue;
        switch (step) {
            case Step::RecallSetup: setup_for_mode(true); break;
            case Step::LoadRules: {
                const std::string news = load_mode();
                const bool clean = news.rfind("loaded ", 0) == 0;
                const RulesNews shown = refresh_news(change);
                if (shown == RulesNews::Always || (shown == RulesNews::Problems && !clean)) {
                    services.status.say(news, shown == RulesNews::Always ? 4.0 : 3.0);
                }
                break;
            }
            case Step::CheckLadder: check_ladder(services.ladder, config); break;
            case Step::FollowMode: follow_mode(); break;
            case Step::ChooseBots: choose_bots(refresh_recalls_bots(change)); break;
            case Step::Remember: remember(); break;
            case Step::RebuildBoards: rebuild_boards(); break;
            case Step::RebuildMenu: rebuild_menu(); break;
            case Step::ResetBackdrop:
                // Behind the menu; a match in front of it keeps its own state
                // and effects, and starts afresh when it restarts.
                if (showing() == SceneKind::Match) break;
                match.session.reset();
                match.netsim.reset();
                game_state_reset(match.backdrop, config, options.seed);
                services.vfx.clear();
                break;
        }
    }
}

// The file the rules in play came from: the mission's in the campaign.
std::string App::rules_path() {
    if (campaign_mission >= 0) return campaign.missions[static_cast<std::size_t>(campaign_mission)].path;
    return mode_path();
}

// Makes the campaign the menu's mode, as it was left when `recall`;
// false when there is no campaign.
bool App::select_campaign(bool recall) {
    for (std::size_t index = 0; index < menu.modes.size(); ++index) {
        if (!menu.modes[index].campaign) continue;
        menu.mode = static_cast<int>(index);
        setup_for_mode(recall);
        return true;
    }
    return false;
}

// The match follows the mode: a mission's rival, and the name replays go under.
void App::follow_mode() {
    const bool mission = campaign_mission >= 0;
    match.rival = mission ? campaign.missions[static_cast<std::size_t>(campaign_mission)].rival : std::string();
    match.mode_name = mission ? campaign.missions[static_cast<std::size_t>(campaign_mission)].stem
                              : (menu.modes.empty() ? std::string("match") : mode_stem());
    // The sandbox's rules change as it plays, which a replay cannot hold.
    match.record = options.record && match.mode_name != "sandbox";
}

// The look of the level on screen: the map's theme, from the file the
// rules came from. A guest online and a replay have no file to ask.
const Theme* App::theme_now() {
    const SceneKind shown = showing();
    if (shown == SceneKind::Replay || shown == SceneKind::Replays || (online && !online->hosting())) {
        return services.themes.find("");
    }
    const int arena = menu.setup.arena;
    if (campaign_mission < 0 && (setup_applies(config) || is_trial(config)) && arena >= 0 &&
        arena < static_cast<int>(menu.arenas.size())) {
        return services.themes.find(menu.arenas[static_cast<std::size_t>(arena)].theme);
    }
    return services.themes.for_rules(rules_path());
}

// The menu's background: the showcase when there is one, otherwise the
// mode's empty arena.
void App::draw_menu_backdrop(const RenderContext& fallback) {
    const Showcase& showcase = services.showcase;
    if (!showcase.ready()) {
        const View plain = View::fit(config, GetScreenWidth(), GetScreenHeight(), 60.0f * ui_scale());
        draw_scene(match.state(), config, plain, fallback, false);
        return;
    }
    const GameConfig& shown = showcase.config();
    const View show_view = View::fit(shown, GetScreenWidth(), GetScreenHeight(), 60.0f * ui_scale());
    RenderContext context = fallback;
    context.theme = services.themes.for_rules(showcase.path());
    // The mission the showcase plays has rivals of its own, whatever the menu's mode.
    const Presentation presented = showcase_presentation();
    context.presentation = &presented;
    const GameState drawn = between_ticks(showcase.previous(), showcase.state(), showcase.alpha());
    draw_scene(drawn, shown, show_view, context, false);
}

Presentation App::showcase_presentation() const {
    return services.showcase.ready() ? Presentation::of(services.showcase.config(), default_looks(), session_presentation())
                                     : session_presentation();
}

void App::update_showcase() {
    const Presentation presented = showcase_presentation();
    const PresentationScope scope(&presented);
    services.showcase.update(services.frame_seconds, &services.vfx);
}

void App::draw_menu_screen(bool rows) {
    const RenderContext context{&services.sprites, &services.vfx, {}, theme_now()};
    draw_menu_backdrop(context);
    if (!rows) return;
    begin_ui();
    draw_menu(menu, services.status.shown(), match.backdrop, config, services.logo, theme_now());
    end_ui();
}

// Ends the frame, and for unattended runs captures it and stops after
// the requested number of frames.
void App::finish_frame() {
    if (options.perf_frames > 0) {
        const double now = GetTime();
        if (perf_last > 0.0) {
            perf_times.push_back((now - perf_last) * 1000.0);
            perf_sim.push_back(static_cast<double>(simulation_ms));
        }
        perf_last = now;
        if (static_cast<int>(perf_times.size()) >= options.perf_frames) quit = true;
    }
    if (fade > 0.0f) {
        DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(),
                      Color{0, 0, 0, static_cast<unsigned char>(255.0f * std::min(fade, 1.0f))});
    }
    ++frames_drawn;
    const bool last = options.quit_after > 0 && frames_drawn >= options.quit_after;
    if (last && !options.screenshot_path.empty()) {
        // The screenshot reads the framebuffer, and draws still queued in
        // the batch have not reached it yet: everything after the last
        // scissor change, which is the whole HUD. It is read at the
        // display's own size, which raylib's TakeScreenshot gets wrong on
        // a Retina screen.
        rlDrawRenderBatchActive();
        const int width = GetRenderWidth();
        const int height = GetRenderHeight();
        unsigned char* pixels = rlReadScreenPixels(width, height);
        if (pixels != nullptr) {
            const Image image{pixels, width, height, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
            if (!ExportImage(image, options.screenshot_path.c_str())) {
                std::fprintf(stderr, "can't write the screenshot %s\n", options.screenshot_path.c_str());
            }
            MemFree(pixels);
        }
    }
    // The network's thread has the lobby and the match while the frame waits
    // on the display, which is most of the frame when the window is hidden.
    if (frame_holds.owns_lock()) frame_holds.unlock();
    EndDrawing();
    frame_holds.lock();
    if (last) quit = true;
}

void App::start_network() {
    if (!network.joinable()) network = std::thread([this] { pump_network(); });
}

void App::stop_network() {
    if (!network.joinable()) return;
    network_stop = true;
    if (frame_holds.owns_lock()) frame_holds.unlock();
    network.join();
}

// Reads and answers the network every few milliseconds, whenever the frame
// lets go of it: a round trip's echo goes back within milliseconds rather
// than within a frame, which on a hidden window is the better part of fifty.
void App::pump_network() {
    protect_thread_stack();
    while (!network_stop) {
        bool online_now = false;
        {
            const std::lock_guard<std::mutex> hold(online_lock);
            online_now = online != nullptr;
            if (online_now && !network_stop) online->update(GetTime() * 1000.0);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(online_now ? 4 : 50));
    }
}

// For a frame that changes scene without drawing: input is read when a
// frame ends, so without this the next scene sees the same key pressed.
void App::skip_frame() {
    PollInputEvents();
}

// What every frame does before its scene: fades, cues, art reloads, keys
// that work everywhere, and following the lobby.
void App::begin_frame() {
    services.frame_seconds = GetFrameTime();
    if (scenes.base() != shown_base) {
        shown_base = scenes.base();
        fade = 0.8f;
    }
    fade = std::max(0.0f, fade - services.frame_seconds / 0.22f);
    services.nav = read_menu_input(GetTime());
    play_cues();
    follow_art_files();
    // What draws outside a scene's own: the menu's mode and the match in
    // play, as the player set the palette and shapes.
    Presentation shown;
    shown.safe_colors = services.settings.safe_colors;
    shown.seat_marks = services.settings.seat_marks;
    set_session_presentation(Presentation::of(config, match.looks, shown));
    global_keys();
    follow_online();
    keep_awake.hold(online != nullptr);
    follow_replays_trim();
    keep_settings_saved();
    follow_notices();
    services.status.tick(static_cast<double>(services.frame_seconds));
    // The arena fits between the HUD's bands, as the last match frame drew them.
    view = View::fit(config, GetScreenWidth(), GetScreenHeight(), hud_bands(config, hud_run_clock, hud_footer, false));
}

// The music follows what is on screen, and the final blow, played slowly,
// sounds slow; the interface's sounds play wherever a menu, a panel, or the
// results take the keys.
void App::play_cues() {
    Audio& audio = services.audio;
    Audio::Frame heard;
    if (showing() == SceneKind::Match && match.running()) {
        heard = {&config, &match.now().game, &match.now(), match.local_seats(), final_blow > 0.0f && !final_flash_only};
    } else if (showing() == SceneKind::Replay) {
        heard = {&playback->config(), &playback->state(), nullptr, 0, false};
    }
    audio.tick(heard);
    if (scenes.top() == nullptr || !scenes.top()->menu_sounds()) return;
    const MenuInput& nav = services.nav;
    if (nav.confirm) {
        audio.cue(Audio::Cue::Confirm);
    } else if (nav.back) {
        audio.cue(Audio::Cue::Back);
    } else if (nav.up || nav.down || nav.left || nav.right) {
        audio.cue(Audio::Cue::Move);
    }
}

// Art saved while the client runs shows up within half a second. A copy
// handed to someone has no art being edited, so it only looks when F5 asks.
void App::follow_art_files() {
    art_poll -= static_cast<double>(services.frame_seconds);
    const bool forced = IsKeyPressed(KEY_F5);
    if (!forced && (art_poll > 0.0 || running_packaged())) return;
    art_poll = 0.5;
    Services& with = services;
    if (with.themes.refresh(with.assets)) with.status.say("themes reloaded", 2.0);
    // F5 loads the sprites again whatever changed; the poll, what did.
    bool reloaded = forced;
    if (forced) {
        with.assets.reload_changed();
        with.sprites.load(with.assets);
    } else {
        reloaded = with.sprites.refresh(with.assets);
    }
    if (!reloaded) return;
    with.vfx.load(with.assets, &with.sprites);
    const std::size_t problems = with.sprites.warnings().size();
    with.status.say("art reloaded" + (problems == 0 ? std::string()
                                                    : ", " + std::to_string(problems) + " problem" +
                                                          (problems == 1 ? "" : "s") + " (see the sprite viewer)"),
                    3.0);
}

// Keys that work everywhere: fullscreen, the volume, and reading the rules
// again. While a field has the keys, '-' and '=' are typed into it rather
// than turning the volume: both belong in names, and '-' in host names.
void App::global_keys() {
    Audio& audio = services.audio;
    if (IsKeyPressed(KEY_F11)) ToggleBorderlessWindowed();
    if (!keys_taken() && IsKeyPressed(KEY_MINUS)) audio.set_volume(audio.volume() - 0.1f);
    if (!keys_taken() && IsKeyPressed(KEY_EQUAL)) audio.set_volume(audio.volume() + 0.1f);
    if (!IsKeyPressed(KEY_F2)) return;
    // Everyone online plays the rules the lobby agreed on.
    if (online) {
        services.status.say("the rules can't change during an online match", 3.0);
        return;
    }
    reload_files();
}

// F2: the rules and the boards read again. Tuning numbers apply live, but a
// different lobby needs a fresh match to seat everyone.
void App::reload_files() {
    const int seats_before = config.active_players();
    const bool pvm_before = config.pvm();
    const std::uint64_t hash_before = config.hash();
    // A board is its rules' hash, and the files may have changed.
    refresh_after(Change::Files);
    if (showing() != SceneKind::Match) return;
    if (config.active_players() != seats_before || config.pvm() != pvm_before) {
        save_recording(match);
        start_match(match, match.specs, services.ladder, config, services.vfx);
    } else if (config.hash() != hash_before) {
        match.use_config(config);
        // A replay holds one ruleset, so what was played under the old
        // numbers is saved and later rounds go in a new file.
        const std::string saved = save_recording(match);
        if (!saved.empty()) services.status.add("   " + saved);
        if (match.record) match.recorder.begin(config);
    }
}

// A notice stays on the title page until it is dismissed.
void App::follow_notices() {
    const Scene* top = scenes.top();
    const bool title_page = top != nullptr && top->kind() == SceneKind::Menu && menu.page == MenuPage::Top;
    if (!notices.empty() && title_page &&
        (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressed(KEY_DELETE) || pad_pressed(GAMEPAD_BUTTON_RIGHT_FACE_UP))) {
        notices.erase(notices.begin());
    }
    menu.notice.clear();
    if (!notices.empty() && top != nullptr && !top->overlay()) {
        const std::string count = notices.size() > 1 ? "   (1 of " + std::to_string(notices.size()) + ")" : "";
        menu.notice = notices.front() + count + "   Backspace or Y to dismiss";
    }
}

// Whether something on screen takes keys as they are typed this frame: the
// name row on the Online page, the address panel, the address row of the LAN
// search, or a control waiting for the key to bind.
bool App::keys_taken() const { return scenes.top() != nullptr && scenes.top()->takes_keys(); }

// What the window's state asks of the frame loop: a match only this machine
// plays waits behind its menu when the player switches to another window;
// minimized, the loop idles at a few frames a second, since nothing is seen
// and the display may no longer hold it back (an online match keeps time
// through it, catching up a few ticks a frame); and a display that ignores
// vsync, running far past its refresh rate, is capped at that rate. Hidden
// runs keep their own pace, and --perf runs flat out.
void App::keep_pace() {
    if (options.hidden || options.perf_frames > 0) return;
    const bool focused = IsWindowFocused();
    if (was_focused && !focused && scenes.top() != nullptr) scenes.top()->focus_lost();
    was_focused = focused;
    if (IsWindowMinimized()) {
        if (frame_holds.owns_lock()) frame_holds.unlock();
        WaitTime(0.05);
        frame_holds.lock();
        pace_frames = 0;
        pace_time = 0.0;
        return;
    }
    if (pace_capped || !focused) return;
    ++pace_frames;
    pace_time += static_cast<double>(services.frame_seconds);
    if (pace_time < 2.0) return;
    const int refresh = GetMonitorRefreshRate(GetCurrentMonitor());
    if (refresh > 0 && static_cast<double>(pace_frames) / pace_time > refresh * 2.0 + 10.0) {
        SetTargetFPS(refresh);
        pace_capped = true;
    }
    pace_frames = 0;
    pace_time = 0.0;
}

}  // namespace keyumi::client
