#include "local_match.hpp"

#include <cctype>

#include "keyumi/mlp_policy.hpp"
#include "keyumi/simulation.hpp"
#include "map_browser.hpp"
#include "match_setup.hpp"
#include "paths.hpp"
#include "replay_store.hpp"
#include "settings.hpp"
#include "showcase.hpp"
#include "ui.hpp"

namespace keyumi::client {

namespace {

SeatController scripted_controller(double skill, std::string label, std::string help) {
    SeatController controller;
    controller.human = false;
    controller.policy = std::make_unique<ScriptedPolicy>(skill);
    controller.label = std::move(label);
    controller.help = std::move(help);
    return controller;
}

// `table` says which of a tier's policies the match wants: a duel's, a
// lobby's, or one for teams.
SeatController make_controller(const std::string& spec, int seat, const Ladder& ladder,
                               TierTable table = TierTable::Duel) {
    SeatController controller;
    // Seat 1 has the mouse, so the first gamepad goes to the next human seat.
    controller.gamepad = std::max(seat - 1, 0);

    const auto colon = spec.find(':');
    const std::string kind = colon == std::string::npos ? spec : spec.substr(0, colon);
    const std::string argument = colon == std::string::npos ? "" : spec.substr(colon + 1);

    if (kind == "bot" || kind == "scripted") {
        const double skill = argument.empty() ? 0.75 : std::strtod(argument.c_str(), nullptr);
        char label[64];
        std::snprintf(label, sizeof(label), "bot %.2f", skill);
        return scripted_controller(skill, label, "scripted bot");
    }

    if (kind == "ladder") {
        const LadderTier* tier = find_tier(ladder, argument);
        if (tier == nullptr) {
            std::fprintf(stderr, "no ladder tier named '%s'; falling back to the scripted bot\n", argument.c_str());
            return scripted_controller(0.75, "bot (no such tier)", argument);
        }
        std::string error;
        std::unique_ptr<IPolicy> policy = make_tier_policy(*tier, error, table);
        if (policy == nullptr) {
            std::fprintf(stderr, "could not load tier '%s': %s\nfalling back to the scripted bot\n",
                         tier->name.c_str(), error.c_str());
            return scripted_controller(0.75, "bot (load failed)", error);
        }
        controller.human = false;
        controller.policy = std::move(policy);
        char label[96];
        // Against monsters a versus rating says nothing about a partner.
        const bool solo = table == TierTable::Solo && !tier->scripted && !tier->solo_path.empty();
        const bool partner = table == TierTable::Monsters || (table == TierTable::Solo && !solo);
        if (solo) {
            std::snprintf(label, sizeof(label), "%s solo", tier->name.c_str());
        } else if (partner && tier->scripted) {
            std::snprintf(label, sizeof(label), "%s (bot %.2f)", tier->name.c_str(), tier->skill);
        } else if (partner) {
            std::snprintf(label, sizeof(label), tier->monsters_path.empty() ? "%s (as bot 1.00)" : "%s partner",
                          tier->name.c_str());
        } else {
            std::snprintf(label, sizeof(label), "%s %.0f", tier->name.c_str(), tier->elo);
        }
        controller.label = label;
        controller.help = solo       ? "trained alone"
                          : partner  ? (tier->scripted || tier->monsters_path.empty() ? "scripted" : "trained partner")
                          : tier->stale ? "rated under a different ruleset"
                                        : (tier->scripted ? "scripted" : "trained policy");
        return controller;
    }

    if (kind == "mlp") {
        auto policy = std::make_unique<MlpPolicy>();
        std::string error;
        // PATH@tT samples at temperature T rather than playing the likeliest
        // action, which a policy that times its shots needs.
        std::string path = argument;
        float temperature = 0.0f;
        if (const auto at = argument.rfind("@t"); at != std::string::npos) {
            path = argument.substr(0, at);
            temperature = std::strtof(argument.c_str() + at + 2, nullptr);
        }
        // A relative path is tried here, then beside the game's data, so a
        // mission's rival can name a file in bots/ from a packaged copy too.
        bool loaded = policy->load(path, error);
        if (!loaded && !path.empty() && std::filesystem::path(path).is_relative()) {
            loaded = policy->load(data_path(path), error);
        }
        if (!loaded) {
            // Falling back rather than exiting keeps a typo in a checkpoint
            // path from costing a whole playtest session.
            std::fprintf(stderr, "could not load policy '%s': %s\nfalling back to the scripted bot\n",
                         argument.c_str(), error.c_str());
            return scripted_controller(0.75, "bot (load failed)", error);
        }
        policy->set_temperature(temperature);
        controller.human = false;
        controller.label = std::filesystem::path(path).stem().string();
        controller.help = argument;
        controller.policy = std::move(policy);
        return controller;
    }

    if (kind == "idle") {
        controller.human = false;
        controller.policy = std::make_unique<IdlePolicy>();
        controller.label = "idle";
        controller.help = "does nothing";
        return controller;
    }

    if (kind == "pad") {
        if (!argument.empty()) controller.gamepad = std::atoi(argument.c_str());
        controller.binding = Binding::Gamepad;
    } else if (kind == "keys") {
        controller.binding = Binding::Keyboard;
    } else if (kind == "mouse") {
        controller.binding = Binding::MouseKeyboard;
    } else {
        // "human": the first seat takes the mouse, the rest prefer a gamepad
        // and fall back to the keyboard, since they cannot share one cursor.
        if (seat == 0) {
            controller.binding = Binding::MouseKeyboard;
        } else {
            controller.binding = gamepad_connected(controller.gamepad) ? Binding::Gamepad : Binding::Keyboard;
        }
        controller.auto_binding = true;
    }

    controller.human = true;
    controller.label = "human";
    return controller;
}

}  // namespace

namespace {

// The mouse seat may share pad 1 only when no other human seat is on it.
void share_pads(LocalMatch& match) {
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        SeatController& controller = match.controllers[seat];
        if (!controller.human || !controller.auto_binding || controller.binding != Binding::MouseKeyboard) continue;
        bool taken = false;
        for (int other = 0; other < kMaxPlayers; ++other) {
            const SeatController& them = match.controllers[other];
            if (other == seat || !them.human || them.gamepad != 0) continue;
            taken = taken || them.binding == Binding::Gamepad || them.auto_binding;
        }
        controller.gamepad = 0;
        controller.may_take_pad = !taken;
    }
}


}  // namespace

