#include "keyumi/config_io.hpp"
#include "keyumi/lobby.hpp"

#include <algorithm>
#include <cmath>

#include "keyumi/version.hpp"
#include "wire.hpp"

namespace keyumi {
namespace {

constexpr std::uint8_t kMagic0 = 'K';
constexpr std::uint8_t kMagic1 = 'L';

enum Kind : std::uint8_t {
    kJoin = 1,
    kWelcome,
    kRefuse,
    kRoster,
    kChunkRequest,
    kChunk,
    kReady,
    kStart,
    kStarted,
    kAbandon,
    kProbe,
    kBeacon,
    kLeave,
    kClose,
};

constexpr std::size_t kChunkBytes = 1000;
constexpr double kResendMs = 200.0;
constexpr double kRosterMs = 250.0;
// A goodbye goes out this many times at once: nothing follows it to repeat
// it, and if every copy is lost the other side still gives up on silence.
constexpr int kGoodbyeCopies = 3;
// One beacon per prober this often, and no more than so many a second in all.
constexpr double kBeaconMs = 250.0;
constexpr int kBeaconsPerSecond = 32;
constexpr std::size_t kBeaconMemory = 32;
constexpr std::size_t kRemovedMemory = 16;

static_assert(kMaxRulesetBytes / kChunkBytes < 65536, "chunks are numbered in 16 bits");
// The biggest roster fits one datagram: its fixed fields, a title and a notice
// as long as a string can be, a full lobby with the longest names (four bytes
// a character at worst) at IPv4 addresses ("255.255.255.255:65535"), the echo
// of the guest's time, and the setup in words, as long as a string can be.
constexpr std::size_t kMemberBytes = 1 + 4 + 1 + 1 + 1 + (1 + 4 * kMaxNameLength) + (1 + 21) + 1 + 1 + 2;
static_assert(3 + 4 + 4 + 8 + 4 + (1 + 255) + 1 + 4 + (1 + 255) + 1 + 1 + kLobbyCapacity * kMemberBytes + 4 + 2 +
                      (1 + 255) <=
                  kMaxDatagram,
              "a full lobby's roster must fit in one datagram");

// A look's part or a seat on the wire: a byte, 255 for none.
std::uint32_t optional_byte(int value) { return value < 0 || value > 254 ? 255u : static_cast<std::uint32_t>(value); }
int from_optional_byte(std::uint32_t value) { return value == 255 ? -1 : static_cast<int>(value); }
// A round trip in milliseconds, 0xFFFF for none.
std::uint32_t optional_ms(int value) { return value < 0 ? 0xFFFFu : static_cast<std::uint32_t>(std::min(value, 0xFFFE)); }

// The setup in words travels as one string, its lines joined by line breaks,
// and is cleaned line by line as it is read, like any text from another peer.
std::vector<std::string> clean_summary(const std::vector<std::string>& lines) {
    std::vector<std::string> clean;
    for (const std::string& line : lines) {
        if (clean.size() >= kMaxSummaryLines) break;
        clean.push_back(detail::clean_text(line, kMaxSummaryLine));
    }
    return clean;
}

std::string join_summary(const std::vector<std::string>& lines) {
    std::string joined;
    for (const std::string& line : lines) joined += (joined.empty() ? "" : "\n") + line;
    return joined;
}

std::vector<std::string> split_summary(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t at = 0;
    while (at <= text.size() && !text.empty()) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        lines.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return clean_summary(lines);
}

struct Writer : detail::Writer {
    explicit Writer(std::uint8_t type) : detail::Writer(kMagic0, kMagic1, type) {}
};
using detail::Reader;

void write_members(Writer& out, const std::vector<LobbyMember>& members) {
    out.u8(static_cast<std::uint32_t>(members.size()));
    for (const LobbyMember& member : members) {
        out.u8(static_cast<std::uint32_t>(member.index));
        out.u32(member.seats);
        out.u8(member.ready ? 1 : 0);
        out.u8(member.holding ? 1 : 0);
        out.u8(member.wanted_seat < 0 ? 255u : static_cast<std::uint32_t>(member.wanted_seat));
        out.str(member.name);
        out.str(member.address);
        out.u8(optional_byte(member.kit));
        out.u8(optional_byte(member.hue));
        out.u16(optional_ms(member.round_trip_ms));
    }
}

bool read_members(Reader& in, std::vector<LobbyMember>& members) {
    std::uint32_t count = 0;
    if (!in.u8(count)) return false;
    std::vector<LobbyMember> read;
    for (std::uint32_t i = 0; i < count; ++i) {
        LobbyMember member;
        std::uint32_t index = 0, ready = 0, holding = 0, wanted = 0, kit = 0, hue = 0, trip = 0;
        if (!in.u8(index) || !in.u32(member.seats) || !in.u8(ready) || !in.u8(holding) || !in.u8(wanted) ||
            !in.str(member.name) || !in.str(member.address) || !in.u8(kit) || !in.u8(hue) || !in.u16(trip)) {
            return false;
        }
        member.kit = from_optional_byte(kit);
        member.hue = from_optional_byte(hue);
        member.round_trip_ms = trip == 0xFFFF ? -1 : static_cast<int>(trip);
        member.index = static_cast<int>(index);
        member.name = detail::clean_text(member.name, kMaxNameLength);
        member.ready = ready != 0;
        member.holding = holding != 0;
        member.wanted_seat = wanted == 255 ? -1 : static_cast<int>(wanted);
        read.push_back(std::move(member));
    }
    members = std::move(read);
    return true;
}

void write_setup(Writer& out, const MatchRules& rules, const RollbackOptions& options) {
    out.u32(static_cast<std::uint32_t>(rules.best_of));
    out.u32(static_cast<std::uint32_t>(rules.countdown_ticks));
    out.u32(static_cast<std::uint32_t>(rules.round_over_ticks));
    out.u32(static_cast<std::uint32_t>(options.input_delay));
    out.u32(static_cast<std::uint32_t>(options.max_prediction));
}

bool read_setup(Reader& in, MatchRules& rules, RollbackOptions& options) {
    std::uint32_t values[5] = {};
    for (std::uint32_t& value : values) {
        if (!in.u32(value)) return false;
    }
    rules.best_of = static_cast<std::int32_t>(values[0]);
    rules.countdown_ticks = static_cast<std::int32_t>(values[1]);
    rules.round_over_ticks = static_cast<std::int32_t>(values[2]);
    options.input_delay = static_cast<std::int32_t>(std::min<std::uint32_t>(values[3], kMaxInputDelay));
    options.max_prediction = static_cast<std::int32_t>(std::min<std::uint32_t>(values[4], kMaxPrediction));
    return true;
}

// Splits a numeric "a.b.c.d:port" into its address and port, and says whether
// the address is this machine's own (127.x.x.x) or none at all (0.0.0.0).
// False for anything else, such as a name or another transport's address.
bool split_ipv4(const std::string& text, std::string& ip, std::string& port, bool& local) {
    const auto colon = text.rfind(':');
    if (colon == std::string::npos) return false;
    ip = text.substr(0, colon);
    port = text.substr(colon + 1);
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (port.empty() || port.size() > 5 || !std::all_of(port.begin(), port.end(), digit) || std::stoul(port) > 65535) {
        return false;
    }
    std::uint32_t octets[4] = {};
    std::size_t at = 0;
    for (int part = 0; part < 4; ++part) {
        if (part > 0) {
            if (at >= ip.size() || ip[at] != '.') return false;
            ++at;
        }
        const std::size_t begin = at;
        std::uint32_t value = 0;
        while (at < ip.size() && digit(ip[at]) && at - begin < 3) {
            value = value * 10 + static_cast<std::uint32_t>(ip[at++] - '0');
        }
        if (at == begin || value > 255) return false;
        octets[part] = value;
    }
    if (at != ip.size()) return false;
    local = octets[0] == 127 || (octets[0] | octets[1] | octets[2] | octets[3]) == 0;
    return true;
}

}  // namespace

std::string lobby_member_address(const std::string& address, const std::string& host_address) {
    std::string ip, port, host_ip, host_port;
    bool local = false, host_local = false;
    if (!split_ipv4(address, ip, port, local) || !local) return address;
    if (!split_ipv4(host_address, host_ip, host_port, host_local)) return address;
    return host_ip + ":" + port;
}

RollbackOptions sane_options(RollbackOptions options) {
    options.input_delay = std::clamp(options.input_delay, 0, kMaxInputDelay);
    options.max_prediction = std::clamp(options.max_prediction, 0, kMaxPrediction);
    return options;
}

RollbackOptions lobby_options(const std::vector<int>& round_trips_ms, RollbackOptions base) {
    RollbackOptions chosen = sane_options(base);
    int longest = -1;
    for (const int trip : round_trips_ms) longest = std::max(longest, trip);
    if (longest < 0) return chosen;
    const double frame_ms = 1000.0 / static_cast<double>(kTickRate);
    const int one_way = static_cast<int>(std::ceil(static_cast<double>(longest) / 2.0 / frame_ms));
    chosen.input_delay = std::clamp(one_way - 1, 1, kMaxChosenDelay);
    return chosen;
}

bool is_lobby_datagram(const std::vector<std::uint8_t>& datagram) {
    return datagram.size() >= 3 && datagram[0] == kMagic0 && datagram[1] == kMagic1;
}

std::vector<std::uint8_t> lobby_probe() {
    Writer out(kProbe);
    out.u16(kLobbyProtocol);
    return out.bytes();
}

bool read_beacon(const std::vector<std::uint8_t>& datagram, LobbyBeacon& beacon) {
    if (!is_lobby_datagram(datagram) || datagram[2] != kBeacon) return false;
    Reader in(datagram);
    std::uint32_t protocol = 0, members = 0, open = 0, playing = 0;
    if (!in.u16(protocol) || protocol != kLobbyProtocol) return false;
    if (!in.str(beacon.host_name) || !in.str(beacon.title) || !in.u8(members) || !in.u8(open) || !in.u8(playing)) {
        return false;
    }
    beacon.host_name = detail::clean_text(beacon.host_name, kMaxNameLength);
    beacon.members = static_cast<int>(members);
    beacon.open_seats = static_cast<int>(open);
    beacon.playing = playing != 0;
    return true;
}

// ---------------------------------------------------------------------------
// Host
// ---------------------------------------------------------------------------

LobbyHost::LobbyHost(Transport& transport, const GameConfig& config, const MatchRules& rules, RollbackOptions options,
                     std::uint64_t seed, std::string name, std::string title)
    : transport_(transport),
      config_(config),
      rules_(rules),
      options_(options),
      seed_(seed),
      title_(std::move(title)),
      ruleset_(config_to_text(config)),
      ruleset_hash_(config.hash()) {
    LobbyMember host;
    host.index = 0;
    host.name = detail::clean_text(name, kMaxNameLength);
    if (host.name.empty()) host.name = "host";
    host.ready = true;
    members_.push_back(host);
    guests_.push_back(Guest{});
    assign_seats();
}

LobbyHost::~LobbyHost() { close(); }

void LobbyHost::close() {
    if (closed_) return;
    closed_ = true;
    const Writer out(kClose);
    for (std::size_t i = 1; i < guests_.size(); ++i) {
        for (int copy = 0; copy < kGoodbyeCopies; ++copy) transport_.send(guests_[i].peer, out.bytes());
    }
    guests_.resize(1);
    members_.resize(1);
    playing_ = false;
    countdown_until_ = 0.0;
}

void LobbyHost::assign_seats() {
    // Seats asked for first, in joining order; then the rest in joining
    // order, while the ruleset has seats.
    const int seats = config_.party_size();
    std::uint32_t taken = 0;
    for (LobbyMember& member : members_) member.seats = 0;
    for (LobbyMember& member : members_) {
        const int seat = member.wanted_seat;
        if (seat < 0 || seat >= seats || (taken & (1u << seat)) != 0) continue;
        member.seats = 1u << seat;
        taken |= member.seats;
    }
    int next = 0;
    for (LobbyMember& member : members_) {
        if (member.seats != 0) continue;
        while (next < seats && (taken & (1u << next)) != 0) ++next;
        if (next >= seats) break;
        member.seats = 1u << next;
        taken |= member.seats;
    }
}

void LobbyHost::want_seat(int seat) {
    members_[0].wanted_seat = seat;
    if (!playing_) assign_seats();
    roster_changed();
}

void LobbyHost::remove(int index, const std::string& reason) {
    for (std::size_t i = 1; i < members_.size(); ++i) {
        if (members_[i].index != index) continue;
        Writer out(kRefuse);
        out.str(reason);
        transport_.send(guests_[i].peer, out.bytes());
        if (removed_.size() >= kRemovedMemory) removed_.erase(removed_.begin());
        removed_.push_back(Removed{guests_[i].peer, reason});
        const std::string name = members_[i].name;
        drop(i, name + " was removed", name + " was removed");
        return;
    }
}

void LobbyHost::drop(std::size_t position, const std::string& notice, const std::string& match_notice) {
    // Indices are never reused, since a guest knows itself by its index.
    const bool in_match = playing_ && guests_[position].in_match;
    guests_.erase(guests_.begin() + static_cast<std::ptrdiff_t>(position));
    members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(position));
    if (in_match) {
        end_match(match_notice);
    } else {
        notice_ = notice;
        if (!playing_) assign_seats();
    }
    roster_changed();
}

