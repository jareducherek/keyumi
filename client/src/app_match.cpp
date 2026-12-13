// A match in play: its scene and keys, advancing it, and drawing it with its HUD.

#include "app.hpp"
#include "campaign_screen.hpp"
#include "ghost.hpp"
#include "help.hpp"
#include "join.hpp"
#include "renderer.hpp"
#include "run_card.hpp"
#include "scenes.hpp"
#include "tuning.hpp"
#include "ui.hpp"

namespace keyumi::client {

namespace {

// A match, local or online. The match itself is the session's, since the
// lobby starts online matches and the run log follows them; this scene reads
// the match's keys and its results, and plays on under its panels.
class MatchScene final : public Scene {
public:
    MatchScene(App& app, bool with_menu) : app_(app), menu_first_(with_menu) {}

    [[nodiscard]] SceneKind kind() const override { return SceneKind::Match; }
    void update() override;
    void update_under() override {
        follow_gamepads();
        app_.advance_match(true);
    }
    void draw() override { app_.draw_match_frame(covered()); }
    // The pause menu closed: a match it paused plays on.
    void resumed() override {
        if (resume_on_top_) app_.paused = false;
        resume_on_top_ = false;
    }
    // The keys move the player, but the results are a menu.
    [[nodiscard]] bool menu_sounds() const override { return app_.match.running() && app_.match.now().over(); }
    // A match only this machine plays waits behind its menu while the player
    // is in another window.
    void focus_lost() override {
        const LocalMatch& match = app_.match;
        if (match.running() && !match.shared() && !match.now().over()) open_menu();
    }

private:
    void open_menu();
    void follow_gamepads();
    bool mission_keys();
    bool results_keys(bool leave_key, bool again_key);

    App& app_;
    bool menu_first_ = false;
    // Whether the match plays on when the menu over it closes: it paused
    // the match, or a gamepad came back while it was open.
    bool resume_on_top_ = false;
};

// The pause menu. Online the match goes on behind it; alone it waits.
void MatchScene::open_menu() {
    const bool shared = app_.match.shared();
    resume_on_top_ = !shared && !app_.paused;
    if (!shared) app_.paused = true;
    scenes().push(make_pause_panel(app_));
}

// A gamepad pulled out of a seat: the match waits, where nobody else shares
// it, until a controller takes the seat; behind the menu it waits for the
// menu to close instead.
void MatchScene::follow_gamepads() {
    LocalMatch& match = app_.match;
    const int seat = match.running() && !match.now().over() ? seat_without_pad(match) : -1;
    if (seat >= 0) {
        match.paused_for_pad = true;
        app_.paused = true;
        if (retake_seat(match, seat)) {
            match.paused_for_pad = false;
            if (covered()) {
                resume_on_top_ = true;
            } else {
                app_.paused = false;
            }
        }
    } else if (match.paused_for_pad) {
        match.paused_for_pad = false;
        if (!covered()) app_.paused = false;
    }
}

void MatchScene::update() {
    if (menu_first_) {
        menu_first_ = false;
        open_menu();
        return;
    }
    follow_gamepads();
    LocalMatch& match = app_.match;
    const MenuInput& nav = app_.services.nav;
    // A pad's A and B jump and dash here, so only Start and Back count.
    const bool over = match.now().over();
    const bool leave_key = IsKeyPressed(KEY_ESCAPE) || nav.pad_select;
    const bool again_key = over && (IsKeyPressed(KEY_ENTER) || nav.pad_start);
    // A match that changed hands or was left draws nothing this frame.
    bool handed_over = false;
    if (over && app_.campaign_mission >= 0 && !app_.online) {
        handed_over = mission_keys();
    } else if (over) {
        handed_over = results_keys(leave_key, again_key);
    } else if (leave_key || nav.pad_start) {
        open_menu();
        return;
    } else if (app_.sandbox() && IsKeyPressed(KEY_TAB)) {
        app_.open_tuning();
        return;
    } else if (!match.shared() && IsKeyPressed(KEY_P)) {
        // Nobody else can be paused, stepped, or restarted.
        app_.paused = !app_.paused;
    } else if (!app_.online && IsKeyPressed(KEY_R)) {
        app_.restart_match();
    }
    if (handed_over) {
        scenes().skip_draw();
        return;
    }
    app_.advance_match(false);
}

// What a mission's end offers: the next mission, another try, or the menu.
bool MatchScene::mission_keys() {
    switch (app_.mission_result->update(app_.services.nav)) {
        case MissionResult::Choice::Next: app_.next_mission(); return true;
        case MissionResult::Choice::Retry: app_.restart_match(); return false;
        case MissionResult::Choice::Campaign: app_.leave_match(); return true;
        case MissionResult::Choice::None: return false;
    }
    return false;
}

// The results: straight to a rematch or out, no menu in between. Online a
// rematch counts down first, and the host can call it off.
bool MatchScene::results_keys(bool leave_key, bool again_key) {
    Online* online = app_.online.get();
    const bool hosting = online != nullptr && online->hosting();
    const double now_ms = GetTime() * 1000.0;
    if (online != nullptr && app_.results_at < 0.0) app_.results_at = now_ms;
    const bool counting = online != nullptr && online->countdown(now_ms) > 0;
    // --autostart rematches by itself once the results have been up a while.
    const bool auto_again = hosting && app_.options.autostart > 0 && !counting && now_ms - app_.results_at > 4000.0 &&
                            online->can_start();
    if (hosting && counting && leave_key) {
        online->cancel_start();
        app_.results_at = now_ms;
    } else if (hosting && leave_key) {
        online->end_match(app_.last_result);
        return true;
    } else if (hosting && !counting && (again_key || IsKeyPressed(KEY_R) || auto_again)) {
        if (online->can_start()) {
            online->start(now_ms);
            return true;
        }
        app_.services.status.say(online->status(), 3.0);
    } else if (leave_key) {
        app_.leave_match();
        return true;
    } else if (online == nullptr && (again_key || IsKeyPressed(KEY_R))) {
        app_.restart_match();
    }
    return false;
}

// What the lead looks like after a match: the team alone ahead on rounds, or -1.
int lone_leader(const Match& now) {
    int leader = -1;
    bool alone = false;
    for (int team = 0; team < kMaxPlayers; ++team) {
        if (now.wins[team] <= 0) continue;
        if (leader < 0 || now.wins[team] > now.wins[leader]) {
            leader = team;
            alone = true;
        } else if (now.wins[team] == now.wins[leader]) {
            alone = false;
        }
    }
    return alone ? leader : -1;
}

}  // namespace

std::unique_ptr<Scene> make_match_scene(App& app, bool with_menu) { return std::make_unique<MatchScene>(app, with_menu); }

// A match from the menu: with the players who joined here, who wear what
// they picked on the join screen, or with the row's own specs in every seat.
void App::start_local_match(const MenuEntry& entry) {
    const bool local = entry.action == MenuAction::StartLocal;
    const SeatSpecs specs = local ? local_specs() : entry_specs(entry);
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        const bool picked = local && seat < std::max(join->count(), 1);
        match.chosen_looks[static_cast<std::size_t>(seat)] =
            picked ? services.settings.looks[static_cast<std::size_t>(seat)] : std::nullopt;
    }
    follow_mode();
    start_match(match, specs, services.ladder, config, services.vfx);
    if (local) count_attempt();
    paused = false;
    accumulator = 0.0;
    scenes.push(make_match_scene(*this));
}

