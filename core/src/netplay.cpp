#include "keyumi/config_io.hpp"
#include "keyumi/netplay.hpp"

#include "keyumi/version.hpp"
#include "wire.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <string_view>

namespace keyumi {
namespace {

// Every datagram starts "KN", a type, and the match. Integers are little-endian.
constexpr std::uint8_t kMagic0 = 'K';
constexpr std::uint8_t kMagic1 = 'N';
constexpr std::uint8_t kHello = 1;
constexpr std::uint8_t kInputs = 2;
// Inputs per seat in one datagram; the rest follow in the next. Few enough
// that a peer playing every seat still fits its inputs, the time sync, and two
// hash reports in one datagram.
constexpr std::uint32_t kMaxInputsPerSeat = 48;
static_assert(3 + 6 * 4 + 2 + 1 + kMaxPlayers * (1 + 4 + 1 + kMaxInputsPerSeat * 5) + 1 + 2 * (4 + 8) <= kMaxDatagram,
              "an input datagram must fit in kMaxDatagram");
// Marks an echo field with nothing to echo yet.
constexpr std::uint32_t kNoEcho = 0xFFFFFFFFu;
constexpr double kFrameMs = 1000.0 / static_cast<double>(kTickRate);
// A hello is repeated this often until it is answered, not every frame: it is
// sent to whatever address the lobby gave, which might be anyone's.
constexpr double kHelloMs = 100.0;

std::uint32_t stamp(double now_ms) { return static_cast<std::uint32_t>(static_cast<std::uint64_t>(now_ms)); }

using detail::Reader;

// A session datagram, "KN" and its type.
struct Writer : detail::Writer {
    explicit Writer(std::uint8_t type) : detail::Writer(kMagic0, kMagic1, type) {}
};

std::uint32_t seats_known_until(const RollbackSession& session, std::uint32_t seats) {
    std::uint32_t until = std::numeric_limits<std::uint32_t>::max();
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if ((seats & (1u << seat)) != 0) until = std::min(until, session.known_until(seat));
    }
    return until;
}

// FNV-1a, for the build fingerprint.
struct Fingerprint {
    std::uint64_t value = 0xcbf29ce484222325ULL;
    void bytes(const void* data, std::size_t size) {
        const auto* at = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) value = (value ^ at[i]) * 0x100000001b3ULL;
    }
    void number(std::uint64_t number) {
        for (int i = 0; i < 8; ++i) {
            const auto byte = static_cast<unsigned char>(number >> (8 * i));
            bytes(&byte, 1);
        }
    }
    void text(const char* text) {
        const std::string_view view = text != nullptr ? text : "";
        number(view.size());
        bytes(view.data(), view.size());
    }
    void fields(const std::vector<ConfigField>& fields) {
        number(fields.size());
        for (const ConfigField& field : fields) {
            text(field.name);
            number(static_cast<std::uint64_t>(field.kind));
            for (const char* const* choice = field.choices; choice != nullptr && *choice != nullptr; ++choice) {
                text(*choice);
            }
        }
    }
};

}  // namespace

std::uint64_t build_fingerprint() {
    // Names and kinds rather than offsets or sizes, which differ between
    // compilers that play the same game.
    static const std::uint64_t fingerprint = [] {
        Fingerprint print;
        print.number(kSimVersion);
        print.number(kTickRate);
        print.number(kMaxPlayers);
        print.number(kMaxMonsters);
        print.number(kMaxArrows);
        print.fields(config_fields());
        print.fields(level_fields());
        print.fields(player_fields());
        print.fields(monster_fields());
        print.fields(ability_fields());
        return print.value;
    }();
    return fingerprint;
}

// ---------------------------------------------------------------------------
// NetSession
// ---------------------------------------------------------------------------

NetSession::NetSession(const GameConfig& config, const MatchRules& rules, std::uint64_t seed,
                       std::uint32_t local_seats, std::vector<NetPeer> peers, Transport& transport,
                       RollbackOptions options, std::uint32_t match)
    : session_(config, rules, seed, local_seats, options),
      transport_(transport),
      ruleset_hash_(config.hash()),
      seed_(seed),
      rules_(rules),
      match_(match) {
    for (const NetPeer& peer : peers) {
        PeerState state;
        state.peer = peer;
        peers_.push_back(state);
        transport_.keep(peer.id);
    }
}

