// The lobby: how peers find each other and agree on each match they play.
//
// One peer hosts. Guests send a join and are given a member index; the host
// keeps everyone posted with the roster: who is in, which seats they play,
// what is being played next, and whether a match is on. The host picks the
// ruleset, and every guest fetches it as text in chunks, so a guest plays
// exactly the host's rules whether or not it has the same files, and checks
// the text against the host's hash. When everyone has it the host starts a
// match: every member builds a NetSession from the same setup and connects to
// every other member directly. Seats no guest took are played by the host's
// bots.
//
// The lobby outlives its matches. When one ends, the host sends everyone back
// to the lobby, may pick another ruleset, which everyone fetches again, and
// starts the next match, or starts a rematch straight from the results. A
// campaign is the same thing driven by a script: one ruleset after another.
// Matches are numbered, and each NetSession is told its number, so nothing
// from one match leaks into the next.
//
// The lobby only speaks in datagrams through a Transport, like NetSession,
// and shares the socket with it: lobby datagrams start "KL", session ones
// "KN", and whoever owns the transport hands each to the right one. Nothing
// is reliable; everything repeats until it is acknowledged, except a goodbye,
// a guest leaving or the host closing, which is sent a few times at once since
// nothing comes after it. Silence ends things too, only later.
//
// A guest's join carries its build, and the host refuses one that would not
// play the same game (see build_fingerprint), naming both versions. It also
// refuses a guest the ruleset has no seat for, rather than let one in to wait
// for a seat that never comes.
//
// Besides what decides the match, members trade what only shows: each one's
// look, which the renderer dresses its seats in and the simulation never sees;
// how long a round trip to the host takes, measured by the host echoing the
// time on each guest's latest ready; and, from the host, the match's setup in
// words, so guests see what the host picked. The round trips also set each
// match's input delay, which its start carries (see lobby_options).
//
// A host also answers probes, so a guest on the same network can find it
// without knowing its address: see lobby_probe.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "keyumi/config.hpp"
#include "keyumi/match.hpp"
#include "keyumi/netplay.hpp"
#include "keyumi/rollback.hpp"

namespace keyumi {

inline constexpr std::uint16_t kLobbyProtocol = 6;
inline constexpr std::uint16_t kDefaultPort = 47820;
// Members a lobby holds, the host included; a ruleset may seat fewer.
inline constexpr int kLobbyCapacity = kMaxPlayers;
// The most characters of a member's name anyone sees: the host cuts a joining
// guest's name to this, without control characters or line breaks, so a full
// lobby's roster fits one datagram and every name fits the screen.
inline constexpr std::size_t kMaxNameLength = 20;
// The biggest ruleset a guest fetches. A ruleset is a fixed-size GameConfig
// whose text is under 20 KB, so this leaves room for growth while refusing a
// size that could only be a fault or mischief, such as a host announcing
// gigabytes for every guest to set aside.
inline constexpr std::uint32_t kMaxRulesetBytes = 1u << 20;

// True for a datagram a lobby or a probe should read.
bool is_lobby_datagram(const std::vector<std::uint8_t>& datagram);

// Where a guest finds a member that the host lists at `address`, given where
// the guest finds the host. A member on the host's own machine that joined by
// loopback is listed at 127.0.0.1, which means this machine to whoever reads
// it, so it is found at the host's address instead, on its own port. Any other
// address, and any that is not numeric IPv4, comes back unchanged.
std::string lobby_member_address(const std::string& address, const std::string& host_address);

struct LobbyMember {
    int index = 0;            // 0 is the host, guests numbered as they join and never reused
    std::string name;
    std::uint32_t seats = 0;  // none when the ruleset seats fewer than are here
    std::string address;      // as the host sees it; empty for the host
    bool ready = false;       // has the current ruleset
    bool holding = false;     // has asked the host to wait before starting: not ready
    int wanted_seat = -1;     // the seat this member asked for, or -1 for any
    // The outfit and colour this member picked, or -1 for whatever its seat
    // wears. Only drawn: a client checks them against what it can show.
    int kit = -1;
    int hue = -1;
    // A round trip between this member and the host, as the member measured
    // it, or -1 before it has, and for the host.
    int round_trip_ms = -1;
};

// The most input delay and prediction a match plays with, in frames. A guest
// takes what the host's start says only within these, and a host keeps to
// them too, so everyone plays with the same options: more delay than this is
// worse than the stutter it saves, and more prediction is rollbacks too long
// to simulate in a frame.
inline constexpr int kMaxInputDelay = 8;
inline constexpr int kMaxPrediction = 8;
RollbackOptions sane_options(RollbackOptions options);

// A match's input delay and prediction, from the round trips guests measured
// to the host, in milliseconds (-1 for one not measured yet), and the host's
// own options. The delay covers the longest trip one way, less a frame, since
// a frame or so of prediction is all but free: 1 frame on a local network, 3
// at 120 ms, and no more than kMaxChosenDelay, past which prediction takes
// over. With no trip measured it is the host's own. Prediction is the host's.
inline constexpr int kMaxChosenDelay = 6;
RollbackOptions lobby_options(const std::vector<int>& round_trips_ms, RollbackOptions base);

// The most lines of a setup in words, and characters in each.
inline constexpr std::size_t kMaxSummaryLines = 8;
inline constexpr std::size_t kMaxSummaryLine = 40;

// Everything a member needs to play one match the lobby agreed on.
struct LobbyStart {
    std::uint32_t match = 0;  // 1 for the lobby's first match, and so on
    std::string title;
    GameConfig config;
    MatchRules rules;
    RollbackOptions options;
    std::uint64_t seed = 0;
    std::uint32_t local_seats = 0;
    std::vector<NetPeer> peers;  // in this transport's numbering
};

class LobbyHost {
public:
    // A guest not heard from for this long is dropped, and a match it is in
    // ends.
    static constexpr double kDropMs = 8000.0;

