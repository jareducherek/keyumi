// The client's session: the mode the menu has chosen, the match and the lobby
// it plays, and the stack of scenes it moves between, one frame at a time.
//
// Each frame does what every scene shares (begin_frame), then the scene on
// top updates and whatever shows draws (scene.hpp). The scenes are made in
// the files that have their code (scenes.hpp), and what they all share is
// handed to them (services.hpp). The session's methods are spread over files
// by concern: app.cpp the session and the chosen mode, app_menu.cpp the menu,
// app_panels.cpp the panels over a scene, app_online.cpp the lobby,
// app_runs.cpp runs against the clock, app_browse.cpp the browsing scenes,
// and app_match.cpp a match in play.

#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "campaign.hpp"
#include "input_script.hpp"
#include "keep_awake.hpp"
#include "keyumi/config.hpp"
#include "local_match.hpp"
#include "menu.hpp"
#include "options.hpp"
#include "refresh.hpp"
#include "scene.hpp"
#include "services.hpp"
#include "view.hpp"

namespace keyumi::client {

class JoinScreen;
class MissionResult;
class Playback;
class Tuner;
struct Ghost;
struct HudInfo;
struct Presentation;
struct RenderContext;
struct Theme;

// The rows that set a match up, which left and right step through.
enum class SetupRow { Arena, Players, Variant, Goal };

// The kill that ends a round or a match: played slowly and framed in local
// play, flashed online, where time is not ours to slow.
inline constexpr float kFinalBlowSeconds = 1.3f;

// A ruleset's hash, worked out again only when the ruleset changes: hashing
// reads every field, and the board a match goes on is asked for every frame.
// Comparing the bytes costs a tenth as much, and bytes that match are rules
// that hash the same.
class RulesHash {
public:
    std::uint64_t of(const GameConfig& config) {
        if (!known_ || std::memcmp(&seen_, &config, sizeof(GameConfig)) != 0) {
            std::memcpy(static_cast<void*>(&seen_), &config, sizeof(GameConfig));
            hash_ = config.hash();
            known_ = true;
        }
        return hash_;
    }

private:
    GameConfig seen_;
    std::uint64_t hash_ = 0;
    bool known_ = false;
};

struct App {
    explicit App(Options given);
    ~App();
    App(const App&) = delete;
    App& operator=(const App&) = delete;
    int run();

    Options options;
    Services services;

    // ---- The player's files, and the campaign -------------------------------
    bool settings_writable = false;
    // The settings as last written and as last looked at, and when they last
    // changed: they are written once they have stood still for a moment.
    std::string settings_written;
    std::string settings_seen;
    double settings_changed_at = 0.0;
    double settings_check = 0.0;
    bool settings_panel_was_open = false;
    // Problems with the player's files that lose something, shown on the
    // title page until dismissed: a game opened from the Finder or Explorer
    // has no terminal to print them in.
    std::vector<std::string> notices;
    std::string player_name;
    Campaign campaign;
    std::string progress_path;
    CampaignProgress progress;
    // Broken progress is the player's to fix, and a run for a screenshot
    // keeps out of the real file.
    bool progress_writable = false;

    // ---- The menu and the rules it has chosen -------------------------------
    // The mission being played, or chosen in the menu, or -1 outside the campaign.
    int campaign_mission = -1;
    Menu menu;
    GameConfig config;

    // ---- The scenes ----------------------------------------------------------
    SceneStack scenes;
    LocalMatch match;
    std::unique_ptr<Playback> playback;
    // Who joined at this machine, kept from one visit to the join screen to
    // the next, and what local matches start with.
    std::unique_ptr<JoinScreen> join;
    // After a trial, how its time compares with the best, and what a
    // mission's end offers.
    std::string trial_note;
    std::unique_ptr<MissionResult> mission_result;
    // What the replays folder holds, counted once at startup and then kept up
    // to date as replays are saved and deleted, and a trim back within the
    // budget, running on a thread of its own, when a save takes it over.
    ReplayUsage replays_used;
    std::future<ReplayUsage> replays_trim;
    std::unique_ptr<Ghost> ghost;
    RulesHash rules_hash;
    // The address typed last, into the address panel or the LAN search.
    std::string typed_address;