bool NetSession::connected() const {
    return std::all_of(peers_.begin(), peers_.end(), [](const PeerState& peer) { return peer.heard; });
}

void NetSession::poll(double now_ms) {
    int from = 0;
    std::vector<std::uint8_t> datagram;
    while (transport_.receive(from, datagram)) receive(from, datagram, now_ms);
    flush(now_ms);
}

void NetSession::flush(double now_ms) {
    for (PeerState& peer : peers_) {
        // Silence is counted from the first poll, not from the epoch.
        if (peer.inputs_at < 0.0) peer.inputs_at = now_ms;
        update_sync(peer, now_ms);
        // Hello until they show they have heard it; inputs once we have
        // heard theirs, every poll, which doubles as the acknowledgement.
        if (!peer.acked && now_ms - peer.hello_at >= kHelloMs) {
            send_hello(peer);
            peer.hello_at = now_ms;
        }
        if (peer.heard) send_inputs(peer, now_ms);
        check_hashes(peer);
        check_link(peer, now_ms);
    }
}

void NetSession::check_link(const PeerState& peer, double now_ms) {
    // Their inputs arrive every frame once both hellos have crossed, so a gap
    // this long is a link that is down, or one that never came up: a firewall
    // or a network between the two can do that while both still reach the
    // lobby's host.
    if (now_ms - peer.inputs_at < kGiveUpMs) return;
    const std::string who = name_of(peer.peer);
    const std::string seconds = std::to_string(static_cast<int>(kGiveUpMs / 1000.0));
    if (!peer.acked) {
        fail(kNetUnreachable,
             "could not reach " + who + " at " + transport_.address(peer.peer.id) + " in " + seconds +
                 " seconds; a firewall may be in the way",
             peer.peer.id);
    } else {
        fail(kNetUnreachable, "lost touch with " + who + "; nothing has come from them for " + seconds + " seconds",
             peer.peer.id);
    }
}

std::string NetSession::name_of(const NetPeer& peer) const {
    return peer.name.empty() ? "peer " + std::to_string(peer.id) : peer.name;
}

void NetSession::update_sync(PeerState& peer, double now_ms) {
    if (peer.their_frame_at < 0.0) return;
    // Where they are now: where they said they were, plus the frames that
    // have passed since they said it, half a round trip of them in flight.
    const double in_flight = peer.round_trip > 0.0 ? peer.round_trip / 2.0 : 0.0;
    const double theirs = static_cast<double>(peer.their_frame) + (now_ms - peer.their_frame_at + in_flight) / kFrameMs;
    const double sample = static_cast<double>(session_.frame()) - theirs;
    peer.ahead += (sample - peer.ahead) * 0.1;
}

double NetSession::frames_ahead() const {
    double most = 0.0;
    for (const PeerState& peer : peers_) {
        if (peer.their_frame_at < 0.0) continue;
        // Each side's estimate carries the error of a lopsided link with the
        // opposite sign, so their difference halved cancels it.
        most = std::max(most, (peer.ahead - peer.their_ahead) / 2.0);
    }
    return most;
}

bool NetSession::should_wait() {
    if (frames_ahead() < 1.0 || session_.frame() < last_wait_ + kWaitSpacing) return false;
    last_wait_ = session_.frame();
    return true;
}

double NetSession::round_trip_ms(int peer) const {
    for (const PeerState& state : peers_) {
        if (state.peer.id == peer) return state.round_trip;
    }
    return -1.0;
}

int NetSession::quietest_peer(double now_ms) const {
    int quietest = -1;
    double longest = -1.0;
    for (const PeerState& peer : peers_) {
        const double silence = peer.inputs_at >= 0.0 ? now_ms - peer.inputs_at : 0.0;
        if (silence > longest) {
            longest = silence;
            quietest = peer.peer.id;
        }
    }
    return quietest;
}

double NetSession::silence_ms(double now_ms) const {
    double longest = 0.0;
    for (const PeerState& peer : peers_) {
        if (peer.inputs_at >= 0.0) longest = std::max(longest, now_ms - peer.inputs_at);
    }
    return longest;
}