// Back to the menu from a match, saving what was recorded. Online that is
// leaving the lobby too, which goes to the Online page.
void App::leave_match() {
    const bool unfinished = match.running() && !match.now().over();
    services.status.say(save_recording(match), 4.0);
    if (unfinished) log_quit();
    keep_replays_in_budget();
    if (online) {
        leave_online();
        return;
    }
    if (Scene* menu_scene = scenes.find(SceneKind::Menu)) {
        scenes.pop_to(menu_scene);
    } else {
        reset_to_menu();
    }
}

void App::restart_match() {
    const bool unfinished = match.running() && !match.now().over();
    const std::string saved = save_recording(match);
    if (unfinished) log_quit();
    keep_replays_in_budget();
    if (!saved.empty()) services.status.say(saved, 4.0);
    start_match(match, match.specs, services.ladder, config, services.vfx);
    count_attempt();
    accumulator = 0.0;
    paused = false;
}

// The campaign's next mission, straight from the last one's end.
void App::next_mission() {
    save_recording(match);
    menu.mission = campaign_mission + 1;
    refresh_after(Change::Mission);
    start_match(match, match.specs, services.ladder, config, services.vfx);
    count_attempt();
    accumulator = 0.0;
    paused = false;
}

// The sandbox: its own mode, played on this machine.
bool App::sandbox() {
    return !online && campaign_mission < 0 && !menu.modes.empty() && mode_stem() == "sandbox";
}

void App::open_tuning() {
    // The rules as the sandbox's files give them, without the saved tuning,
    // for each slider to mark where it started.
    GameConfig baseline;
    load_ruleset(mode_path(), baseline);
    apply_setup(baseline, menu.setup, menu.arenas);
    std::vector<std::string> opponents = {"idle", "bot:0.30", "bot:0.60", "bot:0.90", "bot:1.00"};
    for (const LadderTier& tier : services.ladder.tiers) {
        if (!tier.scripted && tier.playable) opponents.push_back("ladder:" + tier.name);
    }
    tuner->open(config, baseline, opponents, match.seats > 1 ? match.specs[1] : "idle");
    scenes.push(make_tuning_panel(*this));
}