void update_bindings(LocalMatch& match) {
    for (int seat = 0; seat < match.seats; ++seat) {
        SeatController& controller = match.controllers[seat];
        if (!controller.human || !controller.auto_binding) continue;
        if (controller.may_take_pad) {
            if (controller.binding == Binding::MouseKeyboard && gamepad_active(controller.gamepad)) {
                controller.binding = Binding::Gamepad;
            } else if (controller.binding == Binding::Gamepad &&
                       (mouse_keyboard_active() || !gamepad_connected(controller.gamepad))) {
                controller.binding = Binding::MouseKeyboard;
            }
        } else if (controller.binding == Binding::Keyboard && gamepad_connected(controller.gamepad)) {
            controller.binding = Binding::Gamepad;
        } else if (controller.binding == Binding::Gamepad && !gamepad_connected(controller.gamepad) && match.shared()) {
            // Nobody can wait for it online, so the keys take over. On this
            // machine alone the match waits for a controller instead.
            controller.binding = Binding::Keyboard;
        }
    }
}

int seat_without_pad(const LocalMatch& match) {
    if (match.shared()) return -1;
    for (int seat = 0; seat < match.seats; ++seat) {
        const SeatController& controller = match.controllers[seat];
        if (controller.human && controller.binding == Binding::Gamepad && !gamepad_connected(controller.gamepad)) {
            return seat;
        }
    }
    return -1;
}