std::vector<NetLink> NetSession::links(double now_ms) const {
    std::vector<NetLink> links;
    links.reserve(peers_.size());
    for (const PeerState& peer : peers_) {
        NetLink link;
        link.peer = peer.peer.id;
        link.member = peer.peer.member;
        link.name = peer.peer.name;
        link.connected = peer.heard;
        link.answering = peer.acked;
        link.silence_ms = peer.inputs_at >= 0.0 ? std::max(0.0, now_ms - peer.inputs_at) : 0.0;
        link.round_trip_ms = peer.round_trip;
        links.push_back(std::move(link));
    }
    return links;
}

void NetSession::send_hello(PeerState& peer) {
    Writer out(kHello);
    out.u32(match_);
    // The protocol and the build come first, and stay first in any later
    // protocol, so a peer on another can always be named.
    out.u16(kProtocol);
    out.str(kGameVersion);
    out.u64(build_fingerprint());
    out.u64(ruleset_hash_);
    out.u64(seed_);
    out.u32(static_cast<std::uint32_t>(rules_.best_of));
    out.u32(static_cast<std::uint32_t>(rules_.countdown_ticks));
    out.u32(static_cast<std::uint32_t>(rules_.round_over_ticks));
    out.u32(static_cast<std::uint32_t>(session_.options().input_delay));
    out.u32(static_cast<std::uint32_t>(session_.options().max_prediction));
    out.u32(session_.local_seats());
    transport_.send(peer.peer.id, out.bytes());
}

void NetSession::send_inputs(PeerState& peer, double now_ms) {
    Writer out(kInputs);
    out.u32(match_);
    out.u32(seats_known_until(session_, peer.peer.seats));
    // Time sync: where we are, when we sent this, their latest stamp back
    // with how long we held it, and how far ahead of them we think we are.
    out.u32(session_.frame());
    out.u32(stamp(now_ms));
    out.u32(peer.their_frame_at < 0.0 ? 0 : peer.their_stamp);
    out.u32(peer.their_frame_at < 0.0 ? kNoEcho : stamp(now_ms - peer.their_stamp_at));
    out.u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(peer.ahead * 100.0, -30000.0, 30000.0))));

    std::vector<int> seats;
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if ((session_.local_seats() & (1u << seat)) != 0) seats.push_back(seat);
    }
    out.u8(static_cast<std::uint32_t>(seats.size()));
    for (const int seat : seats) {
        const std::uint32_t until = session_.known_until(seat);
        const std::uint32_t start = std::min(peer.acknowledged, until);
        const std::uint32_t count = std::min(until - start, kMaxInputsPerSeat);
        out.u8(static_cast<std::uint32_t>(seat));
        out.u32(start);
        out.u8(count);
        for (std::uint32_t i = 0; i < count; ++i) out.input(session_.local_input(seat, start + i));
    }

    // The two latest confirmed frames on the hash schedule.
    std::uint32_t last = session_.confirmed_frame();
    last = std::min(last, session_.frame());
    std::vector<std::pair<std::uint32_t, std::uint64_t>> reports;
    for (std::uint32_t frame = last / kHashInterval * kHashInterval; reports.size() < 2; frame -= kHashInterval) {
        std::uint64_t hash = 0;
        if (session_.confirmed_hash(frame, hash)) reports.emplace_back(frame, hash);
        if (frame < kHashInterval) break;
    }
    out.u8(static_cast<std::uint32_t>(reports.size()));
    for (const auto& [frame, hash] : reports) {
        out.u32(frame);
        out.u64(hash);
    }
    transport_.send(peer.peer.id, out.bytes());
}

