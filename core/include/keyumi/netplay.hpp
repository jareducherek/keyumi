// Netplay: a rollback session played between peers over an unreliable link.
//
// Peers form a mesh. Each one owns some seats, players or bots, and sends
// those seats' inputs to every other peer; each input packet repeats every
// input the receiver has not acknowledged yet, so a lost packet costs nothing
// but the time until the next one. Nothing is sent reliably and nothing has to
// arrive in order, which suits UDP, Steam's networking, or anything else that
// moves datagrams: a Transport is the only thing a real network has to provide.
//
// Before any input moves, peers trade a hello carrying the protocol version,
// the build, the ruleset hash, the seed, the match rules, and the input delay.
// A peer whose setup differs is refused, since the two could never agree.
// During play, peers also trade the hash of confirmed frames now and then, so
// a desync, which would mean a determinism bug or a tampered client, is caught
// on the frame it can first be seen rather than when someone notices. A peer
// that never answers, or goes quiet, is given up on after a few seconds rather
// than waited on forever.
//
// LoopbackNetwork is a fake network inside one process, with latency, jitter,
// loss, and duplication, overall or link by link, and links that can be cut,
// for tests and for feeling a connection's lag locally.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "keyumi/rng.hpp"
#include "keyumi/rollback.hpp"

namespace keyumi {

// The most a datagram holds: nothing this protocol sends is bigger, and a
// transport may drop or cut short anything that is.
inline constexpr std::size_t kMaxDatagram = 2048;

// Unreliable, unordered datagrams between numbered peers. A datagram from
// anyone the transport has not seen before arrives under a new number, which
// is how a lobby meets the peers that join it.
class Transport {
public:
    virtual ~Transport() = default;
    virtual void send(int peer, const std::vector<std::uint8_t>& datagram) = 0;
    // The next datagram waiting and who sent it, or false when none is.
    virtual bool receive(int& peer, std::vector<std::uint8_t>& datagram) = 0;
    // Where a peer is, in a form another peer can pass to add_peer.
    [[nodiscard]] virtual std::string address(int peer) const = 0;
    // The number for a peer at `address`, given one if it is new, or -1 when
    // the address means nothing to this transport.
    virtual int add_peer(const std::string& address) = 0;
    // Like add_peer, but only for an address written exactly as address()
    // writes it: nothing is looked up, which could block, so it suits an
    // address another peer sent.
    virtual int add_peer_exact(const std::string& address) { return add_peer(address); }
    // Holds on to a peer's number for good. A transport may hand the number of
    // a stranger, someone who only ever sent to it, to the next stranger once
    // it has been quiet a while; whoever reads the datagrams keeps the ones it
    // lets in. Peers from add_peer are always kept.
    virtual void keep(int /*peer*/) {}
};

// Another peer in the match and the seats it plays.
struct NetPeer {
    int id = 0;
    std::uint32_t seats = 0;
    int member = -1;      // its index in the lobby, or -1 outside one
    std::string name{};   // what to call it in a problem; "peer N" when empty
};

enum class NetProblem : std::uint8_t {
    None = 0,
    SetupMismatch,  // a peer is playing a different ruleset, seed, rules, or build
    Desync,         // a confirmed frame hashed differently on another peer
    // A peer never answered, or its inputs stopped for NetSession::kGiveUpMs:
    // the link between the two is down, whatever the lobby's links say. The
    // detail names the peer and says which, in words a player can be shown.
    Unreachable,
};

// The same, by the name it had before it was one of NetProblem's own.
inline constexpr NetProblem kNetUnreachable = NetProblem::Unreachable;

// What differed, for NetProblem::SetupMismatch, so a client can say it in
// its own words rather than read them out of problem_detail().
enum class NetMismatch : std::uint8_t {
    None = 0,
    Protocol,    // an older or newer protocol, too far apart to say more
    Build,       // another build of the game: see NetSession::problem_version()
    Ruleset,
    Seed,
    MatchRules,  // best of, the countdown, or the pause after a round
    InputDelay,  // the input delay or how far ahead each side predicts
    Seats,
};

// Every button the game has; any other bit in PlayerInput::buttons is noise.
inline constexpr std::uint8_t kAllButtons =
    static_cast<std::uint8_t>(kButtonSwing | kButtonShoot | kButtonDash | kButtonJump);

// Makes an input one a real controller could give: each move axis in
// {-1, 0, 1}, and no buttons the game does not have. Inputs from outside, from
// another peer or a file, go through this, so a modified client can neither
// move at analog angles nor press what does not exist.
inline void sanitize_input(PlayerInput& input) {
    input.move_x = static_cast<std::int8_t>(std::clamp<int>(input.move_x, -1, 1));
    input.move_y = static_cast<std::int8_t>(std::clamp<int>(input.move_y, -1, 1));
    input.buttons = static_cast<std::uint8_t>(input.buttons & kAllButtons);
}

// This build's simulation as a number: kSimVersion, the core's fixed sizes,
// and every ruleset field's name, kind, and choices, hashed. Builds with
// different ones would play the same match differently or could not read each
// other's rulesets, so lobbies and sessions refuse each other on it; version
// strings only name the builds to the player.
std::uint64_t build_fingerprint();

// How the link to one peer stands, for showing who is lagging or out of reach.
struct NetLink {
    int peer = -1;
    int member = -1;              // as in NetPeer
    std::string name;
    bool connected = false;       // their hello arrived, and matches
    bool answering = false;       // they have heard ours: their inputs arrive
    double silence_ms = 0.0;      // since their inputs last arrived, or since the session began
    double round_trip_ms = -1.0;  // smoothed, or negative before one is known
};

class NetSession {
public:
    static constexpr std::uint16_t kProtocol = 3;
    // Confirmed frames are hashed and compared this often.
    static constexpr std::uint32_t kHashInterval = 30;
    // A peer whose inputs have not arrived for this long, or never have since
    // the session began, is given up on: the session fails with
    // NetProblem::Unreachable. A lobby drops a silent member after as long
    // (LobbyHost::kDropMs), so nobody waits on anyone for longer than this.
    static constexpr double kGiveUpMs = 8000.0;