void LobbyHost::begin_countdown(double now_ms, double length_ms) {
    countdown_until_ = now_ms + length_ms;
    roster_changed();
}

void LobbyHost::cancel_countdown() {
    if (countdown_until_ <= 0.0) return;
    countdown_until_ = 0.0;
    roster_changed();
}

double LobbyHost::countdown_left(double now_ms) const {
    return countdown_until_ > 0.0 ? std::max(0.0, countdown_until_ - now_ms) : 0.0;
}

int LobbyHost::open_seats() const {
    return std::max(0, config_.party_size() - static_cast<int>(members_.size()));
}

std::string LobbyHost::start_problem() const {
    // A guest is a member from its first knock, and is not ready until it has
    // fetched the rules, so nobody sits out a match for having joined just as
    // it started.
    for (std::size_t i = 0; i < members_.size(); ++i) {
        const LobbyMember& member = members_[i];
        if (!member.ready) {
            return "waiting for " + member.name + (guests_[i].joined ? " to fetch the rules" : " to join");
        }
        if (member.holding) return "waiting for " + member.name + " to be ready";
    }
    const int seats = config_.party_size();
    if (static_cast<int>(members_.size()) > seats) {
        return title_ + " seats " + std::to_string(seats) + "; " + std::to_string(members_.size()) +
               " are here: pick a mode with more seats, or remove someone";
    }
    return {};
}