void NetSession::receive(int from, const std::vector<std::uint8_t>& datagram, double now_ms) {
    if (datagram.size() < 3 || datagram[0] != kMagic0 || datagram[1] != kMagic1) return;
    const auto found = std::find_if(peers_.begin(), peers_.end(), [&](const PeerState& peer) { return peer.peer.id == from; });
    if (found == peers_.end()) return;
    PeerState& peer = *found;
    Reader in(datagram);
    std::uint32_t match = 0;
    if (!in.u32(match) || match != match_) return;

    if (datagram[2] == kHello) {
        std::uint32_t protocol = 0, best_of = 0, countdown = 0, round_over = 0, delay = 0, prediction = 0, seats = 0;
        std::uint64_t fingerprint = 0, ruleset = 0, seed = 0;
        std::string version;
        if (!in.u16(protocol)) return;
        // Later protocols keep the build next, so a peer on one is named by it.
        if (protocol != kProtocol) {
            const bool named = protocol >= 3 && in.str(version);
            const std::string what = named ? "build (Keyumi " + detail::clean_text(version, 40) + ")"
                                           : "protocol version " + std::to_string(protocol);
            if (problem_ == NetProblem::None) {
                mismatch_ = named ? NetMismatch::Build : NetMismatch::Protocol;
                if (named) problem_version_ = detail::clean_text(version, 40);
            }
            fail(NetProblem::SetupMismatch, "peer " + std::to_string(from) + " has a different " + what, from);
            return;
        }
        if (!in.str(version) || !in.u64(fingerprint) || !in.u64(ruleset) || !in.u64(seed) || !in.u32(best_of) ||
            !in.u32(countdown) || !in.u32(round_over) || !in.u32(delay) || !in.u32(prediction) || !in.u32(seats)) {
            return;
        }
        std::string mismatch;
        NetMismatch code = NetMismatch::None;
        if (fingerprint != build_fingerprint()) {
            mismatch = "build (Keyumi " + detail::clean_text(version, 40) + ")";
            code = NetMismatch::Build;
        } else if (ruleset != ruleset_hash_) {
            mismatch = "ruleset";
            code = NetMismatch::Ruleset;
        } else if (seed != seed_) {
            mismatch = "seed";
            code = NetMismatch::Seed;
        } else if (static_cast<std::int32_t>(best_of) != rules_.best_of ||
                   static_cast<std::int32_t>(countdown) != rules_.countdown_ticks ||
                   static_cast<std::int32_t>(round_over) != rules_.round_over_ticks) {
            mismatch = "match rules";
            code = NetMismatch::MatchRules;
        } else if (static_cast<std::int32_t>(delay) != session_.options().input_delay ||
                   static_cast<std::int32_t>(prediction) != session_.options().max_prediction) {
            mismatch = "input delay";
            code = NetMismatch::InputDelay;
        } else if (seats != peer.peer.seats) {
            mismatch = "seats";
            code = NetMismatch::Seats;
        }
        if (code != NetMismatch::None) {
            if (problem_ == NetProblem::None) {
                mismatch_ = code;
                if (code == NetMismatch::Build) problem_version_ = detail::clean_text(version, 40);
            }
            fail(NetProblem::SetupMismatch, "peer " + std::to_string(from) + " has a different " + mismatch, from);
            return;
        }
        peer.heard = true;
        return;
    }

    if (datagram[2] != kInputs || !peer.heard) return;
    peer.acked = true;
    peer.inputs_at = now_ms;
    std::uint32_t acknowledged = 0, frame = 0, sent = 0, echo = 0, held = 0, ahead = 0, seat_count = 0;
    if (!in.u32(acknowledged) || !in.u32(frame) || !in.u32(sent) || !in.u32(echo) || !in.u32(held) ||
        !in.u16(ahead) || !in.u8(seat_count)) {
        return;
    }
    // A datagram that arrives late or out of order says nothing newer.
    if (peer.their_frame_at < 0.0 || frame >= peer.their_frame) {
        peer.their_frame = frame;
        peer.their_frame_at = now_ms;
        peer.their_stamp = sent;
        peer.their_stamp_at = now_ms;
        peer.their_ahead = static_cast<double>(static_cast<std::int16_t>(static_cast<std::uint16_t>(ahead))) / 100.0;
    }
    if (held != kNoEcho) {
        const auto trip = static_cast<std::int32_t>(stamp(now_ms) - echo - held);
        if (trip >= 0 && trip < 10000) {
            const double sample = static_cast<double>(trip);
            peer.round_trip = peer.round_trip < 0.0 ? sample : peer.round_trip + (sample - peer.round_trip) * 0.125;
        }
    }
    if (acknowledged != std::numeric_limits<std::uint32_t>::max()) {
        peer.acknowledged = std::max(peer.acknowledged, acknowledged);
    }
    for (std::uint32_t block = 0; block < seat_count; ++block) {
        std::uint32_t seat = 0, start = 0, count = 0;
        if (!in.u8(seat) || !in.u32(start) || !in.u8(count)) return;
        const bool theirs = seat < kMaxPlayers && (peer.peer.seats & (1u << seat)) != 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            PlayerInput input;
            if (!in.input(input)) return;
            sanitize_input(input);
            if (theirs) session_.add_remote_input(static_cast<int>(seat), start + i, input);
        }
    }
    std::uint32_t report_count = 0;
    if (!in.u8(report_count)) return;
    for (std::uint32_t i = 0; i < report_count; ++i) {
        std::uint32_t reported = 0;
        std::uint64_t hash = 0;
        if (!in.u32(reported) || !in.u64(hash)) return;
        const bool known = std::any_of(peer.hashes.begin(), peer.hashes.end(),
                                       [&](const auto& entry) { return entry.first == reported; });
        if (!known && peer.hashes.size() < 16) peer.hashes.emplace_back(reported, hash);
    }
}