// ---- Advancing the match ------------------------------------------------------

// The countdown, the fight, and the pause after a round are all ticks of the
// same match, so pausing stops all of them. A hit on a player holds the match
// still for a moment, where nobody else shares it; the ticks are only late,
// never different. `covered`: a panel is over the match, so the players
// stand still behind it.
void App::advance_match(bool covered) {
    const bool single_step = paused && IsKeyPressed(KEY_RIGHT_BRACKET);
    const bool held = !match.shared() && services.vfx.hitstop() > 0.0f;
    const float time_scale = final_blow > 0.0f && !final_flash_only ? 0.2f : 1.0f;
    const int ticks = ticks_to_run(single_step, held, time_scale);

    update_bindings(match);
    PlayerInput human_inputs[kMaxPlayers];
    std::uint8_t fresh_buttons[kMaxPlayers] = {};
    read_humans(human_inputs, fresh_buttons, covered, single_step);

    // Effect events are cleared at the top of every tick, so they are
    // collected after each one rather than read once per frame.
    frame_fx.clear();
    const double started = GetTime();
    for (int i = 0; i < ticks && match.running(); ++i) step_tick(human_inputs, fresh_buttons);
    if (ticks > 0) simulation_ms = static_cast<float>((GetTime() - started) * 1000.0);
    for (const FxEvent& event : frame_fx) {
        services.vfx.on_event(event, config, &match.state());
        services.audio.on_event(event, config, &match.state());
    }

    const Match& now = match.now();
    if (now.stage == MatchStage::Countdown) final_blow = 0.0f;
    if (!paused) {
        const float seconds = services.frame_seconds;
        match.fight_flash = std::max(0.0, match.fight_flash - static_cast<double>(seconds));
        // Held for a hit, the effects wait with the match.
        services.vfx.update(seconds * time_scale, held);
        final_blow = std::max(0.0f, final_blow - seconds);
    }
}

// How many ticks this frame runs: one for a single step, otherwise as many
// as the frame's time covers, slowed for the final blow and sped up or
// slowed by the sandbox's game speed.
int App::ticks_to_run(bool single_step, bool held, float time_scale) {
    if (single_step) return 1;
    if (paused || held) return 0;
    int ticks = 0;
    accumulator += static_cast<double>(services.frame_seconds * time_scale) * (sandbox() ? tuner->game_speed() : 1.0);
    while (accumulator >= kTickSeconds && ticks < kMaxCatchUpTicks) {
        accumulator -= kTickSeconds;
        ++ticks;
    }
    // Drop whatever is left rather than accumulating a debt the client can
    // never repay after a long stall.
    if (accumulator >= kTickSeconds) accumulator = 0.0;
    return ticks;
}

// Humans are read once per drawn frame; at vsynced 60 Hz that is once per
// tick. Faster than that, a button pressed on a frame between ticks is held
// until a tick takes it, so a tap shorter than a tick still lands, and the
// tick after sees it let go. Bots act every tick on what they can see.
void App::read_humans(PlayerInput (&inputs)[kMaxPlayers], std::uint8_t (&fresh)[kMaxPlayers], bool covered,
                      bool single_step) {
    for (int seat = 0; seat < match.seats; ++seat) {
        const SeatController& controller = match.controllers[seat];
        if (controller.human) {
            inputs[seat] = read_human_input(controller.binding, controller.gamepad, seat, match.state(), config, view);
        }
        // Behind a panel a player stands still, still facing their way, and
        // a paused match keeps no presses for later.
        if (covered) {
            inputs[seat] = PlayerInput{};
            inputs[seat].aim = match.state().players[seat].aim;
        }
        if (covered || (paused && !single_step)) latched_buttons[seat] = 0;
        fresh[seat] = inputs[seat].buttons;
        latched_buttons[seat] = controller.human ? static_cast<std::uint8_t>(latched_buttons[seat] | fresh[seat]) : 0;
        inputs[seat].buttons = latched_buttons[seat];
    }
}