bool LobbyHost::all_started() const {
    return std::all_of(guests_.begin() + 1, guests_.end(),
                       [](const Guest& guest) { return !guest.in_match || guest.started; });
}

void LobbyHost::set_ruleset(const GameConfig& config, std::string title) {
    if (playing_) end_match({});
    config_ = config;
    title_ = std::move(title);
    ruleset_ = config_to_text(config_);
    ruleset_hash_ = config_.hash();
    ++version_;
    for (std::size_t i = 1; i < members_.size(); ++i) members_[i].ready = false;
    assign_seats();
    roster_changed();
}

void LobbyHost::set_summary(std::vector<std::string> lines) {
    lines = clean_summary(lines);
    if (lines == summary_) return;
    summary_ = std::move(lines);
    roster_changed();
}

void LobbyHost::set_look(int kit, int hue) {
    LobbyMember& host = members_.front();
    if (host.kit == kit && host.hue == hue) return;
    host.kit = kit;
    host.hue = hue;
    roster_changed();
}

void LobbyHost::send_welcome(int position) {
    Writer out(kWelcome);
    out.u8(static_cast<std::uint32_t>(members_[static_cast<std::size_t>(position)].index));
    write_setup(out, rules_, options_);
    transport_.send(guests_[static_cast<std::size_t>(position)].peer, out.bytes());
}

