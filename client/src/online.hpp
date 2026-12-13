// Playing over a network: a lobby that lasts, and the matches played from it.
//
// Online owns the socket and hands each datagram to whichever of the lobby
// and the match it belongs to. A guest either joins an address or searches
// the local network for hosts. The host picks the mode and starts each match;
// when one ends everyone is back in the lobby, where the host can pick another
// mode, or the host starts a rematch straight from the results. Each match
// gets a fresh NetSession; seats nobody joined are the host's bots.

#pragma once

#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <vector>

#include "keyumi/lobby.hpp"
#include "keyumi/netplay.hpp"
#include "keyumi/udp.hpp"

namespace keyumi::client {

// What the online screens show: searching for hosts, looking up or knocking
// at one, the lobby, a match, or a failure. The lobby has its phase, and a
// guest its own stage of joining; the client reads only this, worked out
// from both in one place (online_screen), so it never pieces the two
// together itself.
enum class OnlineScreen : std::uint8_t {
    Searching,   // a guest looking for hosts on the local network
    Resolving,   // a guest looking up the host's name
    Connecting,  // a guest knocking at a host that has not answered yet
    Lobby,       // in the lobby between matches
    Playing,     // a match is on
    Failed,      // see Online::problem()
};

// A match's failure in a sentence that names who it was with (`who`) and
// says what to do about it. Everyone reads the host's account, so the host's
// says whose it was.
std::string describe_net_problem(NetProblem problem, NetMismatch mismatch, const std::string& version,
                                 const std::string& who, const std::string& detail, bool hosting);

// The seat a member plays in person: the one it asked for when it has it,
// else its first that is not a rival's. Any others, which only the host has,
// are its bots. Every machine works this out alike from the same members.
int player_seat(const LobbyMember& member, const GameConfig& config);

class Online {
public:
    enum class Phase : std::uint8_t {
        Searching,  // a guest looking for hosts on the local network
        Lobby,      // in the lobby, between matches
        Playing,    // a match is on: see session()
        Failed,     // see problem()
    };

    // Hosts `config` on `port`.
    bool host(std::uint16_t port, const GameConfig& config, const MatchRules& rules, std::uint64_t seed,
              const std::string& name, const std::string& title, std::string& error);
    // Joins a host by address, or searches the local network with "lan" or "".
    // A name rather than a numeric address is looked up on a thread of its
    // own, since that can take seconds: see resolving().
    bool join(const std::string& address, const std::string& name, std::string& error);
    // Says goodbye, so the others notice at once rather than after a silence:
    // a guest leaves, a host closes the lobby. Nothing is sent afterwards.
    void leave();

    // Reads and sends; call once a frame, in the lobby and in a match. A new
    // match begins here, so call it where a session may be replaced.
    void update(double now_ms);
    // Sends the match's inputs without reading, between updates.
    void flush(double now_ms);

    // ---- Searching ----------------------------------------------------------
    // Hosts that answered lately; one that stops answering drops off the list
    // kForgetHostMs later.
    [[nodiscard]] const std::vector<LobbyBeacon>& hosts_found() const { return found_; }
    void choose(int index);
    static constexpr double kForgetHostMs = 3000.0;

    // ---- Joining ------------------------------------------------------------
    // Still looking up the name of the host to knock at, and for how long.
    [[nodiscard]] bool resolving() const { return lookup_.valid(); }
    [[nodiscard]] double resolving_ms(double now_ms) const;
    // The address knocked at, as it was typed or found.
    [[nodiscard]] const std::string& target() const { return target_; }
    // How long it has knocked; it gives up at kKnockMs.
    [[nodiscard]] double knocking_ms(double now_ms) const;
    static constexpr double kKnockMs = LobbyGuest::kTimeoutMs;

    // ---- The lobby ----------------------------------------------------------
    [[nodiscard]] bool hosting() const { return host_ != nullptr; }
    [[nodiscard]] const std::vector<LobbyMember>& members() const;
    // This machine's member index, 0 for the host.
    [[nodiscard]] int index() const;
    // The host picks what the next match plays, and says it in words for the
    // guests. Scrolling through modes or arenas changes it many times a
    // second, and each change has every guest fetch the rules again, so it
    // is sent only once it has stood still for kModeSettleMs, or at once when
    // the host starts.
    void set_mode(const GameConfig& config, const std::string& title, const std::vector<std::string>& summary,
                  double now_ms);
    static constexpr double kModeSettleMs = 300.0;
    [[nodiscard]] bool can_start() const;
    // Counts down to a match, or a rematch from the results; the match
    // starts when the count ends, unless someone leaves or stops being ready.
    void start(double now_ms);
    void cancel_start();
    // The host counts down by itself once this many guests are ready, for
    // trying matches out without anyone at the keys; 0 never does.
    void autostart(int guests) { autostart_ = guests; }
    // Seconds left on the count before a match, for host and guests; 0 when
    // there is none.
    [[nodiscard]] int countdown(double now_ms) const;
    // This member's seat request (-1 for any).
    void want_seat(int seat);
    [[nodiscard]] int wanted_seat() const;
    // A guest says it is ready, or not; the host cannot start until every
    // guest is ready and has the rules. A guest starts out not ready.
    void set_ready(bool ready);
    // Has said it is ready; the host always is.
    [[nodiscard]] bool says_ready() const { return host_ != nullptr || !hold_; }
    // This member's look, as LobbyMember carries it.
    void set_look(int kit, int hue);
    // The host removes a guest, by member index.
    void remove(int index);
    // The host sends everyone back to the lobby, saying why.
    void end_match(const std::string& notice);
    // What the lobby is doing, in a line.
    [[nodiscard]] std::string status() const;
    // The last thing the host told everyone: who left, how a match ended.
    [[nodiscard]] std::string notice() const;
    [[nodiscard]] std::uint16_t port() const { return transport_.port(); }
    // What is being played, or will be next.
    [[nodiscard]] std::string title() const;
    // Its rules, or null for a guest still fetching them.
    [[nodiscard]] const GameConfig* next_config() const;
    // The host's setup in words, a line a choice.
    [[nodiscard]] std::vector<std::string> summary() const;
    // Where friends find this host: this machine's local addresses, the
    // likeliest first, looked up every few seconds rather than every frame.
    [[nodiscard]] const std::vector<std::string>& addresses() const { return addresses_; }