    NetSession(const GameConfig& config, const MatchRules& rules, std::uint64_t seed, std::uint32_t local_seats,
               std::vector<NetPeer> peers, Transport& transport, RollbackOptions options = {},
               std::uint32_t match = 0);

    // Reads every datagram waiting, then sends each peer what it still needs.
    // Call once per frame, before and after advancing. `now_ms` is any
    // steadily increasing clock in milliseconds; it only times the link.
    void poll(double now_ms);

    // Datagrams that are not this session's, such as a lobby's, are handed
    // here by whoever owns the transport rather than read by poll().
    void receive(int from, const std::vector<std::uint8_t>& datagram, double now_ms);
    // Sends without reading, for a caller that reads the transport itself.
    void flush(double now_ms);

    // True once every peer has said hello with the same setup.
    [[nodiscard]] bool connected() const;

    // Sanitized as a remote one would be, so every peer plays the same input.
    void add_local_input(int seat, PlayerInput input) {
        sanitize_input(input);
        session_.add_local_input(seat, input);
    }
    [[nodiscard]] bool can_advance() const { return connected() && problem_ == NetProblem::None && session_.can_advance(); }
    bool advance() { return session_.advance(); }

    [[nodiscard]] RollbackSession& session() { return session_; }
    [[nodiscard]] const RollbackSession& session() const { return session_; }

    [[nodiscard]] NetProblem problem() const { return problem_; }
    [[nodiscard]] const std::string& problem_detail() const { return problem_detail_; }
    // For a SetupMismatch, what differed, and for a Build or Protocol one the
    // version the other peer named, cleaned for showing; empty when it named none.
    [[nodiscard]] NetMismatch mismatch() const { return mismatch_; }
    [[nodiscard]] const std::string& problem_version() const { return problem_version_; }
    // The peer the problem is with, or -1.
    [[nodiscard]] int problem_peer() const { return problem_peer_; }

    // ---- Time sync ----------------------------------------------------------
    //
    // Two machines never run at exactly the same speed, and they never start
    // on exactly the same instant, so left alone one drifts ahead, predicts
    // more and more, and spends its time rolling back and stalling. Each peer
    // reports the frame it is on; from that and the round trip, each side
    // estimates how many frames ahead of the others it is, and the two
    // estimates are traded so latency that differs each way cancels out.

    // Frames this peer is ahead of the furthest-behind peer, smoothed.
    [[nodiscard]] double frames_ahead() const;
    // True when skipping this frame's advance would bring the peers back in
    // step. Asks for at most one skipped frame in kWaitSpacing.
    bool should_wait();
    static constexpr std::uint32_t kWaitSpacing = 8;

    // Smoothed round trip to a peer, or a negative number before one is known.
    [[nodiscard]] double round_trip_ms(int peer) const;
    // Milliseconds since the quietest peer's inputs last arrived, or since the
    // session began for one whose inputs never have. At kGiveUpMs the session
    // gives up on it, so kGiveUpMs minus this is how long it has left.
    [[nodiscard]] double silence_ms(double now_ms) const;
    // That peer, or -1 with no peers.
    [[nodiscard]] int quietest_peer(double now_ms) const;
    // Every peer's link, in the order the session was given them.
    [[nodiscard]] std::vector<NetLink> links(double now_ms) const;

private:
    struct PeerState {
        NetPeer peer;
        bool heard = false;   // their hello arrived and matches
        bool acked = false;   // they have heard ours: an input packet came from them
        std::uint32_t acknowledged = 0;  // they have our inputs before this frame
        std::vector<std::pair<std::uint32_t, std::uint64_t>> hashes;  // theirs, not yet checked