void LobbyHost::send_roster(std::size_t position, double now_ms) {
    const Guest& guest = guests_[position];
    Writer out(kRoster);
    out.u32(roster_number_);
    out.u32(version_);
    out.u64(ruleset_hash_);
    out.u32(static_cast<std::uint32_t>(ruleset_.size()));
    out.str(title_);
    out.u8(playing_ ? 1 : 0);
    out.u32(match_);
    out.str(notice_);
    const double left = countdown_left(now_ms);
    out.u8(left > 0.0 ? static_cast<std::uint32_t>(left / 1000.0) + 1 : 0);
    write_members(out, members_);
    // The guest's own time back, and how long it waited here, so the guest
    // can tell the round trip from the time spent between the two sends.
    out.u32(guest.stamp);
    out.u16(guest.stamp == 0 ? 0u : static_cast<std::uint32_t>(std::clamp(now_ms - guest.stamp_at, 0.0, 65535.0)));
    out.str(join_summary(summary_));
    transport_.send(guest.peer, out.bytes());
}

void LobbyHost::send_start(int peer) {
    Writer out(kStart);
    out.u32(match_roster_);
    out.u32(match_);
    out.u32(version_);
    out.u64(match_seed_);
    write_members(out, members_);
    out.u8(static_cast<std::uint32_t>(match_options_.input_delay));
    out.u8(static_cast<std::uint32_t>(match_options_.max_prediction));
    transport_.send(peer, out.bytes());
}

bool LobbyHost::beacon_allowed(int peer, double now_ms) {
    if (now_ms - beacon_second_ >= 1000.0) {
        beacon_second_ = now_ms;
        beacons_this_second_ = 0;
    }
    if (beacons_this_second_ >= kBeaconsPerSecond) return false;
    const auto seen =
        std::find_if(beaconed_.begin(), beaconed_.end(), [&](const auto& entry) { return entry.first == peer; });
    if (seen != beaconed_.end()) {
        if (now_ms - seen->second < kBeaconMs) return false;
        seen->second = now_ms;
    } else {
        if (beaconed_.size() >= kBeaconMemory) {
            beaconed_.erase(std::min_element(beaconed_.begin(), beaconed_.end(),
                                             [](const auto& a, const auto& b) { return a.second < b.second; }));
        }
        beaconed_.emplace_back(peer, now_ms);
    }
    ++beacons_this_second_;
    return true;
}