// One tick of the match, through whichever session runs it; false when it
// waits on the network rather than advancing.
bool App::step_tick(PlayerInput (&inputs)[kMaxPlayers], const std::uint8_t (&fresh)[kMaxPlayers]) {
    const GameState before_tick = match.now().game;
    const MatchStage before = match.now().stage;
    const bool fighting = before == MatchStage::Fighting;
    // A seat's input this tick: a human's from this frame, a bot's from what
    // its side of the match can see. A human's held presses are spent on the
    // first tick that takes them, fighting or not, so a tap in the countdown
    // is not saved for the first moment of the round.
    const auto input_for = [&](int seat, const Match& seen) {
        SeatController& controller = match.controllers[seat];
        const PlayerInput human = inputs[seat];
        if (controller.human) {
            inputs[seat].buttons = fresh[seat];
            latched_buttons[seat] = 0;
        }
        if (seen.stage != MatchStage::Fighting) return PlayerInput{};
        if (controller.human) return human;
        return controller.policy ? controller.policy->act(seen.game, config, seat) : PlayerInput{};
    };

    bool new_round = false;
    if (match.online != nullptr) {
        NetSession& net = online->session();
        const double now_ms = GetTime() * 1000.0;
        // Running ahead of the others, or waiting to hear from them.
        if (net.should_wait() || !net.can_advance()) return false;
        const std::uint32_t mine = match.local_seats();
        for (int seat = 0; seat < match.seats; ++seat) {
            if ((mine & (1u << seat)) != 0) net.add_local_input(seat, input_for(seat, match.now()));
        }
        new_round = net.advance();
        if (new_round) reset_policies(match, match.now().round - 1);
        online->flush(now_ms);
    } else if (match.netsim) {
        LocalMatch::NetSim& sim = *match.netsim;
        sim.network.advance(1000.0 / kTickRate);
        sim.near->poll(sim.network.now());
        sim.far->poll(sim.network.now());
        if (sim.far->can_advance()) {
            const Match& seen = sim.far->session().current();
            for (int seat = 1; seat < match.seats; ++seat) sim.far->add_local_input(seat, input_for(seat, seen));
            if (sim.far->advance()) reset_policies(match, sim.far->session().current().round - 1, ~1u);
        }
        const bool advanced = sim.near->can_advance();
        if (advanced) {
            sim.near->add_local_input(0, input_for(0, match.now()));
            new_round = sim.near->advance();
            if (new_round) reset_policies(match, match.now().round - 1, 1u);
        }
        sim.near->poll(sim.network.now());
        sim.far->poll(sim.network.now());
        // Stalled, waiting to hear from the far side.
        if (!advanced) return false;
    } else {
        for (int seat = 0; seat < match.seats; ++seat) match.session->add_local_input(seat, input_for(seat, match.now()));
        new_round = match.session->advance();
        if (new_round) reset_policies(match, match.now().round - 1);
    }
    match.drawn_previous = before_tick;
    record_confirmed(match);

    const Match& after = match.now();
    if (fighting) frame_fx.insert(frame_fx.end(), after.game.events.fx, after.game.events.fx + after.game.events.fx_count);
    if (before == MatchStage::Countdown && after.stage == MatchStage::Fighting) match.fight_flash = kFightFlashSeconds;
    if (new_round) services.vfx.clear();
    if (fighting && after.stage != MatchStage::Fighting && !new_round) note_final_blow(after, new_round);
    if (before != MatchStage::Over && after.over()) match_ended(after);
    return true;
}

// The kill that ended the round: the camera closes in between the fallen and
// whoever felled them, played slowly where nobody else shares the match.
void App::note_final_blow(const Match& after, bool new_round) {
    if (new_round) return;
    for (int index = 0; index < after.game.events.fx_count; ++index) {
        const FxEvent& event = after.game.events.fx[index];
        if (event.kind != FxKind::Death) continue;
        Vec2 attacker = event.position;
        const int slot = event.detail - kMonsterIdBase;
        if (event.detail < kMaxPlayers) {
            attacker = after.game.players[event.detail].position;
        } else if (slot >= 0 && slot < kMaxMonsters) {
            attacker = after.game.monsters[slot].position;
        }
        final_center = event.position + shortest_delta(event.position, attacker, after.game.world).scaled(kFxHalf);
        final_blow = kFinalBlowSeconds;
        final_flash_only = match.shared();
    }
}

// ---- The HUD ---------------------------------------------------------------------

