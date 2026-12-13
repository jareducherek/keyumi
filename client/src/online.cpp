#include "online.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

namespace keyumi::client {
namespace {

// How likely friends on this network reach this machine at an address: a
// home router's range first, then the other private ranges, then anything
// public, then the shared range some VPNs hand out, and last a link-local
// address, which no router passes on.
int address_rank(const std::string& address) {
    unsigned first = 0, second = 0;
    if (std::sscanf(address.c_str(), "%u.%u", &first, &second) != 2) return 4;
    if (first == 192 && second == 168) return 0;
    if (first == 10) return 1;
    if (first == 172 && second >= 16 && second <= 31) return 2;
    if (first == 100 && second >= 64 && second <= 127) return 4;
    if (first == 169 && second == 254) return 5;
    return 3;
}

}  // namespace

OnlineScreen online_screen(Online::Phase phase, bool resolving, const LobbyGuest::Stage* stage) {
    if (phase == Online::Phase::Failed) return OnlineScreen::Failed;
    if (phase == Online::Phase::Searching) return OnlineScreen::Searching;
    if (resolving) return OnlineScreen::Resolving;
    if (stage != nullptr) {
        switch (*stage) {
            case LobbyGuest::Stage::Joining: return OnlineScreen::Connecting;
            // A refusal or a lost host fails the lobby at its next update.
            case LobbyGuest::Stage::Refused:
            case LobbyGuest::Stage::Lost: return OnlineScreen::Failed;
            case LobbyGuest::Stage::Downloading:
            case LobbyGuest::Stage::Waiting:
            case LobbyGuest::Stage::Playing: break;
        }
    }
    return phase == Online::Phase::Playing ? OnlineScreen::Playing : OnlineScreen::Lobby;
}

OnlineScreen Online::screen() const {
    const LobbyGuest::Stage stage = guest_ ? guest_->stage() : LobbyGuest::Stage::Waiting;
    return online_screen(phase_, resolving(), guest_ ? &stage : nullptr);
}

std::string describe_net_problem(NetProblem problem, NetMismatch mismatch, const std::string& version,
                                 const std::string& who, const std::string& detail, bool hosting) {
    switch (problem) {
        case NetProblem::SetupMismatch: {
            std::string what = "setup";
            switch (mismatch) {
                case NetMismatch::Protocol: what = "protocol version"; break;
                case NetMismatch::Build: what = version.empty() ? "build" : "build (Keyumi " + version + ")"; break;
                case NetMismatch::Ruleset: what = "ruleset"; break;
                case NetMismatch::Seed: what = "seed"; break;
                case NetMismatch::MatchRules: what = "match rules"; break;
                case NetMismatch::InputDelay: what = "input delay"; break;
                case NetMismatch::Seats: what = "seats"; break;
                case NetMismatch::None: break;
            }
            return who + " has a different " + what + "; you both need the same build and rules";
        }
        case NetProblem::Desync:
            return std::string(hosting ? "the host's match" : "the match") + " fell out of step with " + who +
                   ", so it stopped rather than play two different games";
        case NetProblem::Unreachable:
            // The detail says whether the two never met or lost touch.
            if (detail.empty()) return std::string(hosting ? "the host lost touch with " : "lost touch with ") + who;
            return hosting ? "the host " + detail : detail;
        case NetProblem::None: break;
    }
    return detail.empty() ? std::string("the match could not go on") : detail;
}

int player_seat(const LobbyMember& member, const GameConfig& config) {
    const int wanted = member.wanted_seat;
    if (wanted >= 0 && wanted < kMaxPlayers && (member.seats & (1u << wanted)) != 0 && !config.is_rival(wanted)) {
        return wanted;
    }
    for (int seat = 0; seat < kMaxPlayers; ++seat) {
        if ((member.seats & (1u << seat)) != 0 && !config.is_rival(seat)) return seat;
    }
    return -1;
}

bool Online::host(std::uint16_t port, const GameConfig& config, const MatchRules& rules, std::uint64_t seed,
                  const std::string& name, const std::string& title, std::string& error) {
    if (!transport_.open(port, error)) return false;
    name_ = name;
    // The input delay each match plays with follows the round trips the lobby
    // measures by then (lobby_options); this is where it starts from.
    host_ = std::make_unique<LobbyHost>(transport_, config, rules, RollbackOptions{2, 8}, seed, name, title);
    host_->set_look(kit_, hue_);
    phase_ = Phase::Lobby;
    return true;
}

bool Online::join(const std::string& address, const std::string& name, std::string& error) {
    name_ = name;
    // Any port: the host answers whoever knocks.
    if (!transport_.open(0, error)) return false;
    if (address.empty() || address == "lan") {
        phase_ = Phase::Searching;
        return true;
    }
    target_ = address;
    if (!UdpTransport::numeric(address)) {
        std::promise<std::string> found;
        lookup_ = found.get_future();
        std::thread([found = std::move(found), address]() mutable { found.set_value(UdpTransport::resolve(address)); })
            .detach();
        phase_ = Phase::Lobby;
        return true;
    }
    const int host = transport_.add_peer(address);
    if (host < 0) {
        error = "Cannot find '" + address + "': check the address.";
        return false;
    }
    make_guest(host);
    phase_ = Phase::Lobby;
    return true;
}

void Online::make_guest(int peer) {
    guest_ = std::make_unique<LobbyGuest>(transport_, peer, name_);
    guest_->hold(hold_);
    guest_->set_look(kit_, hue_);
    knock_started_ = -1.0;
}

void Online::leave() {
    if (guest_) guest_->leave();
    if (host_) host_->close();
}

void Online::choose(int index) {
    if (phase_ != Phase::Searching || index < 0 || index >= static_cast<int>(found_.size())) return;
    const LobbyBeacon& found = found_[static_cast<std::size_t>(index)];
    target_ = found.address;
    make_guest(found.peer);
    phase_ = Phase::Lobby;
}

void Online::fail(const std::string& problem) {
    if (phase_ == Phase::Failed) return;
    phase_ = Phase::Failed;
    // Whatever went wrong is said in words, never left blank.
    problem_ = problem.empty() ? std::string("The connection to the lobby failed.") : problem;
}

double Online::knocking_ms(double now_ms) const {
    return knock_started_ < 0.0 ? 0.0 : std::max(0.0, now_ms - knock_started_);
}

double Online::resolving_ms(double now_ms) const {
    return lookup_started_ < 0.0 ? 0.0 : std::max(0.0, now_ms - lookup_started_);
}

void Online::update(double now_ms) {
    const double elapsed = updated_at_ < 0.0 ? 0.0 : std::clamp(now_ms - updated_at_, 0.0, 1000.0);
    updated_at_ = now_ms;
    if (phase_ == Phase::Failed) return;
    if (lookup_.valid()) {
        if (lookup_started_ < 0.0) lookup_started_ = now_ms;
        if (lookup_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        const std::string found = lookup_.get();
        const int host = found.empty() ? -1 : transport_.add_peer_exact(found);
        if (host < 0) {
            fail("Cannot find '" + target_ + "': check the address.");
            return;
        }
        make_guest(host);
    }
    int from = 0;
    std::vector<std::uint8_t> datagram;
    while (transport_.receive(from, datagram)) {
        if (is_lobby_datagram(datagram)) {
            LobbyBeacon beacon;
            if (phase_ == Phase::Searching && read_beacon(datagram, beacon)) {
                beacon.peer = from;
                beacon.address = transport_.address(from);
                const auto known = std::find_if(found_.begin(), found_.end(),
                                                [&](const LobbyBeacon& seen) { return seen.peer == from; });
                if (known == found_.end()) {
                    found_.push_back(beacon);
                    found_at_.push_back(now_ms);
                } else {
                    *known = beacon;
                    found_at_[static_cast<std::size_t>(known - found_.begin())] = now_ms;
                }
            } else if (host_) {
                host_->receive(from, datagram, now_ms);
            } else if (guest_) {
                guest_->receive(from, datagram, now_ms);
            }
        } else if (session_ && phase_ == Phase::Playing) {
            session_->receive(from, datagram, now_ms);
        }
    }
    if (guest_ && knock_started_ < 0.0) knock_started_ = now_ms;

    if (phase_ == Phase::Searching) {
        if (now_ms - probed_at_ > 500.0) {
            probed_at_ = now_ms;
            transport_.broadcast(kDefaultPort, lobby_probe());
        }
        // A host that stopped answering has closed or gone.
        for (std::size_t i = found_.size(); i-- > 0;) {
            if (now_ms - found_at_[i] < kForgetHostMs) continue;
            found_.erase(found_.begin() + static_cast<std::ptrdiff_t>(i));
            found_at_.erase(found_at_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }

    if (host_ && now_ms - addresses_at_ >= 5000.0) {
        addresses_at_ = now_ms;
        addresses_ = UdpTransport::local_addresses();
        std::stable_sort(addresses_.begin(), addresses_.end(), [](const std::string& a, const std::string& b) {
            return address_rank(a) < address_rank(b);
        });
    }
    if (mode_pending_ && now_ms - mode_changed_at_ >= kModeSettleMs) apply_mode();

    // A match that cannot go on ends for everyone, back in the lobby.
    if (phase_ == Phase::Playing && session_->problem() != NetProblem::None) {
        if (host_) host_->end_match(describe_problem());
        if (guest_) guest_->abandon(describe_problem());
    }

    if (host_) {
        if (host_->counting_down()) {
            if (!can_start()) {
                host_->cancel_countdown();
            } else if (host_->countdown_left(now_ms) <= 0.0) {
                begin_match(host_->start(now_ms));
            }
        } else if (autostart_ > 0 && !host_->playing() && can_start()) {
            int ready = 0;
            for (const LobbyMember& member : host_->members()) ready += member.index != 0 && member.ready ? 1 : 0;
            if (ready >= autostart_) host_->begin_countdown(now_ms);
        }
        host_->flush(now_ms);
        if (phase_ == Phase::Playing && !host_->playing()) phase_ = Phase::Lobby;
    }
    if (guest_) {
        guest_->flush(now_ms);
        const LobbyGuest::Stage stage = guest_->stage();
        if (stage == LobbyGuest::Stage::Refused || stage == LobbyGuest::Stage::Lost) {
            fail(guest_->problem());
        } else if (stage == LobbyGuest::Stage::Playing) {
            if (match_number() != guest_->start().match) begin_match(guest_->start());
        } else if (phase_ == Phase::Playing) {
            phase_ = Phase::Lobby;
        }
    }
    flush(now_ms);

    // How the match is keeping up: a frame that cannot advance is waiting on
    // someone's inputs. Only once everyone has said hello, since before that
    // the match has not begun at all.
    if (phase_ == Phase::Playing && session_->connected() && session_->problem() == NetProblem::None) {
        stalled_ms_ = stalled_ms_ * std::exp(-elapsed / 2000.0) + (session_->can_advance() ? 0.0 : elapsed);
        // About a tenth of the time waiting says poor; it takes a twentieth
        // to say it has recovered, so the warning does not flicker.
        if (stalled_ms_ > 200.0) poor_ = true;
        if (stalled_ms_ < 100.0) poor_ = false;
    } else {
        stalled_ms_ = 0.0;
        poor_ = false;
    }

    // A system that refuses to send at all will never connect; say so.
    if (!transport_.send_error().empty() && phase_ != Phase::Playing) {
        fail("This machine would not send to the network (" + transport_.send_error() +
             "): check its firewall or network settings.");
    }
}

std::string Online::peer_name(int peer) const {
    if (setup_) {
        for (const NetPeer& entry : setup_->peers) {
            if (entry.id != peer) continue;
            for (const LobbyMember& member : match_members_) {
                if (entry.member >= 0 && member.index == entry.member) return member.name;
            }
            if (!entry.name.empty()) return entry.name;
        }
    }
    return "another player";
}

// Everyone reads the host's account of a failure, so it says whose it was; a
// guest's goes to the host, who adds the guest's name.
std::string Online::describe_problem() const {
    return describe_net_problem(session_->problem(), session_->mismatch(), session_->problem_version(),
                                peer_name(session_->problem_peer()), session_->problem_detail(), host_ != nullptr);
}

double Online::quietest(double now_ms, std::string& name) const {
    if (!session_ || phase_ != Phase::Playing) return 0.0;
    const int peer = session_->quietest_peer(now_ms);
    if (peer < 0) return 0.0;
    name = peer_name(peer);
    return session_->silence_ms(now_ms);
}

const LobbyMember* Online::member_at(int seat) const {
    if (seat < 0 || seat >= kMaxPlayers) return nullptr;
    for (const LobbyMember& member : match_members_) {
        if ((member.seats & (1u << seat)) != 0) return &member;
    }
    return nullptr;
}

void Online::flush(double now_ms) {
    if (session_ && phase_ == Phase::Playing) session_->flush(now_ms);
}

void Online::set_mode(const GameConfig& config, const std::string& title, const std::vector<std::string>& summary,
                      double now_ms) {
    if (!host_) return;
    pending_config_ = config;
    pending_title_ = title;
    pending_summary_ = summary;
    mode_pending_ = true;
    mode_changed_at_ = now_ms;
}

void Online::apply_mode() {
    if (!host_ || !mode_pending_) return;
    mode_pending_ = false;
    // Back where it started, nobody need fetch anything again.
    if (pending_config_.hash() != host_->config().hash() || pending_title_ != host_->title()) {
        host_->set_ruleset(pending_config_, pending_title_);
    }
    host_->set_summary(pending_summary_);
    if (phase_ == Phase::Playing) phase_ = Phase::Lobby;
}

bool Online::can_start() const { return host_ != nullptr && !mode_pending_ && host_->can_start(); }

void Online::start(double now_ms) {
    if (!host_ || host_->counting_down() || (phase_ != Phase::Lobby && phase_ != Phase::Playing)) return;
    // A change still settling goes out now, and the start waits for it.
    apply_mode();
    if (!host_->can_start()) return;
    host_->begin_countdown(now_ms);
}

void Online::cancel_start() {
    if (host_) host_->cancel_countdown();
}

int Online::countdown(double now_ms) const {
    if (host_) {
        const double left = host_->countdown_left(now_ms);
        return left > 0.0 ? static_cast<int>(left / 1000.0) + 1 : 0;
    }
    return guest_ ? guest_->countdown() : 0;
}

void Online::want_seat(int seat) {
    if (host_) host_->want_seat(seat);
    if (guest_) guest_->want_seat(seat);
}

int Online::wanted_seat() const {
    if (host_) return host_->members().front().wanted_seat;
    return guest_ ? guest_->wanted_seat() : -1;
}

void Online::set_ready(bool ready) {
    hold_ = !ready;
    if (guest_) guest_->hold(hold_);
}

void Online::set_look(int kit, int hue) {
    kit_ = kit;
    hue_ = hue;
    if (host_) host_->set_look(kit, hue);
    if (guest_) guest_->set_look(kit, hue);
}

void Online::remove(int index) {
    if (host_) host_->remove(index, "The host removed you from the lobby.");
}

void Online::end_match(const std::string& notice) {
    if (!host_ || !host_->playing()) return;
    host_->end_match(notice);
    phase_ = Phase::Lobby;
}

void Online::begin_match(const LobbyStart& setup) {
    // The session refers to its setup's config, so the old session goes first.
    session_.reset();
    setup_ = std::make_unique<LobbyStart>(setup);
    session_ = std::make_unique<NetSession>(setup_->config, setup_->rules, setup_->seed, setup_->local_seats,
                                            setup_->peers, transport_, setup_->options, setup_->match);
    match_members_ = members();
    stalled_ms_ = 0.0;
    poor_ = false;
    phase_ = Phase::Playing;
    const RollbackOptions& options = setup_->options;
    std::fprintf(stderr, "online: match %u, input delay %d frame%s, predicting up to %d\n", setup_->match,
                 options.input_delay, options.input_delay == 1 ? "" : "s", options.max_prediction);
}

const std::vector<LobbyMember>& Online::members() const {
    static const std::vector<LobbyMember> nobody;
    if (host_) return host_->members();
    if (guest_) return guest_->members();
    return nobody;
}

int Online::index() const {
    if (guest_) return guest_->index();
    return 0;
}

std::string Online::title() const {
    if (host_) return mode_pending_ ? pending_title_ : host_->title();
    if (guest_) return guest_->title();
    return {};
}

std::vector<std::string> Online::summary() const {
    if (host_) return mode_pending_ ? pending_summary_ : host_->summary();
    if (guest_) return guest_->summary();
    return {};
}

std::string Online::notice() const {
    if (host_) return host_->notice();
    if (guest_) return guest_->notice();
    return {};
}

const GameConfig* Online::next_config() const {
    if (host_) return mode_pending_ ? &pending_config_ : &host_->config();
    if (guest_ && guest_->has_ruleset()) return &guest_->config();
    return nullptr;
}

std::string Online::status() const {
    switch (phase_) {
        case Phase::Searching:
            // With nothing found the screen says what to check instead.
            return found_.empty() ? std::string() : "choose a game to join, or type an address below";
        case Phase::Lobby:
            if (host_) {
                const std::string problem = mode_pending_ ? std::string() : host_->start_problem();
                if (!problem.empty()) return problem;
                return host_->open_seats() > 0 ? "Enter starts the match; bots take the open seats"
                                               : "Enter starts the match";
            }
            if (!guest_) return {};
            switch (guest_->stage()) {
                case LobbyGuest::Stage::Joining: return "connecting...";
                case LobbyGuest::Stage::Downloading: {
                    const int percent = static_cast<int>(guest_->progress() * 100.0);
                    return "fetching the host's rules, " + std::to_string(percent) + "%";
                }
                case LobbyGuest::Stage::Waiting:
                    if (guest_->host_playing()) return "a match is on; you play in the next one";
                    return guest_->holding() ? "press Enter when you are ready"
                                             : "you are ready: the host starts when everyone is";
                default: return {};
            }
        case Phase::Playing: return "playing";
        case Phase::Failed: return problem_;
    }
    return {};
}

}  // namespace keyumi::client