void LobbyHost::receive(int from, const std::vector<std::uint8_t>& datagram, double now_ms) {
    if (!is_lobby_datagram(datagram)) return;
    Reader in(datagram);
    const std::uint8_t kind = datagram[2];
    // A closed lobby only says so, to anyone who missed it.
    if (closed_) {
        if (kind != kProbe && kind != kLeave) transport_.send(from, Writer(kClose).bytes());
        return;
    }
    const auto member_of = [&]() {
        for (std::size_t i = 1; i < guests_.size(); ++i) {
            if (guests_[i].peer == from) return static_cast<int>(i);
        }
        return -1;
    };
    const int member = member_of();
    if (member > 0) guests_[static_cast<std::size_t>(member)].heard_at = now_ms;
    // A removed guest that missed being told is told again.
    if (member <= 0 && kind != kProbe && kind != kLeave) {
        for (const Removed& gone : removed_) {
            if (gone.peer != from) continue;
            Writer out(kRefuse);
            out.str(gone.reason);
            transport_.send(from, out.bytes());
            return;
        }
    }

    switch (kind) {
        case kProbe: {
            if (!beacon_allowed(from, now_ms)) return;
            Writer out(kBeacon);
            out.u16(kLobbyProtocol);
            out.str(members_[0].name);
            out.str(title_);
            out.u8(static_cast<std::uint32_t>(members_.size()));
            out.u8(static_cast<std::uint32_t>(open_seats()));
            out.u8(playing_ ? 1 : 0);
            transport_.send(from, out.bytes());
            return;
        }
        case kJoin: {
            if (member > 0) {
                send_welcome(member);  // they missed it
                return;
            }
            // A join starts with the protocol and, from protocol 4 on, the
            // guest's version and build, so a mismatch can be named.
            std::uint32_t protocol = 0;
            std::uint64_t fingerprint = 0;
            std::string version, name;
            if (!in.u16(protocol)) return;
            const bool named = protocol >= 4;
            if (named && (!in.str(version) || !in.u64(fingerprint))) return;
            version = detail::clean_text(version, 40);
            const std::string host_version = kGameVersion;
            std::string refusal;
            if (protocol != kLobbyProtocol || fingerprint != build_fingerprint()) {
                if (!named) {
                    refusal = "The host runs Keyumi " + host_version + ", a newer version than yours; you both need "
                              "the same build.";
                } else if (version != host_version) {
                    refusal = "The host runs Keyumi " + host_version + "; you run " + version +
                              ". You both need the same build.";
                } else {
                    refusal = "The host runs a different build of Keyumi " + host_version +
                              " from yours; you both need the same build.";
                }
            } else if (!in.str(name)) {
                return;
            } else if (static_cast<int>(members_.size()) >= kLobbyCapacity) {
                refusal = "The host's lobby is full: it holds " + std::to_string(kLobbyCapacity) + ".";
            } else if (open_seats() <= 0) {
                // Let in, the guest would only sit out every match until the
                // host picked a bigger mode.
                const int seats = config_.party_size();
                const std::string full = seats == 1 ? " is for one player"
                                                    : " seats " + std::to_string(seats) + ", all taken";
                refusal = "No open seats: " + title_ + full + ". Ask the host to pick a mode with more seats.";
            }
            if (!refusal.empty()) {
                Writer out(kRefuse);
                out.str(refusal);
                transport_.send(from, out.bytes());
                return;
            }
            LobbyMember joined;
            joined.index = next_index_++;
            name = detail::clean_text(name, kMaxNameLength);
            joined.name = name.empty() ? "guest " + std::to_string(joined.index) : name;
            joined.address = transport_.address(from);
            members_.push_back(joined);
            guests_.push_back(Guest{from, now_ms, false, false, false});
            transport_.keep(from);
            // Someone joining during a match plays from the next one.
            if (!playing_) assign_seats();
            send_welcome(static_cast<int>(members_.size()) - 1);
            roster_changed();
            return;
        }
        case kChunkRequest: {
            std::uint32_t version = 0, count = 0;
            if (member <= 0 || !in.u32(version) || version != version_ || !in.u8(count)) return;
            for (std::uint32_t i = 0; i < count; ++i) {
                std::uint32_t chunk = 0;
                if (!in.u16(chunk)) return;
                const std::size_t begin = static_cast<std::size_t>(chunk) * kChunkBytes;
                if (begin >= ruleset_.size()) continue;
                const std::size_t size = std::min(kChunkBytes, ruleset_.size() - begin);
                Writer out(kChunk);
                out.u32(version_);
                out.u16(chunk);
                out.u16(static_cast<std::uint32_t>(size));
                out.raw(ruleset_.data() + begin, size);
                transport_.send(from, out.bytes());
            }
            return;
        }
        case kReady: {
            std::uint32_t version = 0, holding = 0, wanted = 0, stamp = 0, trip = 0, kit = 0, hue = 0;
            if (member <= 0 || !in.u32(version) || !in.u8(holding) || !in.u8(wanted) || !in.u32(stamp) ||
                !in.u16(trip) || !in.u8(kit) || !in.u8(hue)) {
                return;
            }
            LobbyMember& who = members_[static_cast<std::size_t>(member)];
            Guest& guest = guests_[static_cast<std::size_t>(member)];
            const bool ready = version == version_;
            const int seat = wanted == 255 ? -1 : static_cast<int>(wanted);
            const int new_kit = from_optional_byte(kit);
            const int new_hue = from_optional_byte(hue);
            if (who.ready != ready || who.holding != (holding != 0) || who.wanted_seat != seat || who.kit != new_kit ||
                who.hue != new_hue) {
                roster_changed();
            }
            who.ready = ready;
            who.holding = holding != 0;
            who.kit = new_kit;
            who.hue = new_hue;
            who.round_trip_ms = trip == 0xFFFF ? -1 : static_cast<int>(trip);
            guest.stamp = stamp;
            guest.stamp_at = now_ms;
            if (ready) guests_[static_cast<std::size_t>(member)].joined = true;
            if (who.wanted_seat != seat) {
                who.wanted_seat = seat;
                if (!playing_) assign_seats();
            }
            return;
        }
        case kStarted: {
            std::uint32_t match = 0;
            if (member > 0 && in.u32(match) && match == match_) guests_[static_cast<std::size_t>(member)].started = true;
            return;
        }
        case kAbandon: {
            std::uint32_t match = 0;
            std::string reason;
            if (member <= 0 || !in.u32(match) || !in.str(reason)) return;
            if (playing_ && match == match_ && guests_[static_cast<std::size_t>(member)].in_match) {
                end_match(members_[static_cast<std::size_t>(member)].name + "'s match failed: " + reason);
            }
            return;
        }
        case kLeave: {
            if (member <= 0) return;
            const std::string name = members_[static_cast<std::size_t>(member)].name;
            drop(static_cast<std::size_t>(member), name + " left", name + " left the match");
            return;
        }
        default: return;
    }
}

