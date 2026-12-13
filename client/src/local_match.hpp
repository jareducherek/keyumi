// A match on this machine: who plays each seat, the session that runs it,
// what it records, and the table at its end.

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "controls.hpp"
#include "keyumi/game_state.hpp"
#include "keyumi/match.hpp"
#include "keyumi/netplay.hpp"
#include "keyumi/policy.hpp"
#include "keyumi/replay.hpp"
#include "keyumi/rollback.hpp"
#include "ladder.hpp"
#include "looks.hpp"
#include "online.hpp"
#include "replay_store.hpp"
#include "seat_spec.hpp"

namespace keyumi::client {

class Vfx;

inline constexpr double kTickSeconds = 1.0 / static_cast<double>(kTickRate);

// Beyond this the client gives up catching up rather than spiraling.
inline constexpr int kMaxCatchUpTicks = 5;

inline constexpr double kFightFlashSeconds = 0.5;

struct SeatController {
    bool human = true;
    Binding binding = Binding::MouseKeyboard;
    int gamepad = 0;
    // A "human" seat follows what is plugged in: later seats take their
    // gamepad when it is there, and the mouse seat also takes pad 1 when no
    // other seat has it, switching to whichever was used last.
    bool auto_binding = false;
    bool may_take_pad = false;
    std::unique_ptr<IPolicy> policy;
    std::string label;
    std::string help;  // for bots; humans are described by their binding
    // Online, the person playing the seat, shown in its place on the HUD and
    // the results; empty for bots and for everyone on this machine alone.
    std::string name;
    bool you = false;  // the person at this machine
};

// What the HUD and the results call a seat's player: their name online, with
// "(you)" for the one at this machine, or what plays it.
std::string seat_title(const SeatController& controller);

// What each seat did over a match, for the results.
struct SeatStats {
    int kills = 0;
    int deaths = 0;
    int damage = 0;  // dealt
    int taken = 0;
    int arrows = 0;  // fired
    int arrow_hits = 0;
    int swings = 0;
    int sword_hits = 0;
};

// The client's side of a match: who plays each seat, and the session that
// runs it. The match itself, rounds and score included, lives in the core
// (match.hpp) and advances only through a RollbackSession, so local play takes
// the same path online play does. With every seat local it never predicts.
struct LocalMatch {
    SeatSpecs specs;
    // The replay last saved, for a run in the log to point at.
    std::string saved_replay;
    // What saves have added to the replays folder since the session last
    // took account of it: each file, and a ruleset the first time one shares it.
    ReplayUsage saved;
    // The ticks of the run's splits so far, and what makes one: each target
    // broken in a trial, each stage cleared in a mission, each wave after
    // the first begun in Survival.
    enum class Splits : std::uint8_t { None, Targets, Stages, Waves };
    // The run this match logged, and the person's best on its board before
    // it, by their indices in the run log; -1 for none.
    int logged_run = -1;
    int best_before_run = -1;
    Splits splits_by = Splits::None;
    std::vector<int> splits;
    SeatController controllers[kMaxPlayers];
    // The look each seat's player picked, or none for the seat's own; seats
    // nobody picked for wear a look nobody else does where one is free.
    // Online, the lobby's members say instead.
    std::array<std::optional<PlayerLook>, kMaxPlayers> chosen_looks{};
    // What each seat wears in the match, chosen or not: its presentation's looks.
    std::array<PlayerLook, kMaxPlayers> looks = default_looks();
    // The match paused because a seat's gamepad went, rather than by a key.
    bool paused_for_pad = false;
    // Who plays rival seats, a seat spec; empty is the built-in bot at the
    // rules' rival_skill. A campaign mission can name one.
    std::string rival;
    int seats = 2;
    MatchRules rules;
    std::uint64_t seed = 1;
    std::unique_ptr<RollbackSession> session;
    // With --netsim, seat 1 plays on this side of a simulated connection and
    // every other seat on the far side, each side predicting the other, so
    // what online play feels like can be tried without a second machine.
    struct NetSim {
        explicit NetSim(LoopbackNetwork::Conditions conditions) : network(2, conditions, 1) {}
        LoopbackNetwork network;
        std::unique_ptr<NetSession> near;
        std::unique_ptr<NetSession> far;
    };
    std::optional<LoopbackNetwork::Conditions> netsim_conditions;
    std::unique_ptr<NetSim> netsim;
    // A match against other machines, once a lobby has started it.
    Online* online = nullptr;
    // Drawn behind the menu when no match is running.
    GameState backdrop;
    // The state before the last tick, which frames between ticks blend from.
    GameState drawn_previous;
    double fight_flash = 0.0;
    // Every match is recorded and written out when it ends or is left.
    bool record = true;
    ReplayRecorder recorder;
    // Frames before this are in the recording. A session that predicts only
    // knows a frame for certain once it is confirmed, so the replay follows
    // the confirmed frames rather than the ones on screen.
    std::uint32_t recorded_until = 0;
    // Counted from the same confirmed frames, so a guess that is later
    // undone never counts and every machine online agrees.
    SeatStats stats[kMaxPlayers];
    std::string mode_name;