bool retake_seat(LocalMatch& match, int seat) {
    for (int pad = 0; pad < kMaxPads; ++pad) {
        if (!gamepad_connected(pad) || !IsGamepadButtonPressed(pad, GAMEPAD_BUTTON_RIGHT_FACE_DOWN)) continue;
        bool taken = false;
        for (int other = 0; other < match.seats; ++other) {
            const SeatController& them = match.controllers[other];
            taken = taken || (other != seat && them.human && them.binding == Binding::Gamepad && them.gamepad == pad);
        }
        if (taken) continue;
        SeatController& controller = match.controllers[seat];
        controller.gamepad = pad;
        controller.binding = Binding::Gamepad;
        match.specs[static_cast<std::size_t>(seat)] = "pad:" + std::to_string(pad);
        return true;
    }
    return false;
}

void reset_policies(LocalMatch& match, int round, std::uint32_t seats) {
    const std::uint64_t round_seed = match_round_seed(match.seed, round);
    for (int seat = 0; seat < match.seats; ++seat) {
        if ((seats & (1u << seat)) == 0) continue;
        SeatController& controller = match.controllers[seat];
        if (controller.policy) controller.policy->reset(round_seed * 0x9e3779b97f4a7c15ULL + static_cast<std::uint64_t>(seat));
    }
}

namespace {

// A rival is always the built-in bot, at the skill its mission gives it.
std::string rival_spec(const GameConfig& config) {
    char spec[32];
    std::snprintf(spec, sizeof(spec), "bot:%.2f", static_cast<double>(fx_to_float(config.rival_skill)));
    return spec;
}

// Each seat's look for the renderer: what its player picked, a rival's own,
// and for everyone else the seat's own look, or the next nobody wears yet,
// so no two archers dress alike unless two people chose to.
void dress_seats(LocalMatch& match, const GameConfig& config) {
    std::array<PlayerLook, kMaxPlayers> looks{};
    std::array<bool, kMaxPlayers> dressed{};
    int rivals = 0;
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if (seat < match.seats && config.is_rival(seat)) {
            looks[static_cast<std::size_t>(seat)] = rival_look(rivals++);
        } else if (const auto& chosen = match.chosen_looks[static_cast<std::size_t>(seat)]) {
            looks[static_cast<std::size_t>(seat)] = *chosen;
        } else {
            continue;
        }
        dressed[static_cast<std::size_t>(seat)] = true;
    }
    const auto worn = [&](const PlayerLook& look) {
        for (int seat = 0; seat < kMaxPlayers; ++seat) {
            if (dressed[static_cast<std::size_t>(seat)] && looks[static_cast<std::size_t>(seat)] == look) return true;
        }
        return false;
    };
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if (dressed[static_cast<std::size_t>(seat)]) continue;
        PlayerLook look = default_look(seat);
        for (int step = 0; worn(look) && step < kKitCount * kHueCount; ++step) {
            look = step < kMaxPlayers ? default_look(seat + 1 + step)
                                      : PlayerLook{step % kKitCount, (step * 7) % kHueCount};
        }
        looks[static_cast<std::size_t>(seat)] = look;
        dressed[static_cast<std::size_t>(seat)] = true;
    }
    match.looks = looks;
}

// A look as the lobby carries it, if it is one this client can show.
std::optional<PlayerLook> member_look(const LobbyMember& member) {
    if (member.kit < 0 || member.kit >= kKitCount || member.hue < 0 || member.hue >= kHueCount) return std::nullopt;
    return PlayerLook{member.kit, member.hue};
}


}  // namespace

