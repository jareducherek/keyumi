// The UDP transport, over this machine's loopback interface: datagrams make
// the trip, a sender the socket has not seen gets a number, strangers cannot
// fill the table, a host is found by its probe, and a lobby and a match run
// over real sockets.

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "keyumi/config_io.hpp"
#include "keyumi/lobby.hpp"
#include "keyumi/netplay.hpp"
#include "keyumi/udp.hpp"
#include "test_harness.hpp"

using namespace keyumi;

namespace {

// Waits here are bounded by time rather than by turns of the loop: a busy
// machine, a parallel ctest say, makes each turn slower, and a count of turns
// would then give up before the network had had its chance.
using WaitClock = std::chrono::steady_clock;
WaitClock::time_point within(double seconds) {
    return WaitClock::now() + std::chrono::duration_cast<WaitClock::duration>(std::chrono::duration<double>(seconds));
}
bool before(WaitClock::time_point until) { return WaitClock::now() < until; }

// Some environments, such as a sandboxed shell, refuse every UDP send. That
// says nothing about the code, so the cases that need the network say so and
// stop rather than fail.
bool udp_allowed() {
    UdpTransport probe;
    std::string error;
    if (!probe.open(0, error)) return false;
    probe.send(probe.add_peer("127.0.0.1:9"), {0});
    if (probe.send_error().empty()) return true;
    std::printf("      skipped: this environment refuses UDP sends (%s)\n", probe.send_error().c_str());
    return false;
}

double now_ms() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

template <typename Lobby>
void pump(Transport& transport, Lobby& lobby, NetSession* session) {
    int from = 0;
    std::vector<std::uint8_t> datagram;
    const double now = now_ms();
    while (transport.receive(from, datagram)) {
        if (is_lobby_datagram(datagram)) {
            lobby.receive(from, datagram, now);
        } else if (session != nullptr) {
            session->receive(from, datagram, now);
        }
    }
    lobby.flush(now);
    if (session != nullptr) session->flush(now);
}

}  // namespace