HudInfo App::match_hud(bool run_card, bool covered) {
    const Match& now = match.now();
    const GameState& state = now.game;
    HudInfo hud;
    hud.paused = paused && !covered;
    hud.debug = debug;
    hud.simulation_ms = simulation_ms;
    hud_run_clock_split(hud);
    hud.status = services.status.shown();
    if (sandbox()) hud.hints = "Tab tune the feel   F1 debug   P pause   R restart   Esc menu";
    const int needed = match_rounds_to_win(config, match.rules);
    hud.rounds_to_win = !config.pvm() && needed > 1 ? needed : 0;
    hud.volume = services.audio.ready() ? services.audio.volume() : -1.0f;
    if (match.online != nullptr) {
        hud_online(hud);
    } else if (match.netsim) {
        hud_netsim(hud);
    }
    for (int seat = 0; seat < match.seats; ++seat) {
        const SeatController& controller = match.controllers[seat];
        hud.seat_labels[seat] = config.is_rival(seat) ? std::string("rival") : seat_title(controller);
        // A human's controls show while the round starts.
        const bool starting = now.stage == MatchStage::Countdown || (now.fighting() && state.tick < 4 * kTickRate);
        hud.controls[seat] =
            controller.human && starting ? binding_help(controller.binding, state.world.platforming()) : std::string();
    }
    for (int team = 0; team < kMaxPlayers; ++team) hud.team_wins[team] = now.wins[team];

    const std::string result_score = hud_banners(hud, run_card);
    if (now.over() && campaign_mission >= 0 && !online) {
        hud.banner.clear();
        hud.subbanner.clear();
    }
    if (now.over()) {
        last_result = hud.banner;
        if (online) {
            // A rematch on its way shows for everyone, and the host can call it off.
            hud.starting_in = online->countdown(GetTime() * 1000.0);
            const char* keys = !online->hosting() ? "the host picks a rematch or the lobby   Esc or Back to leave the lobby"
                               : hud.starting_in > 0 ? "Esc or Back calls the rematch off"
                                                     : "Enter or Start for a rematch   Esc or Back to the lobby";
            hud.subbanner = result_score + keys;
        }
    }
    // A seat whose gamepad went holds the match until a controller takes it.
    if (const int seat = match.running() && !now.over() ? seat_without_pad(match) : -1; seat >= 0) {
        hud.banner = "CONTROLLER " + std::to_string(match.controllers[seat].gamepad + 1) + " DISCONNECTED";
        hud.subbanner = "press A on a controller to take P" + std::to_string(seat + 1) + "'s seat   Esc for the menu";
        hud.count = 0;
        hud.paused = false;
    }
    return hud;
}

// A run against the clock: its time counting up, and each split against the
// best run's as it is made.
void App::hud_run_clock_split(HudInfo& hud) {
    const std::optional<BoardId> board = match.playing_online() ? std::nullopt : board_now();
    if (!board) return;
    const Match& now = match.now();
    hud.run_ticks = static_cast<int>(now.retries > 0 ? now.tick : now.game.tick);
    if (match.splits.size() < splits_seen) splits_seen = 0;
    if (match.splits.size() > splits_seen) {
        splits_seen = match.splits.size();
        const std::size_t index = splits_seen - 1;
        const RunRecord* best = services.run_log.personal_best(*board);
        if (best != nullptr && best->splits.size() > index) {
            const int delta = match.splits[index] - best->splits[index];
            split_text = format_delta(delta);
            split_ahead = delta <= 0;
        } else {
            split_text = format_run(match.splits[index]);
            split_ahead = true;
        }
        split_at = GetTime();
    }
    hud.split = split_text;
    hud.split_ahead = split_ahead;
    hud.split_shown = std::clamp(1.0f - static_cast<float>(GetTime() - split_at) / 1.6f, 0.0f, 1.0f);
}

// Online: how the link to each seat played elsewhere stands, the round trip,
// who has gone quiet, and a warning when the connection is poor.
void App::hud_online(HudInfo& hud) {
    // Esc opens the menu, as anywhere; online the match goes on behind it.
    hud.hints = "F1 debug   F3 brains   - = volume   Esc menu";
    const double now_ms = GetTime() * 1000.0;
    const NetSession& net = online->session();
    const RollbackSession& live = net.session();
    // Each seat played on another machine shows how the link to it stands.
    const std::vector<NetLink> links = net.links(now_ms);
    const std::vector<NetPeer>& peers = online->setup().peers;
    double trip = -1.0;
    for (std::size_t i = 0; i < links.size() && i < peers.size(); ++i) {
        const NetLink& link = links[i];
        const bool up = link.connected && link.answering;
        const Signal signal = !up                        ? Signal::Measuring
                              : link.silence_ms > 1000.0 ? Signal::Lost
                                                         : signal_for_round_trip(link.round_trip_ms);
        for (int seat = 0; seat < kMaxPlayers; ++seat) {
            if ((peers[i].seats & (1u << seat)) != 0) hud.signal[seat] = signal;
        }
        trip = std::max(trip, link.round_trip_ms);
    }
    std::string quiet_name;
    const double quiet = online->quietest(now_ms, quiet_name);
    char line[192];
    if (quiet > 1500.0) {
        // Who has gone quiet, and when the match gives up on them.
        const double left = std::max(0.0, NetSession::kGiveUpMs - quiet) / 1000.0;
        std::snprintf(line, sizeof(line), "waiting for %s: nothing for %.0f s; the match ends in %.0f s unless they come back",
                      quiet_name.c_str(), quiet / 1000.0, left);
    } else if (!net.connected()) {
        std::snprintf(line, sizeof(line), "online: waiting for everyone to connect");
    } else if (trip < 0.0) {
        // Nothing measured yet says so, rather than 0 ms.
        std::snprintf(line, sizeof(line), "online: measuring the round trip");
    } else if (debug) {
        std::snprintf(line, sizeof(line), "online: round trip %.0f ms   predicting %u frames   %llu rollbacks", trip,
                      live.frame() - std::min(live.frame(), live.confirmed_frame()),
                      static_cast<unsigned long long>(live.rollbacks()));
    } else {
        std::snprintf(line, sizeof(line), "online: round trip %.0f ms", trip);
    }
    hud.footer = line;
    if (online->sends_failing()) {
        hud.alert = "connection poor: this machine cannot reach the network";
    } else if (online->connection_poor() && quiet <= 1500.0) {
        hud.alert = "connection poor: the match keeps waiting on " +
                    (quiet_name.empty() ? std::string("the others") : quiet_name);
    }
}