    // The transport must outlive the lobby, which says goodbye through it.
    LobbyHost(Transport& transport, const GameConfig& config, const MatchRules& rules, RollbackOptions options,
              std::uint64_t seed, std::string name, std::string title);
    // Closes the lobby, if close() has not.
    ~LobbyHost();
    LobbyHost(const LobbyHost&) = delete;
    LobbyHost& operator=(const LobbyHost&) = delete;

    void receive(int from, const std::vector<std::uint8_t>& datagram, double now_ms);
    void flush(double now_ms);

    // What the next match plays. Ends a match being played; every guest
    // fetches the new ruleset before the next can start.
    void set_ruleset(const GameConfig& config, std::string title);
    [[nodiscard]] const GameConfig& config() const { return config_; }
    [[nodiscard]] const std::string& title() const { return title_; }
    // The setup in words, a line for each choice ("Arena: Pillars"), for
    // guests to read. Lines past kMaxSummaryLines, and characters past
    // kMaxSummaryLine, are dropped.
    void set_summary(std::vector<std::string> lines);
    [[nodiscard]] const std::vector<std::string>& summary() const { return summary_; }
    // The host's own look, as in LobbyMember.
    void set_look(int kit, int hue);

    [[nodiscard]] const std::vector<LobbyMember>& members() const { return members_; }
    // Seats the ruleset has that no member is in.
    [[nodiscard]] int open_seats() const;
    // The seat the host would like, or -1 for any; a guest asks for its own.
    // Seats are given to whoever asked for them, in joining order, and the
    // rest go round in joining order. In a mode with teams a seat is a team.
    void want_seat(int seat);
    // Removes a guest, telling it why. A match it was in ends.
    void remove(int index, const std::string& reason);
    // A short count before a match starts, which every member sees.
    void begin_countdown(double now_ms, double length_ms = 3000.0);
    void cancel_countdown();
    [[nodiscard]] bool counting_down() const { return countdown_until_ > 0.0; }
    // Milliseconds left on the count, 0 when it is done or there is none.
    [[nodiscard]] double countdown_left(double now_ms) const;
    // Why a match cannot start yet, or empty when it can.
    [[nodiscard]] std::string start_problem() const;
    [[nodiscard]] bool can_start() const { return start_problem().empty(); }
    // Starts a match, ending any being played: seats are final, and the
    // guests are told to begin. Returns the host's own setup.
    LobbyStart start(double now_ms);
    // Sends everyone back to the lobby, saying why to whoever reads notice().
    void end_match(std::string notice);
    [[nodiscard]] bool playing() const { return playing_; }
    [[nodiscard]] std::uint32_t match() const { return match_; }
    // Every guest in the match has acknowledged its start.
    [[nodiscard]] bool all_started() const;
    // The last thing everyone should know: who left, why a match ended.
    [[nodiscard]] const std::string& notice() const { return notice_; }
    // Tells every guest the lobby is closing, so they leave at once rather
    // than after kDropMs of silence, and lets them go. Nothing more is sent
    // or taken afterwards.
    void close();
    [[nodiscard]] bool closed() const { return closed_; }

private:
    struct Guest {
        int peer = -1;
        double heard_at = 0.0;
        bool in_match = false;  // was a member when the match started
        bool started = false;   // has acknowledged it
        bool joined = false;    // has had a ruleset; until then it is still joining
        // The time on its latest ready, in its own clock, and when that ready
        // came, which the roster sends back for it to time the round trip.
        std::uint32_t stamp = 0;
        double stamp_at = 0.0;
    };
    // A guest the host removed, told why again whenever it is heard from, in
    // case it missed being told.
    struct Removed {
        int peer = -1;
        std::string reason;
    };

