// A Transport over UDP, for playing across a local network or the internet by
// address. IPv4, one non-blocking socket, and nothing else: no threads, no
// reliability, no encryption. Anything that arrives from an address the
// transport has not seen is given a new peer number, which is how a host
// meets the guests that join it. Such a stranger keeps its number only while
// it is among the latest few heard from, unless whoever reads the datagrams
// keeps it, as a lobby keeps a guest it lets in, so whoever sends from
// countless addresses cannot fill the table.
//
// This lives outside core because the simulation does no network I/O; the
// client links it, and a Steam transport would sit beside it behind the same
// interface.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "keyumi/netplay.hpp"

namespace keyumi {

class UdpTransport final : public Transport {
public:
    UdpTransport();
    ~UdpTransport() override;
    UdpTransport(const UdpTransport&) = delete;
    UdpTransport& operator=(const UdpTransport&) = delete;

    // Binds to `port` on every interface, 0 for any free one. Broadcast is
    // enabled, for finding hosts on the local network.
    bool open(std::uint16_t port, std::string& error);
    [[nodiscard]] bool is_open() const;
    [[nodiscard]] std::uint16_t port() const { return port_; }

    // Datagrams receive() hands over in a row before it reports nothing
    // waiting, whatever is left: a caller draining it in a loop every frame
    // stops there even under a flood, and reads the rest the next time.
    static constexpr int kMaxPerPoll = 256;
    // Strangers remembered at once; a new one takes the number of the one
    // heard from least recently.
    static constexpr std::size_t kMaxStrangers = 64;
    // Sends to a peer failing without a break for this long make it failing().
    static constexpr double kFailingMs = 2000.0;

    void send(int peer, const std::vector<std::uint8_t>& datagram) override;
    bool receive(int& peer, std::vector<std::uint8_t>& datagram) override;
    // "a.b.c.d:port".
    [[nodiscard]] std::string address(int peer) const override;
    // Takes "a.b.c.d:port", "host:port", or a bare address, which gets
    // kDefaultPort; resolves names, which can block for a while.
    int add_peer(const std::string& address) override;
    // Takes only "a.b.c.d:port", and never blocks.
    int add_peer_exact(const std::string& address) override;
    void keep(int peer) override;

    // What add_peer would look `address` up as, written "a.b.c.d:port", or
    // empty when it names nothing. A name can take seconds to look up, so
    // this touches no transport and may be called from any thread.
    static std::string resolve(const std::string& address);
    // True for an address that needs no looking up: "a.b.c.d", with or
    // without ":port".
    static bool numeric(const std::string& address);

    // Sends to every machine on the local network listening on `port`.
    void broadcast(std::uint16_t port, const std::vector<std::uint8_t>& datagram);

    // This machine's addresses on its local networks, to tell others where
    // to join.
    static std::vector<std::string> local_addresses();

    // Sends are fire and forget, so these are how a caller learns that they
    // fail.
    //
    // Why sends fail, while not one has got through since the socket opened,
    // and empty once one has: the system is refusing them all, under a
    // firewall or a sandbox, or the one address tried is unreachable. This and
    // sends_failing() count only sends to peers someone keeps, and broadcasts,
    // not replies to strangers, whose address anyone can forge.
    [[nodiscard]] const std::string& send_error() const { return first_error_; }
    // Every send has failed, without a break, for kFailingMs: this machine
    // has lost its network, or every peer has gone.
    [[nodiscard]] bool sends_failing() const;
    // Sends to `peer` have failed, without a break, for kFailingMs, as they do
    // to a guest whose laptop went to sleep. Others may still be fine.
    [[nodiscard]] bool failing(int peer) const;
    // Why the latest send to `peer` failed, or empty if it got through.
    [[nodiscard]] std::string send_error(int peer) const;

private:
    struct Address {
        std::uint32_t ip = 0;     // network byte order
        std::uint16_t port = 0;   // network byte order
    };
    struct Peer {
        Address address;
        bool kept = false;
        std::uint64_t heard = 0;      // when last heard from, counted in datagrams received
        double failing_since = -1.0;  // the first of the latest unbroken failures, or -1
        double failed_at = -1.0;
        std::string error;            // why the latest send failed, or empty
    };

    int peer_for(const Address& address, bool kept);
    void send_to(const Address& address, const std::vector<std::uint8_t>& datagram, Peer* peer, bool counts);

    std::intptr_t socket_ = -1;
    std::uint16_t port_ = 0;
    std::vector<Peer> peers_;
    std::unordered_map<std::uint64_t, int> numbers_;  // by address
    std::size_t strangers_ = 0;
    std::uint64_t received_ = 0;
    int in_a_row_ = 0;
    bool ever_sent_ = false;
    std::string first_error_;
    double failing_since_ = -1.0;  // for every counted send, as in Peer
    double failed_at_ = -1.0;
};

}  // namespace keyumi