void start_match(LocalMatch& match, SeatSpecs specs, const Ladder& ladder, const GameConfig& config, Vfx& vfx) {
    // A rival plays among monsters and a party, nearer a lobby than a duel,
    // so a trained tier plays it with its lobby policy.
    const auto rival_controller = [&](int seat) {
        std::string& spec = match.specs[static_cast<std::size_t>(seat)];
        spec = match.rival.empty() ? rival_spec(config) : match.rival;
        return make_controller(spec, seat, ladder, TierTable::Lobby);
    };
    // A rematch carries on from the last round's seed rather than replaying
    // the same rounds.
    if (match.running() && !match.playing_online()) {
        match.seed = match_round_seed(match.seed, std::max(match.now().round - 1, 0));
    }
    match.seats = config.active_players();
    const TierTable table = config.pvm()         ? (config.party_size() == 1 ? TierTable::Solo : TierTable::Monsters)
                            : match.seats <= 2    ? TierTable::Duel
                            : has_teams(config)   ? TierTable::Teams
                                                  : TierTable::Lobby;
    const std::uint32_t every_seat = (1u << match.seats) - 1u;
    match.session.reset();
    match.netsim.reset();
    if (match.playing_online()) {
        // Online, each member plays one seat in person (see player_seat) and
        // the host's bots play the rest of the host's: this machine's player
        // in specs[0], its bots in specs[1]. Everyone else's are remote, named
        // for whoever plays them.
        const Online& online = *match.online;
        match.seed = online.setup().seed;
        const std::uint32_t mine = online.setup().local_seats;
        for (int seat = 0; seat < kMaxPlayers; ++seat) {
            const LobbyMember* member = seat < match.seats ? online.member_at(seat) : nullptr;
            const bool person = member != nullptr && player_seat(*member, config) == seat;
            match.chosen_looks[static_cast<std::size_t>(seat)] =
                person ? member_look(*member) : std::optional<PlayerLook>{};
            if (seat >= match.seats) {
                match.controllers[seat] = SeatController{};
            } else if ((mine & (1u << seat)) == 0) {
                SeatController remote;
                remote.human = false;
                remote.label = person ? member->name : std::string(config.is_rival(seat) ? "rival" : "bot");
                if (person) remote.name = member->name;
                match.controllers[seat] = std::move(remote);
            } else if (config.is_rival(seat)) {
                match.controllers[seat] = rival_controller(seat);
            } else {
                const std::string bot = specs[1].empty() ? std::string("bot") : specs[1];
                std::string& spec = match.specs[static_cast<std::size_t>(seat)];
                spec = person ? (specs[0].empty() ? "human" : specs[0]) : bot;
                match.controllers[seat] = make_controller(spec, person ? 0 : seat, ladder, table);
                if (person) {
                    match.controllers[seat].name = member->name;
                    match.controllers[seat].you = true;
                }
            }
        }
    } else {
        for (int seat = 0; seat < kMaxPlayers; ++seat) {
            if (seat < match.seats && config.is_rival(seat)) {
                match.controllers[seat] = rival_controller(seat);
                continue;
            }
            std::string& spec = match.specs[static_cast<std::size_t>(seat)];
            spec = specs[static_cast<std::size_t>(seat)].empty() ? "bot" : specs[static_cast<std::size_t>(seat)];
            match.controllers[seat] = seat < match.seats ? make_controller(spec, seat, ladder, table) : SeatController{};
        }
    }
    if (match.playing_online()) {
        // The session is the lobby's.
    } else if (match.netsim_conditions && match.seats >= 2) {
        auto sim = std::make_unique<LocalMatch::NetSim>(*match.netsim_conditions);
        const RollbackOptions options{2, 8};
        sim->near = std::make_unique<NetSession>(config, match.rules, match.seed, 1u, std::vector<NetPeer>{{1, every_seat & ~1u}},
                                                 sim->network.endpoint(0), options);
        sim->far = std::make_unique<NetSession>(config, match.rules, match.seed, every_seat & ~1u, std::vector<NetPeer>{{0, 1u}},
                                                sim->network.endpoint(1), options);
        match.netsim = std::move(sim);
    } else {
        match.session = std::make_unique<RollbackSession>(config, match.rules, match.seed, every_seat, RollbackOptions{0, 0});
    }
    share_pads(match);
    dress_seats(match, config);
    match.paused_for_pad = false;
    reset_policies(match, 0);
    match.drawn_previous = match.now().game;
    match.recorder = ReplayRecorder{};
    match.recorded_until = 0;
    match.splits.clear();
    match.logged_run = -1;
    match.best_before_run = -1;
    match.splits_by = is_trial(config)                               ? LocalMatch::Splits::Targets
                      : config.pvm() && config.stage_count > 1       ? LocalMatch::Splits::Stages
                      : config.pvm() && config.stages[0].wave_count > 1 ? LocalMatch::Splits::Waves
                                                                      : LocalMatch::Splits::None;
    for (SeatStats& seat : match.stats) seat = SeatStats{};
    if (match.record) {
        match.recorder.begin(config);
        match.recorder.start_round(match_round_seed(match.seed, 0));
    }
    match.fight_flash = 0.0;
    vfx.clear();
}