        double inputs_at = -1.0;         // when their inputs last arrived, or the first poll
        double hello_at = -1e9;          // when ours was last sent
        std::uint32_t their_stamp = 0;   // the send time on their latest datagram
        double their_stamp_at = 0.0;     // when that datagram arrived here
        double round_trip = -1.0;
        std::uint32_t their_frame = 0;   // the frame they were on when they sent it
        double their_frame_at = -1.0;
        double ahead = 0.0;              // our estimate of how far ahead of them we are
        double their_ahead = 0.0;        // theirs, of how far ahead of us they are
    };

    void send_hello(PeerState& peer);
    void send_inputs(PeerState& peer, double now_ms);
    void update_sync(PeerState& peer, double now_ms);
    void check_hashes(PeerState& peer);
    void check_link(const PeerState& peer, double now_ms);
    void fail(NetProblem problem, const std::string& detail, int peer);
    [[nodiscard]] std::string name_of(const NetPeer& peer) const;

    RollbackSession session_;
    Transport& transport_;
    std::vector<PeerState> peers_;
    std::uint64_t ruleset_hash_ = 0;
    std::uint64_t seed_ = 0;
    MatchRules rules_;
    // Every datagram carries the match it belongs to, so one that arrives
    // after its match has given way to the next is ignored.
    std::uint32_t match_ = 0;
    NetProblem problem_ = NetProblem::None;
    std::string problem_detail_;
    NetMismatch mismatch_ = NetMismatch::None;
    std::string problem_version_;
    int problem_peer_ = -1;
    std::uint32_t last_wait_ = 0;
};

// A fake network for one process: every peer gets a Transport, and datagrams
// between them are delayed, reordered, dropped, or duplicated as the
// conditions say. Time only moves when advance() is called, so a test runs as
// fast as the machine allows and the same seed gives the same network.
class LoopbackNetwork {
public:
    struct Conditions {
        double latency_ms = 0.0;  // one way
        double jitter_ms = 0.0;   // added to the latency, uniformly up to this much
        double loss = 0.0;        // chance a datagram never arrives
        double duplicate = 0.0;   // chance it arrives twice
    };

    LoopbackNetwork(int peers, Conditions conditions, std::uint64_t seed);

    Transport& endpoint(int peer);
    void advance(double milliseconds);
    void set_conditions(Conditions conditions) { conditions_ = conditions; }
    // Conditions for datagrams from one endpoint to another, in place of the
    // network's own: one bad link among good ones.
    void set_link(int from, int to, Conditions conditions);
    // Cuts the link between two endpoints both ways, or mends it. While it is
    // cut, everything sent between the two is lost and the rest of the network
    // carries on, as a firewall between two machines would have it.
    void partition(int a, int b, bool cut = true);
    [[nodiscard]] double now() const { return now_; }
    [[nodiscard]] std::uint64_t sent() const { return sent_; }
    [[nodiscard]] std::uint64_t dropped() const { return dropped_; }

private:
    struct Datagram {
        double arrives = 0.0;
        int from = 0;
        int to = 0;
        std::vector<std::uint8_t> bytes;
    };

    class Endpoint final : public Transport {
    public:
        Endpoint(LoopbackNetwork& network, int id) : network_(network), id_(id) {}
        void send(int peer, const std::vector<std::uint8_t>& datagram) override;
        bool receive(int& peer, std::vector<std::uint8_t>& datagram) override;
        // Loopback peers are their own numbers: "loop:2" is endpoint 2.
        [[nodiscard]] std::string address(int peer) const override { return "loop:" + std::to_string(peer); }
        int add_peer(const std::string& address) override;

    private:
        LoopbackNetwork& network_;
        int id_;
    };

    struct Link {
        bool own = false;  // has conditions of its own rather than the network's
        bool cut = false;
        Conditions conditions;
    };

    double chance();
    Link& link(int from, int to) {
        return links_[static_cast<std::size_t>(from) * endpoints_.size() + static_cast<std::size_t>(to)];
    }

    Conditions conditions_;
    std::vector<Link> links_;  // from * peers + to
    Rng rng_;
    double now_ = 0.0;
    std::vector<Endpoint> endpoints_;
    std::vector<Datagram> in_flight_;
    std::uint64_t sent_ = 0;
    std::uint64_t dropped_ = 0;
};

}  // namespace keyumi