    void drop(std::size_t position, const std::string& notice, const std::string& match_notice);
    bool beacon_allowed(int peer, double now_ms);
    void assign_seats();
    void send_welcome(int position);
    void send_roster(std::size_t position, double now_ms);
    void send_start(int peer);
    void roster_changed() { roster_sent_at_ = -1e9; }

    Transport& transport_;
    GameConfig config_;
    MatchRules rules_;
    RollbackOptions options_;
    std::uint64_t seed_ = 0;
    std::string title_;
    std::vector<std::string> summary_;
    std::string ruleset_;
    std::uint64_t ruleset_hash_ = 0;
    std::uint32_t version_ = 1;  // of the ruleset; a guest is ready when it has this one
    std::vector<LobbyMember> members_;
    std::vector<Guest> guests_;  // alongside members_; entry 0 is the host's and unused
    int next_index_ = 1;
    double roster_sent_at_ = -1e9;
    // Rosters are numbered, so one that arrives after a newer one (the
    // network may reorder them) is known to be stale.
    std::uint32_t roster_number_ = 0;
    // The roster the current match started with: a start carries its number,
    // so a guest knows any roster before it is stale.
    std::uint32_t match_roster_ = 0;
    std::uint32_t match_ = 0;
    std::uint64_t match_seed_ = 0;
    RollbackOptions match_options_;  // the current match's, from the round trips at its start
    bool playing_ = false;
    std::string notice_;
    double countdown_until_ = 0.0;
    std::vector<Removed> removed_;  // the latest few
    // Beacons sent lately, to ration them: a probe is a few bytes and a beacon
    // a few hundred, so unrationed the host could be used to flood someone.
    std::vector<std::pair<int, double>> beaconed_;
    double beacon_second_ = -1e9;
    int beacons_this_second_ = 0;
    bool closed_ = false;
};

class LobbyGuest {
public:
    enum class Stage : std::uint8_t {
        Joining,      // knocking until the host answers
        Downloading,  // fetching the host's ruleset
        Waiting,      // has the ruleset, waiting for the host to start a match
        Playing,      // a match is on: take start()
        Refused,      // the host said no, or its ruleset is unreadable; see problem()
        Lost,         // the host went quiet or closed the lobby, or leave() was called; see problem()
    };

    // The transport must outlive the guest, which says goodbye through it.
    LobbyGuest(Transport& transport, int host_peer, std::string name);
    // Leaves the lobby, if leave() has not.
    ~LobbyGuest();
    LobbyGuest(const LobbyGuest&) = delete;
    LobbyGuest& operator=(const LobbyGuest&) = delete;

    void receive(int from, const std::vector<std::uint8_t>& datagram, double now_ms);
    void flush(double now_ms);