namespace {

void count_events(LocalMatch& match, const TickEvents& events) {
    const auto player = [](int id) { return id >= 0 && id < kMaxPlayers; };
    for (int index = 0; index < events.fx_count; ++index) {
        const FxEvent& event = events.fx[index];
        switch (event.kind) {
            case FxKind::ArrowFired:
                if (player(event.seat)) ++match.stats[event.seat].arrows;
                break;
            case FxKind::SwordSwing:
                if (player(event.seat)) ++match.stats[event.seat].swings;
                break;
            case FxKind::ArrowHit:
            case FxKind::SwordHit:
            case FxKind::MonsterStrike:
                if (player(event.seat) && event.seat != event.detail) {
                    match.stats[event.seat].damage += event.amount;
                    if (event.kind == FxKind::ArrowHit) ++match.stats[event.seat].arrow_hits;
                    if (event.kind == FxKind::SwordHit) ++match.stats[event.seat].sword_hits;
                }
                if (player(event.detail)) match.stats[event.detail].taken += event.amount;
                break;
            case FxKind::Death:
                if (player(event.seat)) ++match.stats[event.seat].deaths;
                if (player(event.detail) && event.detail != event.seat) ++match.stats[event.detail].kills;
                break;
            default: break;
        }
    }
}

// Adds every frame confirmed since the last call to the recording and the
// match's stats.
// The splits a confirmed frame made, on the clock the run's time is told on:
// the stage's, or every attempt's once a stage has been retried.
void note_splits(LocalMatch& match, const Match& before, const Match& after) {
    const int now = static_cast<int>(after.retries > 0 ? after.tick : after.game.tick);
    switch (match.splits_by) {
        case LocalMatch::Splits::None: break;
        case LocalMatch::Splits::Targets:
            for (int broken = monsters_alive(before.game) - monsters_alive(after.game); broken > 0; --broken) {
                match.splits.push_back(now);
            }
            break;
        case LocalMatch::Splits::Stages:
            if (after.game.stage.index > before.game.stage.index) match.splits.push_back(now);
            break;
        case LocalMatch::Splits::Waves: {
            const auto started = [](const GameState& state) {
                int count = 0;
                for (const std::int32_t at : state.stage.wave_started) count += at >= 0 ? 1 : 0;
                return count;
            };
            if (started(after.game) > started(before.game) && started(before.game) > 0) match.splits.push_back(now);
            break;
        }
    }
}


}  // namespace