    [[nodiscard]] bool playing_online() const { return online != nullptr && online->in_match(); }
    [[nodiscard]] bool running() const { return session != nullptr || netsim != nullptr || playing_online(); }
    // Pausing, stepping, and restarting only make sense with nobody else in it.
    [[nodiscard]] bool shared() const { return netsim != nullptr || online != nullptr; }
    // The session this side plays and draws.
    [[nodiscard]] const RollbackSession& live() const {
        if (playing_online()) return online->session().session();
        return netsim ? netsim->near->session() : *session;
    }
    // Hands changed numbers to a match on this machine, for the tuning panel
    // and F2: a session keeps its own copy of the rules, so a change to the
    // app's copy reaches the next tick only through here. Online matches
    // play the rules the lobby agreed on and are left alone.
    void use_config(const GameConfig& config) {
        if (session) session->set_config(config);
        if (netsim) {
            netsim->near->session().set_config(config);
            netsim->far->session().set_config(config);
        }
    }
    // Seats this machine plays, people and bots.
    [[nodiscard]] std::uint32_t local_seats() const {
        if (playing_online()) return online->setup().local_seats;
        return netsim ? 1u : (1u << seats) - 1u;
    }
    [[nodiscard]] const Match& now() const { return live().current(); }
    [[nodiscard]] const GameState& state() const { return running() ? now().game : backdrop; }
};

// Follows gamepads being plugged in, pulled out, and picked up. A seat whose
// gamepad goes in a match nobody else shares keeps it, to wait for it (see
// seat_without_pad); elsewhere it falls back to the keyboard.
void update_bindings(LocalMatch& match);

// A seat played on a gamepad that is no longer there, in a match nobody else
// shares, or -1.
int seat_without_pad(const LocalMatch& match);

// A connected gamepad no other seat plays on, whose A was pressed, takes
// `seat`; true when one did.
bool retake_seat(LocalMatch& match, int seat);

// A bot forgets the last round when a new one begins: the bots in `seats`,
// when two sides of a match start their rounds at different moments.
void reset_policies(LocalMatch& match, int round, std::uint32_t seats = 0xFFu);

// Starts a match with `specs` in its seats. They are taken by value, since
// the match keeps its own copy and a restart hands it back its own.
void start_match(LocalMatch& match, SeatSpecs specs, const Ladder& ladder, const GameConfig& config, Vfx& vfx);

void record_confirmed(LocalMatch& match);

// Beside config/ in a checkout; in a packaged copy, which writes nothing
// beside itself, beside the settings file.
std::string replays_directory();

// Writes the match recorded so far to replays/ and stops recording it.
// Returns a line for the status bar, empty when there was nothing to save.
std::string save_recording(LocalMatch& match);

// The table under the results banner: one row a seat.
void draw_results(const LocalMatch& match, const GameConfig& config);

// A side in a banner: a team, or a player, by name when they have one.
std::string side_name(const LocalMatch& match, const GameConfig& config, int team);

}  // namespace keyumi::client