    // Tells the host this member's match cannot go on, a desync say; the
    // host sends everyone back to the lobby.
    void abandon(std::string reason);
    // Tells the host this member is going, so it is dropped at once, and a
    // match it is in ends, rather than after kDropMs of silence. The stage
    // becomes Lost and nothing more is sent.
    void leave();
    // Asks the host to wait before starting, or says it may go ahead: a
    // client may show it as not being ready, or being ready.
    void hold(bool holding) { holding_ = holding; }
    [[nodiscard]] bool holding() const { return holding_; }
    // Asks for a seat, or -1 for any.
    void want_seat(int seat) { wanted_seat_ = seat; }
    [[nodiscard]] int wanted_seat() const { return wanted_seat_; }
    // This member's look, as in LobbyMember; the host passes it on.
    void set_look(int kit, int hue) {
        kit_ = kit;
        hue_ = hue;
    }
    // A round trip to the host, smoothed, or -1 before one is timed.
    [[nodiscard]] int round_trip_ms() const { return round_trip_ < 0.0 ? -1 : static_cast<int>(round_trip_ + 0.5); }
    // The host's setup in words, as LobbyHost::set_summary gave it.
    [[nodiscard]] const std::vector<std::string>& summary() const { return summary_; }
    // Seconds before the host's match starts, while it counts down; else 0.
    [[nodiscard]] int countdown() const { return countdown_; }

    [[nodiscard]] Stage stage() const { return stage_; }
    [[nodiscard]] const std::string& problem() const { return problem_; }
    [[nodiscard]] const std::vector<LobbyMember>& members() const { return members_; }
    [[nodiscard]] int index() const { return index_; }
    // What the host is playing or will play next.
    [[nodiscard]] const std::string& title() const { return title_; }
    // The host's ruleset, once it has arrived.
    [[nodiscard]] const GameConfig& config() const { return start_.config; }
    [[nodiscard]] bool has_ruleset() const { return have_version_ != 0; }
    // A match is on that this guest is not in, having joined during it.
    [[nodiscard]] bool host_playing() const { return host_playing_; }
    [[nodiscard]] const std::string& notice() const { return notice_; }
    // Fraction of the ruleset downloaded.
    [[nodiscard]] double progress() const;
    // The match this guest is in, valid while the stage is Playing.
    [[nodiscard]] const LobbyStart& start() const { return start_; }

    static constexpr double kTimeoutMs = 8000.0;

private:
    void begin_download(std::uint32_t version, std::uint64_t hash, std::uint32_t size);
    void finish_download();
    void send_ready(double now_ms);

    Transport& transport_;
    int host_ = -1;
    std::string name_;
    Stage stage_ = Stage::Joining;
    std::string problem_;
    int index_ = -1;
    std::string title_;
    std::string notice_;
    std::vector<LobbyMember> members_;
    bool host_playing_ = false;
    LobbyStart start_;
    std::uint32_t have_version_ = 0;  // of the ruleset in start_.config
    std::uint32_t want_version_ = 0;  // being fetched
    std::uint64_t ruleset_hash_ = 0;
    std::uint32_t ruleset_size_ = 0;
    std::vector<std::string> chunks_;
    std::vector<bool> have_;
    std::string abandon_;  // why, while telling the host
    std::uint32_t roster_number_ = 0;  // of the newest roster taken
    std::vector<std::string> summary_;
    bool holding_ = false;
    int wanted_seat_ = -1;
    int kit_ = -1;
    int hue_ = -1;
    double round_trip_ = -1.0;
    int countdown_ = 0;
    double sent_at_ = -1e9;
    double heard_at_ = -1.0;
    bool knocked_ = false;  // has sent the host something
    bool left_ = false;
};

// Finding hosts on the local network: a probe is broadcast, and every host
// that hears it answers with what it is hosting.
struct LobbyBeacon {
    int peer = -1;          // in the searching transport's numbering
    std::string address;
    std::string host_name;
    std::string title;      // the mode being hosted
    int members = 0;
    int open_seats = 0;
    bool playing = false;   // a match is on; joiners wait for the next
};

std::vector<std::uint8_t> lobby_probe();
// Reads a host's answer to a probe; false for any other datagram.
bool read_beacon(const std::vector<std::uint8_t>& datagram, LobbyBeacon& beacon);

}  // namespace keyumi