    // ---- Online --------------------------------------------------------------
    std::unique_ptr<Online> online;
    // Online, the network is also read and answered on a thread of its own
    // every few milliseconds, while the frame waits on the display: a frame
    // held back by a hidden, covered, or minimized window, or just a slow one,
    // would otherwise hold back everyone's inputs and keepalives with it. The
    // frame holds `online_lock` the whole time it runs and lets it go only
    // while it waits, so the two never touch the lobby or the match at once.
    std::mutex online_lock;
    std::unique_lock<std::mutex> frame_holds{online_lock, std::defer_lock};
    std::thread network;
    std::atomic<bool> network_stop{false};
    KeepAwake keep_awake;
    void start_network();
    void stop_network();
    void pump_network();
    // The online match this client has set up to play, and how the last
    // one ended, which the host tells everyone when it returns to the lobby.
    std::uint32_t online_match = 0;
    std::string last_result;
    std::uint64_t backdrop_hash = 0;
    RulesHash next_rules_hash;
    // What Try again opens after a failure: a lobby to host on a port, or an address.
    bool retry_hosting = false;
    std::string retry_address;
    std::uint16_t retry_port = kDefaultPort;
    // When an online match's results first showed, for --autostart's rematch.
    double results_at = -1.0;

    // ---- A match in play -----------------------------------------------------
    double accumulator = 0.0;
    bool paused = false;
    bool debug = false;
    bool brains = false;
    float final_blow = 0.0f;
    bool final_flash_only = false;
    Vec2 final_center;
    float simulation_ms = 0.0f;
    std::vector<FxEvent> frame_fx;
    // The buttons each human seat has pressed since a tick last took its
    // input, so a tap between ticks is not lost.
    std::uint8_t latched_buttons[kMaxPlayers] = {};
    // What the last match frame's HUD showed that takes room from the arena:
    // a run's clock, and a status line over the key hints.
    bool hud_run_clock = false;
    bool hud_footer = false;
    // The split last shown on the clock, and when.
    std::size_t splits_seen = 0;
    std::string split_text;
    bool split_ahead = true;
    double split_at = -10.0;
    // The sandbox's sliders over the rules.
    std::unique_ptr<Tuner> tuner;

    // ---- Frames ----------------------------------------------------------------
    bool quit = false;
    int frames_drawn = 0;
    // A short fade in after each change of the scene that fills the screen.
    const Scene* shown_base = nullptr;
    float fade = 1.0f;
    double art_poll = 0.0;
    // Keeping pace with the display: whether the window had the focus last
    // frame (false until it first has it, so a window opened behind another
    // does not start paused), and the frame rate it is measured at, to catch
    // a display that ignores vsync.
    bool was_focused = false;
    bool pace_capped = false;
    int pace_frames = 0;
    double pace_time = 0.0;
    // --perf: each frame's time, start to finish, and the share of it the
    // simulation took.
    std::vector<double> perf_times;
    std::vector<double> perf_sim;
    double perf_last = 0.0;
    // This frame's view of the arena.
    View view;
    // --input's script, and the frames run so far, drawn or not, that it counts.
    InputScript input_script;
    int frames_run = 0;