// --netsim: the simulated connection, and what it is costing.
void App::hud_netsim(HudInfo& hud) {
    const LoopbackNetwork::Conditions& net = *match.netsim_conditions;
    const RollbackSession& live = match.live();
    char line[192];
    std::snprintf(line, sizeof(line),
                  "simulated connection: %.0f-%.0f ms each way, %.0f%% lost   %llu rollbacks, %llu frames "
                  "resimulated   predicting %u frames",
                  net.latency_ms, net.latency_ms + net.jitter_ms, net.loss * 100.0,
                  static_cast<unsigned long long>(live.rollbacks()),
                  static_cast<unsigned long long>(live.frames_resimulated()),
                  live.frame() - std::min(live.frame(), live.confirmed_frame()));
    hud.footer = line;
}

// The banners for each stage of the match: the count in, the fight, a round
// decided, and the match's result. Returns the score under a result, as
// "3 rounds to 1   ", for the online keys to follow.
std::string App::hud_banners(HudInfo& hud, bool run_card) {
    const Match& now = match.now();
    const GameState& state = now.game;
    const bool pvm = config.pvm();
    const int stage_shown = std::min(state.stage.index + 1, std::max(config.stage_count, 1));
    switch (now.stage) {
        case MatchStage::Countdown: {
            const int round = now.rounds_played + 1;
            const int needed = match_rounds_to_win(config, match.rules);
            hud.banner = pvm ? "STAGE " + std::to_string(stage_shown) : (needed > 1 ? "ROUND " + std::to_string(round) : "READY");
            if (pvm && now.retries > 0) hud.subbanner = "again";
            // A round that could take the match says so, and for whom.
            if (!pvm && needed > 1) {
                std::string on_point;
                int count = 0;
                for (int team = 0; team < kMaxPlayers; ++team) {
                    if (now.wins[team] != needed - 1) continue;
                    ++count;
                    const bool named = !has_teams(config) && !match.controllers[team].name.empty();
                    on_point = named ? side_name(match, config, team)
                                     : (has_teams(config) ? "TEAM " : "P") + std::to_string(team + 1);
                }
                if (count == 1) hud.subbanner = "MATCH POINT: " + on_point;
                if (count > 1) hud.subbanner = "MATCH POINT FOR " + std::to_string(count);
            }
            const int third = std::max(match.rules.countdown_ticks / 3, 1);
            hud.count = std::clamp((now.timer - 1) / third + 1, 1, 3);
            hud.count_progress = 1.0f - static_cast<float>((now.timer - 1) % third + 1) / static_cast<float>(third);
            return {};
        }
        case MatchStage::Fighting:
            if (match.fight_flash > 0.0) hud.banner = "FIGHT";
            // A rival on its way is announced while it comes.
            for (int seat = config.party_size(); seat < config.active_players(); ++seat) {
                if (state.players[seat].present == 0 && state.respawn_timers[seat] > 0) {
                    hud.banner = "A RIVAL APPROACHES";
                    hud.subbanner = "an archer who plays as you do; the stage is not won while it stands";
                }
            }
            return {};
        case MatchStage::RoundOver:
            hud.settled = true;
            if (pvm && now.retry_stage >= 0) {
                // Everyone fell under stage_retry: straight back in.
                hud.banner = "FALLEN";
                hud.subbanner = now.retry_stage > 0 ? "again from stage " + std::to_string(now.retry_stage + 1)
                                                    : "again from the start";
            } else if (pvm) {
                hud.banner = now.round_winner == kTeamMonsters ? "DEFEAT" : "VICTORY";
            } else {
                hud.banner = now.round_winner < 0 ? "DRAW" : side_name(match, config, now.round_winner) + " TAKES THE ROUND";
            }
            return {};
        case MatchStage::Over:
            hud.settled = true;
            // The card says it all for a run against the clock.
            if (run_card) return {};
            return hud_result(hud);
    }
    return {};
}