    // ---- The match ----------------------------------------------------------
    [[nodiscard]] Phase phase() const { return phase_; }
    // What the screens show; see OnlineScreen.
    [[nodiscard]] OnlineScreen screen() const;
    // Whether a match was ever begun. The last one stays readable after it
    // ends, until the next replaces it.
    [[nodiscard]] bool in_match() const { return session_ != nullptr; }
    // Counts up with each match begun.
    [[nodiscard]] std::uint32_t match_number() const { return setup_ ? setup_->match : 0; }
    [[nodiscard]] NetSession& session() { return *session_; }
    [[nodiscard]] const NetSession& session() const { return *session_; }
    [[nodiscard]] const LobbyStart& setup() const { return *setup_; }
    // The member who plays `seat` in the match, as it began, or null for a
    // seat nobody took.
    [[nodiscard]] const LobbyMember* member_at(int seat) const;
    // Everyone in the lobby as the match began.
    [[nodiscard]] const std::vector<LobbyMember>& match_members() const { return match_members_; }
    [[nodiscard]] const std::string& problem() const { return problem_; }
    void fail(const std::string& problem);
    // Who the match has heard least from lately, by name, and for how long;
    // 0 ms when there is nobody to wait for.
    [[nodiscard]] double quietest(double now_ms, std::string& name) const;
    // The match keeps stalling while it waits on someone, or this machine's
    // sends keep failing: worth a word to the player, as the stutter's cause.
    [[nodiscard]] bool connection_poor() const { return poor_ || transport_.sends_failing(); }
    [[nodiscard]] bool sends_failing() const { return transport_.sends_failing(); }

private:
    void make_guest(int peer);
    void apply_mode();
    void begin_match(const LobbyStart& setup);
    // A match's failure, in a sentence that names who it was with.
    [[nodiscard]] std::string describe_problem() const;
    [[nodiscard]] std::string peer_name(int peer) const;

    UdpTransport transport_;
    Phase phase_ = Phase::Lobby;
    std::string name_;
    std::unique_ptr<LobbyHost> host_;
    std::unique_ptr<LobbyGuest> guest_;
    std::vector<LobbyBeacon> found_;
    std::vector<double> found_at_;  // when each host found last answered
    double probed_at_ = -1e9;
    std::string target_;
    double knock_started_ = -1.0;
    // The host's name being looked up, as "a.b.c.d:port" or empty for none.
    // The lookup's thread fills it in whenever it is done, and is never
    // waited for: leaving while it runs just lets the answer go unread.
    std::future<std::string> lookup_;
    double lookup_started_ = -1.0;
    // A guest's readiness and look, kept here too, so that a guest made later,
    // from a host found by searching, has them from its first word.
    bool hold_ = true;
    int kit_ = -1;
    int hue_ = -1;
    int autostart_ = 0;
    // A mode the host picked that has not stood still long enough to send.
    bool mode_pending_ = false;
    double mode_changed_at_ = 0.0;
    GameConfig pending_config_;
    std::string pending_title_;
    std::vector<std::string> pending_summary_;
    std::vector<std::string> addresses_;
    double addresses_at_ = -1e9;
    // The setup outlives the session that refers to its config.
    std::unique_ptr<LobbyStart> setup_;
    std::unique_ptr<NetSession> session_;
    std::vector<LobbyMember> match_members_;
    // Time lately spent stalled, fading over a couple of seconds, so that a
    // stall now and then is forgiven and a link that keeps stalling is not.
    double stalled_ms_ = 0.0;
    double updated_at_ = -1.0;
    bool poor_ = false;
    std::string problem_;
};

// The screen for a lobby in `phase`, looking a name up or not, and with a
// guest at `stage` (null for none, as for the host or a search).
OnlineScreen online_screen(Online::Phase phase, bool resolving, const LobbyGuest::Stage* stage);

}  // namespace keyumi::client