    // app.cpp
    int start();
    bool load_player_files();
    void load_settings_file();
    void load_campaign_progress();
    void load_run_log();
    bool open_replay_files();
    void find_menu_modes();
    bool open_window();
    void load_art();
    bool open_first_scenes();
    void report_perf() const;
    void frame();
    void begin_frame();
    void play_cues();
    void follow_art_files();
    void global_keys();
    void reload_files();
    void follow_notices();
    [[nodiscard]] bool keys_taken() const;
    [[nodiscard]] bool interactive() const { return !options.unattended(); }
    // What fills the screen, by its kind.
    [[nodiscard]] SceneKind showing() const;
    void keep_pace();
    void finish_frame();
    static void skip_frame();
    void notify(const std::string& notice);
    void capture_settings();
    void save_settings_now();
    void keep_settings_saved();
    void save_campaign_progress();
    std::uintmax_t replay_budget_bytes();
    bool in_campaign();
    std::string mode_path();
    std::string mode_stem();
    bool mission_open(int index);
    void setup_for_mode(bool recall);
    void remember();
    std::string load_mode();
    void choose_bots(bool recall);
    std::string campaign_ally();
    void rebuild_menu();
    void refresh_after(Change change);
    std::string rules_path();
    bool select_campaign(bool recall);
    void follow_mode();
    const Theme* theme_now();
    void draw_menu_backdrop(const RenderContext& fallback);
    // The showcase behind the menu, with the rivals of the mission it plays.
    [[nodiscard]] Presentation showcase_presentation() const;
    void update_showcase();
    // The menu's backdrop and, unless `rows` is false, its page, as the
    // scenes over the menu draw it behind them.
    void draw_menu_screen(bool rows = true);
    // Back to the menu alone, whatever was open over it.
    void reset_to_menu();

    // app_menu.cpp
    SeatSpecs local_specs();
    void switch_mode(int direction);
    void adjust_setup(SetupRow row, int direction);
    void adjust_mission(int direction);
    void adjust_bots(int direction);
    bool adjust_entry(const MenuEntry& row, int direction);
    void apply_display_settings();

    // app_online.cpp
    std::string mode_title();
    std::string lobby_title();
    bool open_online(bool hosting, const std::string& address, std::uint16_t port);
    // Opens a lobby and its scene, or the failure panel when it cannot.
    void go_online(bool hosting, const std::string& address, std::uint16_t port);
    void leave_online();
    void enter_lobby();
    void show_online_failure(const std::string& title, const std::string& problem);
    std::vector<std::string> lobby_summary();
    void follow_online();

    // app_runs.cpp
    BoardId make_board(const std::string& path, const MatchSetup& setup, std::string key, std::string title, bool longer);
    std::string mode_file(const std::string& stem);
    void rebuild_boards();
    [[nodiscard]] const std::vector<BoardId>& all_boards() const { return services.boards; }
    std::optional<BoardId> board_now();
    const RunRecord* log_run(const BoardId& board, Outcome outcome, int ticks);
    void count_attempt();
    void keep_replays_in_budget();
    void follow_replays_trim();
    void follow_ghost();
    void log_quit();
    void match_ended(const Match& after);

    // app_match.cpp
    void start_local_match(const MenuEntry& entry);
    void leave_match();
    void restart_match();
    void next_mission();
    bool sandbox();
    void open_tuning();
    void follow_gamepads(bool covered);
    void advance_match(bool covered);
    int ticks_to_run(bool single_step, bool held, float time_scale);
    void read_humans(PlayerInput (&inputs)[kMaxPlayers], std::uint8_t (&fresh)[kMaxPlayers], bool covered,
                     bool single_step);
    bool step_tick(PlayerInput (&inputs)[kMaxPlayers], const std::uint8_t (&fresh)[kMaxPlayers]);
    void note_final_blow(const Match& after, bool new_round);
    HudInfo match_hud(bool run_card, bool covered);
    void hud_run_clock_split(HudInfo& hud);
    void hud_online(HudInfo& hud);
    void hud_netsim(HudInfo& hud);
    std::string hud_banners(HudInfo& hud, bool run_card);
    std::string hud_result(HudInfo& hud);
    [[nodiscard]] bool run_card_shown() const;
    void draw_match_frame(bool covered);
    void draw_match_end(bool run_card, bool covered);
};

}  // namespace keyumi::client