void LobbyHost::flush(double now_ms) {
    if (closed_) return;
    // Guests that went quiet are dropped, and a match they were in ends.
    for (std::size_t i = guests_.size(); i-- > 1;) {
        if (now_ms - guests_[i].heard_at < LobbyHost::kDropMs) continue;
        const std::string name = members_[i].name;
        drop(i, name + " left", name + " left the match");
    }
    if (now_ms - roster_sent_at_ < kRosterMs) return;
    roster_sent_at_ = now_ms;
    ++roster_number_;
    for (std::size_t i = 1; i < guests_.size(); ++i) {
        send_roster(i, now_ms);
        if (playing_ && guests_[i].in_match && !guests_[i].started) send_start(guests_[i].peer);
    }
}

LobbyStart LobbyHost::start(double now_ms) {
    if (closed_) return LobbyStart{};
    countdown_until_ = 0.0;
    if (playing_) end_match({});
    ++match_;
    match_seed_ = seed_ + 0x9e3779b97f4a7c15ULL * (match_ - 1);
    playing_ = true;
    notice_.clear();
    // Seats nobody took are the host's, for its bots to play.
    assign_seats();
    std::uint32_t taken = 0;
    for (std::size_t i = 1; i < members_.size(); ++i) taken |= members_[i].seats;
    const std::uint32_t every = (1u << config_.active_players()) - 1u;
    members_[0].seats = every & ~taken;
    for (std::size_t i = 1; i < guests_.size(); ++i) {
        guests_[i].in_match = true;
        guests_[i].started = false;
    }
    // The input delay the round trips call for, which every member takes
    // from the start.
    std::vector<int> trips;
    for (std::size_t i = 1; i < members_.size(); ++i) trips.push_back(members_[i].round_trip_ms);
    match_options_ = lobby_options(trips, options_);
    // The first roster of this match and its start go out together.
    ++roster_number_;
    match_roster_ = roster_number_;
    roster_sent_at_ = now_ms;
    for (std::size_t i = 1; i < guests_.size(); ++i) {
        send_roster(i, now_ms);
        send_start(guests_[i].peer);
    }

    LobbyStart setup;
    setup.match = match_;
    setup.title = title_;
    setup.config = config_;
    setup.rules = rules_;
    setup.options = match_options_;
    setup.seed = match_seed_;
    setup.local_seats = members_[0].seats;
    for (std::size_t i = 1; i < members_.size(); ++i) {
        setup.peers.push_back(NetPeer{guests_[i].peer, members_[i].seats, members_[i].index, members_[i].name});
    }
    return setup;
}

void LobbyHost::end_match(std::string notice) {
    playing_ = false;
    notice_ = std::move(notice);
    for (Guest& guest : guests_) guest.in_match = false;
    assign_seats();
    roster_changed();
}

// ---------------------------------------------------------------------------
// Guest
// ---------------------------------------------------------------------------

LobbyGuest::LobbyGuest(Transport& transport, int host_peer, std::string name)
    : transport_(transport), host_(host_peer), name_(std::move(name)) {
    // The host may have been found by a probe, as a stranger to the transport.
    transport_.keep(host_);
}

LobbyGuest::~LobbyGuest() { leave(); }

void LobbyGuest::leave() {
    if (left_) return;
    left_ = true;
    if (knocked_) {
        const Writer out(kLeave);
        for (int copy = 0; copy < kGoodbyeCopies; ++copy) transport_.send(host_, out.bytes());
    }
    if (stage_ != Stage::Refused && stage_ != Stage::Lost) {
        problem_ = "You left the lobby.";
        stage_ = Stage::Lost;
    }
}

double LobbyGuest::progress() const {
    if (have_.empty()) return 0.0;
    return static_cast<double>(std::count(have_.begin(), have_.end(), true)) / static_cast<double>(have_.size());
}

void LobbyGuest::abandon(std::string reason) {
    if (stage_ == Stage::Playing && abandon_.empty()) {
        abandon_ = reason.empty() ? "it could not go on" : std::move(reason);
        sent_at_ = -1e9;
    }
}