KEYUMI_TEST(datagrams_make_the_trip_and_strangers_get_numbers) {
    if (!udp_allowed()) return;
    UdpTransport a, b;
    std::string error;
    CHECK(a.open(0, error));
    CHECK(b.open(0, error));
    CHECK(a.port() != 0 && a.port() != b.port());

    const int to_b = a.add_peer("127.0.0.1:" + std::to_string(b.port()));
    CHECK(to_b >= 0);
    a.send(to_b, {1, 2, 3});
    int from = -1;
    std::vector<std::uint8_t> datagram;
    bool got = false;
    for (const auto until = within(5.0); before(until) && !got;) {
        got = b.receive(from, datagram);
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(got);
    CHECK(datagram == std::vector<std::uint8_t>({1, 2, 3}));
    CHECK_EQ(b.address(from), "127.0.0.1:" + std::to_string(a.port()));
    // Replying to the number it was given reaches the sender.
    b.send(from, {9});
    got = false;
    for (const auto until = within(5.0); before(until) && !got;) {
        got = a.receive(from, datagram);
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(got);
    CHECK_EQ(from, to_b);

    // A name resolves, and a second bind of a taken port is refused.
    CHECK(a.add_peer("localhost:" + std::to_string(b.port())) >= 0);
    UdpTransport clash;
    CHECK(!clash.open(a.port(), error));
}

KEYUMI_TEST(a_lobby_and_a_match_run_over_real_sockets) {
    if (!udp_allowed()) return;
    GameConfig config;
    ConfigParseResult result;
    config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/duel.toml", config, result);
    CHECK(result.ok);

    UdpTransport host_socket, guest_socket;
    std::string error;
    CHECK(host_socket.open(0, error));
    CHECK(guest_socket.open(0, error));

    // The guest finds the host with a probe, as a LAN search would.
    guest_socket.broadcast(host_socket.port(), lobby_probe());
    LobbyHost host(host_socket, config, MatchRules{}, RollbackOptions{2, 8}, 42, "host", "Duel");
    LobbyBeacon beacon;
    int host_peer = -1;
    for (const auto until = within(5.0); before(until) && host_peer < 0;) {
        pump(host_socket, host, nullptr);
        int from = 0;
        std::vector<std::uint8_t> datagram;
        while (guest_socket.receive(from, datagram)) {
            if (read_beacon(datagram, beacon)) host_peer = from;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(host_peer >= 0);
    CHECK_EQ(beacon.title, std::string("Duel"));

    // The host alone could start at once, with bots; this waits for the
    // guest to be in, with the rules.
    LobbyGuest guest(guest_socket, host_peer, "guest");
    for (const auto until = within(20.0); before(until) && (host.members().size() < 2 || !host.can_start());) {
        pump(host_socket, host, nullptr);
        pump(guest_socket, guest, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(host.members().size(), std::size_t{2});
    CHECK(host.can_start());
    const LobbyStart host_setup = host.start(now_ms());
    for (const auto until = within(20.0); before(until) && guest.stage() != LobbyGuest::Stage::Playing;) {
        pump(host_socket, host, nullptr);
        pump(guest_socket, guest, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(guest.stage() == LobbyGuest::Stage::Playing);
    if (guest.stage() != LobbyGuest::Stage::Playing || host_setup.peers.empty()) return;
    const LobbyStart guest_setup = guest.start();

    NetSession a(host_setup.config, host_setup.rules, host_setup.seed, host_setup.local_seats, host_setup.peers,
                 host_socket, host_setup.options, host_setup.match);
    NetSession b(guest_setup.config, guest_setup.rules, guest_setup.seed, guest_setup.local_seats, guest_setup.peers,
                 guest_socket, guest_setup.options, guest_setup.match);
    PlayerInput walk;
    walk.move_x = 1;
    // Confirmed means the inputs are in. The hash of that frame is kept only
    // once the session has simulated it, which can lag, especially when a
    // coarse timer lets several packets arrive between advances.
    const std::uint32_t frame = 400;
    const auto both_hashed = [&]() {
        std::uint64_t ha = 0, hb = 0;
        return a.session().confirmed_hash(frame, ha) && b.session().confirmed_hash(frame, hb);
    };
    for (const auto until = within(20.0); before(until) && !both_hashed();) {
        pump(host_socket, host, &a);
        pump(guest_socket, guest, &b);
        if (a.can_advance()) {
            a.add_local_input(0, walk);
            a.advance();
        }
        if (b.can_advance()) {
            b.add_local_input(1, PlayerInput{});
            b.advance();
        }
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    CHECK(a.problem() == NetProblem::None);
    CHECK(b.problem() == NetProblem::None);
    CHECK(a.session().confirmed_frame() >= frame);
    CHECK(b.session().confirmed_frame() >= frame);
    std::uint64_t ha = 0, hb = 0;
    CHECK(a.session().confirmed_hash(frame, ha));
    CHECK(b.session().confirmed_hash(frame, hb));
    CHECK_EQ(ha, hb);
    CHECK(a.round_trip_ms(host_setup.peers[0].id) >= 0.0);
}

KEYUMI_TEST(addresses_other_peers_send_are_never_looked_up) {
    UdpTransport socket;
    const int peer = socket.add_peer_exact("127.0.0.1:5000");
    CHECK(peer >= 0);
    CHECK_EQ(socket.add_peer("127.0.0.1:5000"), peer);
    CHECK_EQ(socket.address(peer), std::string("127.0.0.1:5000"));
    for (const char* address : {"localhost:5000", "127.0.0.1", "127.0.0.1:0", "127.0.0.1:70000", "1.2.3:5000",
                                "1.2.3.4.5:5000", "127.0.0.1:50x0", ":5000", ""}) {
        CHECK_EQ(socket.add_peer_exact(address), -1);
    }
}

KEYUMI_TEST(strangers_cannot_fill_the_table_or_flood_a_reader) {
    if (!udp_allowed()) return;
    UdpTransport host, friendly;
    std::string error;
    CHECK(host.open(0, error));
    CHECK(friendly.open(0, error));
    const std::string host_address = "127.0.0.1:" + std::to_string(host.port());
    const int kept = host.add_peer("127.0.0.1:" + std::to_string(friendly.port()));

    // Seventy strangers write once each; the oldest give up their numbers.
    std::vector<std::unique_ptr<UdpTransport>> strangers;
    for (int i = 0; i < 70; ++i) {
        strangers.push_back(std::make_unique<UdpTransport>());
        CHECK(strangers.back()->open(0, error));
        strangers.back()->send(strangers.back()->add_peer(host_address), {static_cast<std::uint8_t>(i)});
    }
    int from = 0, got = 0, highest = -1;
    std::vector<std::uint8_t> datagram;
    for (const auto until = within(5.0); before(until) && got < 70;) {
        while (host.receive(from, datagram)) {
            ++got;
            highest = std::max(highest, from);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(got, 70);
    CHECK(highest <= static_cast<int>(UdpTransport::kMaxStrangers));
    CHECK_EQ(host.address(kept), "127.0.0.1:" + std::to_string(friendly.port()));

    // A flood is read a pollful at a time.
    const int to_host = friendly.add_peer(host_address);
    for (int i = 0; i < 300; ++i) friendly.send(to_host, {1, 2, 3});
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    int first = 0;
    while (host.receive(from, datagram)) ++first;
    int total = first;
    for (int i = 0; i < 20; ++i) {
        while (host.receive(from, datagram)) ++total;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // Everything that arrived was waiting before the first poll, however much
    // a small socket buffer let through.
    std::printf("      %d of 300 arrived, %d in the first poll\n", total, first);
    CHECK_EQ(first, std::min(total, UdpTransport::kMaxPerPoll));
}

KEYUMI_TEST(one_peer_out_of_reach_is_not_a_dead_network) {
    if (!udp_allowed()) return;
    UdpTransport socket;
    std::string error;
    CHECK(socket.open(0, error));
    const int fine = socket.add_peer("127.0.0.1:9");
    socket.send(fine, {1});
    CHECK(socket.send_error().empty());
    CHECK(socket.send_error(fine).empty());
    CHECK(!socket.failing(fine));
    CHECK(!socket.sends_failing());
    // An address reserved for the future, which most systems have no route
    // to: sends there fail, but only there.
    const int nowhere = socket.add_peer_exact("240.0.0.1:9");
    socket.send(nowhere, {1});
    if (!socket.send_error(nowhere).empty()) {
        std::printf("      a send to 240.0.0.1 failed: %s\n", socket.send_error(nowhere).c_str());
        CHECK(socket.send_error().empty());
        CHECK(!socket.failing(nowhere));  // not for long enough yet
    }
    socket.send(fine, {2});
    CHECK(socket.send_error().empty());
    CHECK(!socket.sends_failing());
}

KEYUMI_TEST(a_guest_on_the_hosts_machine_is_reached_at_the_hosts_address) {
    if (!udp_allowed()) return;
    const auto addresses = UdpTransport::local_addresses();
    if (addresses.empty()) {
        std::printf("      skipped: this machine has no address but loopback\n");
        return;
    }
    GameConfig config;
    ConfigParseResult result;
    config_load_file(std::string(KEYUMI_SOURCE_DIR) + "/config/modes/duel.toml", config, result);
    config.player_count = 3;
    UdpTransport host_socket, near_socket, far_socket;
    std::string error;
    CHECK(host_socket.open(0, error));
    CHECK(near_socket.open(0, error));
    CHECK(far_socket.open(0, error));
    const std::string port = ":" + std::to_string(host_socket.port());
    // One guest joins by loopback, as one on the host's own machine would;
    // the other by the machine's network address, as one elsewhere would.
    LobbyHost host(host_socket, config, MatchRules{}, RollbackOptions{2, 8}, 42, "host", "Duel");
    LobbyGuest near(near_socket, near_socket.add_peer("127.0.0.1" + port), "near");
    LobbyGuest far(far_socket, far_socket.add_peer(addresses.front() + port), "far");
    for (const auto until = within(20.0); before(until) && (host.members().size() < 3 || !host.can_start());) {
        pump(host_socket, host, nullptr);
        pump(near_socket, near, nullptr);
        pump(far_socket, far, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(host.can_start());
    host.start(now_ms());
    for (const auto until = within(20.0); before(until) && far.stage() != LobbyGuest::Stage::Playing;) {
        pump(host_socket, host, nullptr);
        pump(near_socket, near, nullptr);
        pump(far_socket, far, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(far.stage() == LobbyGuest::Stage::Playing);
    if (far.stage() != LobbyGuest::Stage::Playing) return;
    // The host sees the near guest at 127.0.0.1, which to the far one would
    // mean itself; the far one looks for it at the host's address instead.
    bool found = false;
    for (const NetPeer& peer : far.start().peers) {
        if (peer.member == 0) continue;
        CHECK_EQ(far_socket.address(peer.id), addresses.front() + ":" + std::to_string(near_socket.port()));
        found = true;
    }
    CHECK(found);
}

KEYUMI_TEST(this_machine_has_a_local_address_or_none) {
    // Nothing to assert about a machine's network; it must simply not fail.
    const auto addresses = UdpTransport::local_addresses();
    for (const std::string& address : addresses) CHECK(!address.empty());
    std::printf("      %zu local address%s\n", addresses.size(), addresses.size() == 1 ? "" : "es");
}

KEYUMI_TEST_MAIN("udp")