void record_confirmed(LocalMatch& match) {
    if (!match.running()) return;
    const RollbackSession& live = match.live();
    const std::uint32_t until = std::min(live.confirmed_frame(), live.frame());
    for (; match.recorded_until < until; ++match.recorded_until) {
        const std::uint32_t frame = match.recorded_until;
        const Match* before = live.state_at(frame);
        const Match* after = live.state_at(frame + 1);
        // Fallen further behind than the session keeps: the rest goes unrecorded.
        if (before == nullptr || after == nullptr) return;
        if (before->stage == MatchStage::Fighting) {
            count_events(match, after->game.events);
            note_splits(match, *before, *after);
            PlayerInput inputs[kMaxPlayers];
            live.confirmed_inputs(frame, inputs);
            match.recorder.record(inputs);
            if (after->stage != MatchStage::Fighting) match.recorder.finish_round(after->game);
        }
        if (after->round > before->round) {
            match.recorder.start_round(match_round_seed(match.seed, after->round - 1), after->game.stage.index);
        }
    }
}

std::string replays_directory() {
    if (running_packaged()) return (std::filesystem::path(default_settings_path()).parent_path() / "replays").string();
    return (std::filesystem::path(data_path("config")).parent_path() / "replays").string();
}

std::string save_recording(LocalMatch& match) {
    match.saved_replay.clear();
    // A round left unfinished ends on the last frame recorded, which may be
    // behind the one on screen.
    if (match.running()) {
        record_confirmed(match);
        if (const Match* last = match.live().state_at(match.recorded_until)) match.recorder.finish_round(last->game);
    }
    const ReplayRecorder recorder = match.recorder;
    match.recorder = ReplayRecorder{};
    if (recorder.empty()) return {};

    const std::filesystem::path directory = replays_directory();
    std::error_code ignored;
    std::filesystem::create_directories(directory, ignored);
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    // A second save in the same second gets a name of its own, never the first's.
    const std::string path = claim_replay_path(directory.string(), std::string(stamp) + "-" + match.mode_name);
    if (path.empty()) return "replay not saved: cannot write in " + directory.string();

    std::string error;
    // The ruleset is kept once in replays/rules/, by its hash.
    const std::string rules = replay_rules_path(path, recorder.replay().ruleset_hash);
    const bool first_of_its_rules = !std::filesystem::exists(rules, ignored);
    if (!save_replay(path, recorder.replay(), error, ReplayRules::Shared)) {
        std::filesystem::remove(path, ignored);
        return "replay not saved: " + error;
    }
    match.saved_replay = path;
    // What the folder gained, so it never has to be counted file by file.
    std::error_code unread;
    const std::uintmax_t bytes = std::filesystem::file_size(path, unread);
    if (!unread) match.saved.bytes += bytes;
    if (first_of_its_rules) {
        const std::uintmax_t shared = std::filesystem::file_size(rules, unread);
        if (!unread) match.saved.bytes += shared;
    }
    ++match.saved.replays;
    return "replay saved to " + path;
}