void LobbyGuest::receive(int from, const std::vector<std::uint8_t>& datagram, double now_ms) {
    if (from != host_ || !is_lobby_datagram(datagram)) return;
    if (stage_ == Stage::Refused || stage_ == Stage::Lost) return;
    heard_at_ = now_ms;
    Reader in(datagram);
    switch (datagram[2]) {
        case kWelcome: {
            if (stage_ != Stage::Joining) return;
            std::uint32_t index = 0;
            if (!in.u8(index) || !read_setup(in, start_.rules, start_.options)) return;
            index_ = static_cast<int>(index);
            // The roster that follows says what to fetch.
            stage_ = Stage::Downloading;
            sent_at_ = -1e9;
            return;
        }
        case kRefuse:
            // Shown as it came, so made fit to show, and never left blank.
            if (!in.str(problem_)) problem_.clear();
            problem_ = detail::clean_text(problem_, 200);
            if (problem_.empty()) problem_ = "The host would not let you in.";
            stage_ = Stage::Refused;
            return;
        case kClose:
            problem_ = "The host closed the lobby.";
            stage_ = Stage::Lost;
            return;
        case kRoster: {
            if (stage_ == Stage::Joining) return;
            std::uint32_t version = 0, size = 0, playing = 0, match = 0;
            std::uint64_t hash = 0;
            std::uint32_t countdown = 0, number = 0;
            std::string title, notice;
            std::vector<LobbyMember> members;
            if (!in.u32(number) || !in.u32(version) || !in.u64(hash) || !in.u32(size) || !in.str(title) ||
                !in.u8(playing) || !in.u32(match) || !in.str(notice) || !in.u8(countdown) || !read_members(in, members)) {
                return;
            }
            // Our time back, which times the round trip whatever order the
            // rosters come in, and the setup in words.
            std::uint32_t echo = 0, held = 0;
            std::string summary;
            if (in.u32(echo) && in.u16(held) && echo != 0) {
                const double trip = std::fmod(now_ms, 4294967296.0) - static_cast<double>(echo) - static_cast<double>(held);
                if (trip >= 0.0 && trip < 60000.0) {
                    round_trip_ = round_trip_ < 0.0 ? trip : round_trip_ + (trip - round_trip_) * 0.2;
                }
            }
            const bool summarized = in.str(summary);
            // Older than one already taken: the network delivered it late.
            if (number <= roster_number_ && roster_number_ != 0) return;
            if (summarized) summary_ = split_summary(summary);
            roster_number_ = number;
            countdown_ = static_cast<int>(countdown);
            title_ = std::move(title);
            notice_ = std::move(notice);
            members_ = std::move(members);
            host_playing_ = playing != 0;
            // The match this guest was in is over.
            if (stage_ == Stage::Playing && (!host_playing_ || match != start_.match)) {
                stage_ = Stage::Waiting;
                abandon_.clear();
                sent_at_ = -1e9;
            }
            if (stage_ == Stage::Playing) return;
            if (version == have_version_) {
                if (stage_ == Stage::Downloading) stage_ = Stage::Waiting;
                want_version_ = 0;
            } else if (version != want_version_) {
                begin_download(version, hash, size);
            }
            return;
        }
        case kChunk: {
            std::uint32_t version = 0, chunk = 0, size = 0;
            std::string bytes;
            if (stage_ != Stage::Downloading || !in.u32(version) || version != want_version_ || !in.u16(chunk) ||
                !in.u16(size) || !in.raw(bytes, size)) {
                return;
            }
            if (chunk >= chunks_.size()) return;
            chunks_[chunk] = std::move(bytes);
            have_[chunk] = true;
            if (std::all_of(have_.begin(), have_.end(), [](bool got) { return got; })) finish_download();
            return;
        }
        case kStart: {
            std::uint32_t roster = 0, match = 0, version = 0, delay = 0, prediction = 0;
            std::uint64_t seed = 0;
            std::vector<LobbyMember> members;
            if (!in.u32(roster) || !in.u32(match) || !in.u32(version) || !in.u64(seed) || !read_members(in, members) ||
                !in.u8(delay) || !in.u8(prediction)) {
                return;
            }
            if (stage_ == Stage::Playing && match == start_.match) {
                Writer out(kStarted);
                out.u32(match);
                transport_.send(host_, out.bytes());
                return;
            }
            // An old match's start, or one for rules this guest does not
            // have yet, which the host would not send.
            if (match <= start_.match || version != have_version_) return;
            if (stage_ != Stage::Waiting && stage_ != Stage::Playing) return;
            start_.peers.clear();
            start_.local_seats = 0;
            for (const LobbyMember& member : members) {
                if (member.index == index_) {
                    start_.local_seats = member.seats;
                    continue;
                }
                if (member.seats == 0) continue;
                // Only an address as the transport writes them: a name would
                // have to be looked up, which can stall the game for seconds.
                const std::string address = lobby_member_address(member.address, transport_.address(host_));
                const int peer = member.index == 0 ? host_ : transport_.add_peer_exact(address);
                if (peer < 0) {
                    problem_ = "The host listed " + member.name + " at \"" + detail::clean_text(address, 64) +
                               "\", which is not an address this machine can play with.";
                    stage_ = Stage::Refused;
                    return;
                }
                start_.peers.push_back(NetPeer{peer, member.seats, member.index, member.name});
            }
            start_.match = match;
            start_.seed = seed;
            start_.title = title_;
            // Within bounds whatever the host says, so a host that asks for
            // more than any match should take is told so, as a setup that
            // differs, rather than obeyed.
            start_.options = sane_options(RollbackOptions{static_cast<std::int32_t>(delay),
                                                          static_cast<std::int32_t>(prediction)});
            members_ = std::move(members);
            host_playing_ = true;
            abandon_.clear();
            stage_ = Stage::Playing;
            // Any roster from before this start is stale from now on.
            roster_number_ = std::max(roster_number_, roster);
            Writer out(kStarted);
            out.u32(match);
            transport_.send(host_, out.bytes());
            return;
        }
        default: return;
    }
}