// The match's result: against monsters, how it went; otherwise who won, by
// how much, and the keys for another.
std::string App::hud_result(HudInfo& hud) {
    const Match& now = match.now();
    const GameState& state = now.game;
    if (config.pvm()) {
        const int stage_shown = std::min(state.stage.index + 1, std::max(config.stage_count, 1));
        const bool won = now.round_winner >= 0 && now.round_winner < kMaxPlayers;
        hud.banner = won ? "VICTORY" : "DEFEAT";
        char detail[160];
        if (won) {
            std::snprintf(detail, sizeof(detail), "%s cleared in %s%s%s",
                          config.stage_count == 1 ? "the stage" : ("all " + std::to_string(config.stage_count) + " stages").c_str(),
                          format_run(static_cast<int>(now.game.tick)).c_str(), trial_note.empty() ? "" : ", ",
                          trial_note.c_str());
        } else if (match.mode_name == "horde" && !trial_note.empty()) {
            std::snprintf(detail, sizeof(detail), "%s", trial_note.c_str());
        } else {
            std::snprintf(detail, sizeof(detail), "fell on stage %d of %d", stage_shown, config.stage_count);
        }
        hud.subbanner = std::string(detail) + "   Enter, R, or Start to try again   Esc or Back for the menu";
        return {};
    }
    int leader = -1;
    bool tied = false;
    for (int team = 0; team < kMaxPlayers; ++team) {
        if (leader < 0 || now.wins[team] > now.wins[leader]) {
            leader = team;
            tied = false;
        } else if (now.wins[team] == now.wins[leader]) {
            tied = true;
        }
    }
    // The score under it: rounds, or in headhunters the last round's kills,
    // the winner's against the best of the rest.
    int tally[kMaxPlayers] = {};
    for (int team = 0; team < kMaxPlayers; ++team) tally[team] = now.wins[team];
    const char* unit = "round";
    if (config.kills_to_win > 0) {
        for (int& value : tally) value = 0;
        for (int seat = 0; seat < config.active_players(); ++seat) tally[config.team_of_player(seat)] += state.scores[seat];
        unit = "kill";
    }
    int runner_up = 0;
    for (int team = 0; team < kMaxPlayers; ++team) {
        if (team != leader) runner_up = std::max(runner_up, tally[team]);
    }
    char score[96];
    std::snprintf(score, sizeof(score), "%d %s%s to %d   ", tally[leader], unit, tally[leader] == 1 ? "" : "s", runner_up);
    const bool drawn = tied || now.wins[leader] == 0;
    hud.banner = drawn ? std::string("MATCH DRAWN") : side_name(match, config, leader) + " WINS THE MATCH";
    const std::string result_score = drawn ? std::string() : std::string(score);
    hud.subbanner = result_score + "Enter, R, or Start for a rematch   Esc or Back for the menu";
    return result_score;
}

// ---- Drawing the match ---------------------------------------------------------

// A run against the clock ends on its card; any other match on its table.
bool App::run_card_shown() const {
    return match.running() && match.now().over() && match.logged_run >= 0 && !match.playing_online() &&
           match.logged_run < static_cast<int>(services.run_log.runs().size());
}