void NetSession::check_hashes(PeerState& peer) {
    auto& hashes = peer.hashes;
    for (auto entry = hashes.begin(); entry != hashes.end();) {
        std::uint64_t mine = 0;
        if (session_.confirmed_hash(entry->first, mine)) {
            if (mine != entry->second) {
                fail(NetProblem::Desync,
                     "frame " + std::to_string(entry->first) + " differs from peer " + std::to_string(peer.peer.id),
                     peer.peer.id);
            }
            entry = hashes.erase(entry);
        } else if (entry->first + 2 * kHashInterval < session_.confirmed_frame() && entry->first < session_.frame()) {
            entry = hashes.erase(entry);  // too old to check any more
        } else {
            ++entry;
        }
    }
}

void NetSession::fail(NetProblem problem, const std::string& detail, int peer) {
    if (problem_ != NetProblem::None) return;
    problem_ = problem;
    problem_detail_ = detail;
    problem_peer_ = peer;
}

// ---------------------------------------------------------------------------
// LoopbackNetwork
// ---------------------------------------------------------------------------

LoopbackNetwork::LoopbackNetwork(int peers, Conditions conditions, std::uint64_t seed) : conditions_(conditions) {
    rng_.seed(seed);
    endpoints_.reserve(static_cast<std::size_t>(peers));
    for (int id = 0; id < peers; ++id) endpoints_.emplace_back(*this, id);
    links_.resize(endpoints_.size() * endpoints_.size());
}

void LoopbackNetwork::set_link(int from, int to, Conditions conditions) {
    Link& chosen = link(from, to);
    chosen.own = true;
    chosen.conditions = conditions;
}

void LoopbackNetwork::partition(int a, int b, bool cut) {
    link(a, b).cut = cut;
    link(b, a).cut = cut;
}

Transport& LoopbackNetwork::endpoint(int peer) { return endpoints_[static_cast<std::size_t>(peer)]; }

void LoopbackNetwork::advance(double milliseconds) { now_ += milliseconds; }

double LoopbackNetwork::chance() { return static_cast<double>(rng_.next_u32()) / 4294967296.0; }

void LoopbackNetwork::Endpoint::send(int peer, const std::vector<std::uint8_t>& datagram) {
    LoopbackNetwork& net = network_;
    if (peer < 0 || peer >= static_cast<int>(net.endpoints_.size())) return;
    ++net.sent_;
    const Link& link = net.link(id_, peer);
    if (link.cut) {
        ++net.dropped_;
        return;
    }
    const Conditions& conditions = link.own ? link.conditions : net.conditions_;
    if (net.chance() < conditions.loss) {
        ++net.dropped_;
        return;
    }
    const int copies = net.chance() < conditions.duplicate ? 2 : 1;
    for (int copy = 0; copy < copies; ++copy) {
        const double delay = conditions.latency_ms + conditions.jitter_ms * net.chance();
        net.in_flight_.push_back(Datagram{net.now_ + delay, id_, peer, datagram});
    }
}

int LoopbackNetwork::Endpoint::add_peer(const std::string& address) {
    if (address.rfind("loop:", 0) != 0) return -1;
    const int peer = std::atoi(address.c_str() + 5);
    return peer >= 0 && peer < static_cast<int>(network_.endpoints_.size()) ? peer : -1;
}

bool LoopbackNetwork::Endpoint::receive(int& peer, std::vector<std::uint8_t>& datagram) {
    auto& flight = network_.in_flight_;
    auto next = flight.end();
    for (auto it = flight.begin(); it != flight.end(); ++it) {
        if (it->to != id_ || it->arrives > network_.now_) continue;
        if (next == flight.end() || it->arrives < next->arrives) next = it;
    }
    if (next == flight.end()) return false;
    peer = next->from;
    datagram = std::move(next->bytes);
    flight.erase(next);
    return true;
}

}  // namespace keyumi