void LobbyGuest::begin_download(std::uint32_t version, std::uint64_t hash, std::uint32_t size) {
    if (size > kMaxRulesetBytes) {
        problem_ = "The host's rules are too big to fetch: " + std::to_string(size / 1024) +
                   " KB, where a lobby takes " + std::to_string(kMaxRulesetBytes / 1024) +
                   " KB at most. You may need the same build.";
        stage_ = Stage::Refused;
        return;
    }
    want_version_ = version;
    ruleset_hash_ = hash;
    ruleset_size_ = size;
    const std::size_t count = (size + kChunkBytes - 1) / kChunkBytes;
    chunks_.assign(count, std::string());
    have_.assign(count, false);
    stage_ = Stage::Downloading;
    sent_at_ = -1e9;
    if (count == 0) finish_download();
}

void LobbyGuest::finish_download() {
    std::string text;
    for (const std::string& chunk : chunks_) text += chunk;
    GameConfig config;
    // The rules came from another machine: they may not name files to read.
    const ConfigParseResult result = config_apply_text(text, config, ConfigSource::Untrusted);
    if (!result.ok || config.hash() != ruleset_hash_) {
        problem_ = result.ok ? "The host's rules did not arrive intact; try joining again."
                             : "The host's rules could not be read (" + result.errors.front() + "); you may need the same build.";
        stage_ = Stage::Refused;
        return;
    }
    start_.config = config;
    have_version_ = want_version_;
    want_version_ = 0;
    stage_ = Stage::Waiting;
    sent_at_ = -1e9;
}

void LobbyGuest::send_ready(double now_ms) {
    Writer out(kReady);
    out.u32(have_version_);
    out.u8(holding_ ? 1 : 0);
    out.u8(optional_byte(wanted_seat_));
    // The time now, never 0, which means none; the host sends it back.
    out.u32(std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::fmod(now_ms, 4294967296.0))));
    out.u16(optional_ms(round_trip_ms()));
    out.u8(optional_byte(kit_));
    out.u8(optional_byte(hue_));
    transport_.send(host_, out.bytes());
}

void LobbyGuest::flush(double now_ms) {
    if (heard_at_ < 0.0) heard_at_ = now_ms;
    if (stage_ == Stage::Refused || stage_ == Stage::Lost) return;
    if (now_ms - heard_at_ > kTimeoutMs) {
        problem_ = stage_ == Stage::Joining
                       ? "No answer from the host in 8 seconds: check the address, and that the host is in its lobby."
                       : "Lost the host: nothing has come from it for 8 seconds.";
        stage_ = Stage::Lost;
        return;
    }
    if (now_ms - sent_at_ < kResendMs) return;
    sent_at_ = now_ms;
    knocked_ = true;
    // Whatever is sent doubles as the keepalive.
    switch (stage_) {
        case Stage::Joining: {
            Writer out(kJoin);
            out.u16(kLobbyProtocol);
            out.str(kGameVersion);
            out.u64(build_fingerprint());
            out.str(name_);
            transport_.send(host_, out.bytes());
            break;
        }
        case Stage::Downloading: {
            if (want_version_ == 0) {
                send_ready(now_ms);
                break;
            }
            Writer out(kChunkRequest);
            out.u32(want_version_);
            std::vector<std::uint32_t> missing;
            for (std::size_t i = 0; i < have_.size() && missing.size() < 16; ++i) {
                if (!have_[i]) missing.push_back(static_cast<std::uint32_t>(i));
            }
            out.u8(static_cast<std::uint32_t>(missing.size()));
            for (const std::uint32_t chunk : missing) out.u16(chunk);
            transport_.send(host_, out.bytes());
            break;
        }
        case Stage::Waiting: send_ready(now_ms); break;
        case Stage::Playing: {
            if (!abandon_.empty()) {
                Writer out(kAbandon);
                out.u32(start_.match);
                out.str(abandon_);
                transport_.send(host_, out.bytes());
                break;
            }
            Writer out(kStarted);
            out.u32(start_.match);
            transport_.send(host_, out.bytes());
            break;
        }
        default: break;
    }
}

}  // namespace keyumi