void App::draw_match_frame(bool covered) {
    const Match& now = match.now();
    const GameState& state = now.game;
    const bool run_card = run_card_shown();
    const HudInfo hud = match_hud(run_card, covered);
    // The arena keeps clear of the HUD this frame draws.
    if ((hud.run_ticks >= 0) != hud_run_clock || hud.footer.empty() == hud_footer) {
        hud_run_clock = hud.run_ticks >= 0;
        hud_footer = !hud.footer.empty();
        view = View::fit(config, GetScreenWidth(), GetScreenHeight(), hud_bands(config, hud_run_clock, hud_footer, false));
    }

    Framing framing;
    framing.shake = services.vfx.shake();
    // The final blow eases in on the two of them, holds, and eases out; the
    // renderer closes in by whole multiples of the art's scale.
    if (final_blow > 0.0f && !final_flash_only) {
        const float t = 1.0f - final_blow / kFinalBlowSeconds;
        float close = t < 0.2f ? t / 0.2f : (t > 0.75f ? (1.0f - t) / 0.25f : 1.0f);
        close = close * close * (3.0f - 2.0f * close);
        framing.close = close;
        framing.focus = final_center;
    }
    RenderContext context{&services.sprites, &services.vfx, {}, theme_now()};
    for (int seat = 0; seat < kMaxPlayers; ++seat) context.flash[seat] = services.vfx.flash(seat);
    // In a match of several rounds, a team alone in the lead on rounds wears
    // the crown.
    if (!config.pvm() && match_rounds_to_win(config, match.rules) > 1) {
        const int leader = lone_leader(now);
        for (int seat = 0; seat < config.active_players() && leader >= 0; ++seat) {
            if (config.team_of_player(seat) == leader) context.crowned |= 1u << seat;
        }
    }

    // Drawn part of the way into the next tick, which keeps motion smooth
    // above 60 Hz; the HUD reads the tick itself.
    const float alpha = paused ? 1.0f : static_cast<float>(accumulator / kTickSeconds);
    const GameState drawn = between_ticks(match.drawn_previous, state, alpha);

    follow_ghost();
    // The ghost, faint behind the living.
    std::function<void(const View&)> faint;
    if (ghost && ghost->on && ghost->tick < ghost->replay.ticks(0) && ghost->state.players[0].alive) {
        faint = [&](const View& at) {
            draw_player_preview(ghost->state.players[0], ghost->config, at, 0,
                                RenderContext{&services.sprites, nullptr, {}, nullptr}, ghost->state.tick, false);
        };
    }
    const View on_screen = draw_scene(drawn, config, view, context, debug, framing, faint);
    if (brains) draw_brain_overlay(drawn, config, on_screen);
    if (framing.close > 0.0f) {
        // Darkened edges, so the eye goes to the middle.
        const int w = GetScreenWidth();
        const int h = GetScreenHeight();
        const Color edge{0, 0, 0, static_cast<unsigned char>(170.0f * framing.close)};
        const Color clear{0, 0, 0, 0};
        DrawRectangleGradientV(0, 0, w, h / 4, edge, clear);
        DrawRectangleGradientV(0, h - h / 4, w, h / 4, clear, edge);
        DrawRectangleGradientH(0, 0, w / 5, h, edge, clear);
        DrawRectangleGradientH(w - w / 5, 0, w / 5, h, clear, edge);
    }
    if (final_flash_only && final_blow > kFinalBlowSeconds - 0.25f) {
        const float flash = (final_blow - (kFinalBlowSeconds - 0.25f)) / 0.25f;
        DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), Color{255, 255, 255, static_cast<unsigned char>(110.0f * flash)});
    }
    begin_ui();
    const bool in_mission = campaign_mission >= 0 && !online;
    // The match's result over a dimmed arena, so nothing in it shows
    // through the banner or the table.
    if (now.over() && !covered && !in_mission && !run_card) style::veil(140);
    draw_hud(state, config, view, hud);
    draw_match_end(run_card, covered);
    end_ui();
}

// Over the HUD: the end of a match, on its card or its table, and a
// mission's brief as it starts and its result at its end.
void App::draw_match_end(bool run_card, bool covered) {
    const Match& now = match.now();
    const bool in_mission = campaign_mission >= 0 && !online;
    if (in_mission && now.over() && !covered) style::veil(110);
    if (now.over() && !covered && run_card) {
        const int w = ui_width();
        const int h = ui_height();
        const float card_width = std::min(1000.0f, static_cast<float>(w) - 60.0f);
        const float top = in_mission ? 256.0f : 70.0f;
        const float bottom = in_mission ? static_cast<float>(h) - 132.0f : 470.0f;
        if (!in_mission) style::veil(120);
        const RunLog& run_log = services.run_log;
        const RunRecord& run = run_log.runs()[static_cast<std::size_t>(match.logged_run)];
        const RunRecord* before =
            match.best_before_run >= 0 ? &run_log.runs()[static_cast<std::size_t>(match.best_before_run)] : nullptr;
        draw_run_card(run_log, run, before, Rectangle{(static_cast<float>(w) - card_width) / 2.0f, top, card_width, bottom - top},
                      !in_mission, in_mission ? nullptr : "Enter, R, or Start to try again   Esc or Back for the menu");
    } else if (now.over() && !covered) {
        draw_results(match, config);
    }
    if (!in_mission || covered) return;
    const Mission& mission = campaign.missions[static_cast<std::size_t>(campaign_mission)];
    const GameState& state = now.game;
    if (now.over()) {
        mission_result->draw(mission, campaign_mission + 1, GetTime());
    } else if (now.stage == MatchStage::Countdown || (now.fighting() && state.tick < 180)) {
        // Up through the countdown and the first moments of the fight.
        const float shown =
            now.fighting() ? std::clamp((180.0f - static_cast<float>(state.tick)) / 60.0f, 0.0f, 1.0f) : 1.0f;
        draw_mission_brief(mission, campaign_mission + 1, config.stage_count, shown);
    }
}

}  // namespace keyumi::client