void draw_results(const LocalMatch& match, const GameConfig& config) {
    const int width = ui_width();
    const int height = ui_height();
    const int rows = match.seats;
    // Below the banner's band and its soft edge.
    const int top = height / 2 + 84;
    const int row_height = std::clamp((height - top - 70) / (rows + 1), 16, 26);
    const Type type = row_height >= 22 ? Type::Body : Type::Caption;
    const int table_width = std::min(720, width - 40);
    const int left = (width - table_width) / 2;
    const char* headings[] = {"", "rounds", "kills", "deaths", "damage", "taken", "arrows", "swords"};
    constexpr int kColumns = 8;
    // Against monsters there are no rounds to count.
    const bool pvm = config.pvm();
    const auto shown = [&](int index) { return !(pvm && index == 1); };
    const int first = table_width * 30 / 100;
    const int column = (table_width - first) / (kColumns - (pvm ? 2 : 1));
    const auto x_of = [&](int index) {
        if (index == 0) return left + 12;
        return left + first + column * (index - (pvm && index > 1 ? 2 : 1));
    };

    // A solid panel, ruled under its headings, the rows faintly striped, and
    // the winning side's rows lit in its colour with a crown.
    const int panel_height = row_height * (rows + 1) + 14;
    DrawRectangle(left, top - 8, table_width, panel_height, style::kPanel);
    DrawRectangleLines(left, top - 8, table_width, panel_height, style::kEdge);
    DrawRectangle(left, top - 8, table_width, 2, style::alpha(style::kAccent, 120));
    for (int index = 1; index < kColumns; ++index) {
        if (shown(index)) draw_text(headings[index], x_of(index), top, Type::Caption, style::kDim);
    }
    DrawRectangle(left + 10, top + row_height - 5, table_width - 20, 1, style::kEdge);
    int leader = -1;
    if (!pvm && match.now().over()) {
        for (int team = 0; team < kMaxPlayers; ++team) {
            if (leader < 0 || match.now().wins[team] > match.now().wins[leader]) leader = team;
        }
        if (leader >= 0 && match.now().wins[leader] == 0) leader = -1;
    }
    for (int seat = 0; seat < rows; ++seat) {
        const SeatStats& stats = match.stats[seat];
        const int y = top + row_height * (seat + 1);
        const int team = config.team_of_player(seat);
        char rounds[16];
        std::snprintf(rounds, sizeof(rounds), "%d", pvm ? 0 : match.now().wins[team]);
        char arrows[24];
        std::snprintf(arrows, sizeof(arrows), "%d/%d", std::min(stats.arrow_hits, stats.arrows), stats.arrows);
        char swings[24];
        std::snprintf(swings, sizeof(swings), "%d/%d", std::min(stats.sword_hits, stats.swings), stats.swings);
        const std::string cells[kColumns] = {
            fit_text("P" + std::to_string(seat + 1) + " " + seat_title(match.controllers[seat]), type, first - 40),
            pvm ? "-" : rounds, std::to_string(stats.kills), std::to_string(stats.deaths),
            std::to_string(stats.damage), std::to_string(stats.taken), arrows, swings};
        const bool won = leader >= 0 && team == leader;
        if (won) {
            DrawRectangleGradientH(left + 4, y - 3, table_width * 2 / 3, row_height - 2, Fade(seat_color(seat), 0.22f),
                                   Fade(seat_color(seat), 0.0f));
        } else if (seat % 2 == 1) {
            DrawRectangle(left + 4, y - 3, table_width - 8, row_height - 2, style::kStripe);
        }
        DrawRectangle(left, y - 2, 4, row_height - 4, seat_color(seat));
        for (int index = 0; index < kColumns; ++index) {
            if (!shown(index)) continue;
            draw_text(cells[index], x_of(index), y, type, index == 0 ? legible(seat_color(seat)) : style::kBright);
        }
        if (won) {
            // A small crown after the name.
            const float cx = static_cast<float>(x_of(0) + text_width(cells[0], type) + 10);
            const float cy = static_cast<float>(y + text_height(type) / 2);
            const Color gold{254, 210, 80, 255};
            DrawRectangle(static_cast<int>(cx), static_cast<int>(cy), 12, 4, gold);
            for (const float k : {0.0f, 4.5f, 9.0f}) {
                DrawTriangle(Vector2{cx + k + 1.5f, cy - 5.0f}, Vector2{cx + k, cy}, Vector2{cx + k + 3.0f, cy}, gold);
            }
        }
    }
}

std::string seat_title(const SeatController& controller) {
    if (controller.name.empty()) return controller.label;
    return controller.you ? controller.name + " (you)" : controller.name;
}

std::string side_name(const LocalMatch& match, const GameConfig& config, int team) {
    if (has_teams(config)) return "TEAM " + std::to_string(team + 1);
    std::string name = team >= 0 && team < kMaxPlayers ? match.controllers[team].name : std::string();
    if (name.empty()) return "PLAYER " + std::to_string(team + 1);
    for (char& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return name;
}

}  // namespace keyumi::client
