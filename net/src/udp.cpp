#include "keyumi/udp.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

#include "keyumi/lobby.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_t = int;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace keyumi {
namespace {

#if defined(_WIN32)
using Socket = SOCKET;
constexpr Socket kInvalid = INVALID_SOCKET;
void close_socket(Socket socket) { closesocket(socket); }
bool set_nonblocking(Socket socket) {
    u_long on = 1;
    return ioctlsocket(socket, FIONBIO, &on) == 0;
}

// Winsock has to be started once per process before any socket exists.
struct WinsockSetup {
    WinsockSetup() {
        WSADATA data;
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~WinsockSetup() {
        if (ok) WSACleanup();
    }
    bool ok = false;
};
bool winsock_ready() {
    static WinsockSetup setup;
    return setup.ok;
}
#else
using Socket = int;
constexpr Socket kInvalid = -1;
void close_socket(Socket socket) { close(socket); }
bool set_nonblocking(Socket socket) {
    const int flags = fcntl(socket, F_GETFL, 0);
    return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
}
bool winsock_ready() { return true; }
#endif

Socket as_socket(std::intptr_t value) { return static_cast<Socket>(value); }

std::uint64_t key_of(std::uint32_t ip, std::uint16_t port) { return (static_cast<std::uint64_t>(ip) << 16) | port; }

// "host:port", or a bare host on kDefaultPort, looked up; both in network
// byte order. False when it names nothing.
bool look_up(const std::string& address, std::uint32_t& ip, std::uint16_t& port) {
    const auto colon = address.rfind(':');
    const std::string host = colon == std::string::npos ? address : address.substr(0, colon);
    const std::string service =
        colon == std::string::npos ? std::to_string(kDefaultPort) : address.substr(colon + 1);
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &found) != 0 || found == nullptr) return false;
    const auto* resolved = reinterpret_cast<const sockaddr_in*>(found->ai_addr);
    ip = resolved->sin_addr.s_addr;
    port = resolved->sin_port;
    freeaddrinfo(found);
    return true;
}

double clock_ms() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

UdpTransport::UdpTransport() = default;

UdpTransport::~UdpTransport() {
    if (is_open()) close_socket(as_socket(socket_));
}

bool UdpTransport::is_open() const { return socket_ != static_cast<std::intptr_t>(kInvalid); }

bool UdpTransport::open(std::uint16_t port, std::string& error) {
    if (!winsock_ready()) {
        error = "networking is unavailable";
        return false;
    }
    const Socket handle = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (handle == kInvalid) {
        error = "cannot create a socket";
        return false;
    }
    int on = 1;
    setsockopt(handle, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    sockaddr_in bound{};
    bound.sin_family = AF_INET;
    bound.sin_addr.s_addr = htonl(INADDR_ANY);
    bound.sin_port = htons(port);
    if (::bind(handle, reinterpret_cast<const sockaddr*>(&bound), sizeof(bound)) != 0) {
        close_socket(handle);
        error = "Port " + std::to_string(port) + " is in use: is another copy of the game hosting on it?";
        return false;
    }
    if (!set_nonblocking(handle)) {
        close_socket(handle);
        error = "cannot make the socket non-blocking";
        return false;
    }
    socklen_t size = sizeof(bound);
    getsockname(handle, reinterpret_cast<sockaddr*>(&bound), &size);
    socket_ = static_cast<std::intptr_t>(handle);
    port_ = ntohs(bound.sin_port);
    return true;
}

int UdpTransport::peer_for(const Address& address, bool kept) {
    const std::uint64_t key = key_of(address.ip, address.port);
    if (const auto known = numbers_.find(key); known != numbers_.end()) {
        Peer& peer = peers_[static_cast<std::size_t>(known->second)];
        peer.heard = received_;
        if (kept) keep(known->second);
        return known->second;
    }
    int number = static_cast<int>(peers_.size());
    if (!kept && strangers_ >= kMaxStrangers) {
        // The stranger heard from least recently gives up its number.
        number = -1;
        for (std::size_t i = 0; i < peers_.size(); ++i) {
            if (peers_[i].kept) continue;
            if (number < 0 || peers_[i].heard < peers_[static_cast<std::size_t>(number)].heard) {
                number = static_cast<int>(i);
            }
        }
        Peer& forgotten = peers_[static_cast<std::size_t>(number)];
        numbers_.erase(key_of(forgotten.address.ip, forgotten.address.port));
        forgotten = Peer{};
    } else {
        peers_.emplace_back();
        if (!kept) ++strangers_;
    }
    Peer& peer = peers_[static_cast<std::size_t>(number)];
    peer.address = address;
    peer.kept = kept;
    peer.heard = received_;
    numbers_[key] = number;
    return number;
}

void UdpTransport::keep(int peer) {
    if (peer < 0 || peer >= static_cast<int>(peers_.size())) return;
    Peer& kept = peers_[static_cast<std::size_t>(peer)];
    if (kept.kept) return;
    kept.kept = true;
    --strangers_;
}

void UdpTransport::send_to(const Address& address, const std::vector<std::uint8_t>& datagram, Peer* peer,
                           bool counts) {
    if (!is_open()) return;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = address.ip;
    to.sin_port = address.port;
    // A datagram the network will not take is as good as lost, which every
    // caller already copes with; the reason is kept for whoever asks.
#if defined(_WIN32)
    const auto size = static_cast<int>(datagram.size());
#else
    const auto size = datagram.size();
#endif
    const auto sent = ::sendto(as_socket(socket_), reinterpret_cast<const char*>(datagram.data()), size, 0,
                               reinterpret_cast<const sockaddr*>(&to), sizeof(to));
    const double now = clock_ms();
    if (sent >= 0) {
        if (peer != nullptr) {
            peer->failing_since = -1.0;
            peer->error.clear();
        }
        if (counts) {
            ever_sent_ = true;
            first_error_.clear();
            failing_since_ = -1.0;
        }
        return;
    }
#if defined(_WIN32)
    const std::string reason = "send failed with Winsock error " + std::to_string(WSAGetLastError());
#else
    const std::string reason = std::strerror(errno);
#endif
    // Kept for the destination, so one unreachable peer, a guest whose laptop
    // slept say, is told apart from a machine that cannot send at all.
    if (peer != nullptr) {
        if (peer->failing_since < 0.0) peer->failing_since = now;
        peer->failed_at = now;
        peer->error = reason;
    }
    if (counts) {
        if (!ever_sent_) first_error_ = reason;
        if (failing_since_ < 0.0) failing_since_ = now;
        failed_at_ = now;
    }
}

void UdpTransport::send(int peer, const std::vector<std::uint8_t>& datagram) {
    if (peer < 0 || peer >= static_cast<int>(peers_.size())) return;
    Peer& to = peers_[static_cast<std::size_t>(peer)];
    send_to(to.address, datagram, &to, to.kept);
}

bool UdpTransport::sends_failing() const { return failing_since_ >= 0.0 && failed_at_ - failing_since_ >= kFailingMs; }

bool UdpTransport::failing(int peer) const {
    if (peer < 0 || peer >= static_cast<int>(peers_.size())) return false;
    const Peer& to = peers_[static_cast<std::size_t>(peer)];
    return to.failing_since >= 0.0 && to.failed_at - to.failing_since >= kFailingMs;
}

std::string UdpTransport::send_error(int peer) const {
    if (peer < 0 || peer >= static_cast<int>(peers_.size())) return {};
    return peers_[static_cast<std::size_t>(peer)].error;
}

bool UdpTransport::receive(int& peer, std::vector<std::uint8_t>& datagram) {
    if (!is_open()) return false;
    if (in_a_row_ >= kMaxPerPoll) {
        in_a_row_ = 0;
        return false;
    }
    char buffer[kMaxDatagram];
    for (;;) {
        sockaddr_in from{};
        socklen_t size = sizeof(from);
        const auto got = ::recvfrom(as_socket(socket_), buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&from),
                                    &size);
        // Nothing waiting, or an error such as an unreachable port reported
        // for an earlier send, which says nothing about what to read next.
        if (got < 0) {
#if defined(_WIN32)
            // Also a datagram too big for the buffer, which is nobody's.
            const int error = WSAGetLastError();
            if (error == WSAECONNRESET || error == WSAEMSGSIZE) continue;
#endif
            in_a_row_ = 0;
            return false;
        }
        ++in_a_row_;
        ++received_;
        peer = peer_for(Address{from.sin_addr.s_addr, from.sin_port}, false);
        datagram.assign(buffer, buffer + static_cast<std::size_t>(got));
        return true;
    }
}

std::string UdpTransport::address(int peer) const {
    if (peer < 0 || peer >= static_cast<int>(peers_.size())) return {};
    const Address& address = peers_[static_cast<std::size_t>(peer)].address;
    in_addr ip{};
    ip.s_addr = address.ip;
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &ip, text, sizeof(text));
    return std::string(text) + ":" + std::to_string(ntohs(address.port));
}

int UdpTransport::add_peer(const std::string& address) {
    if (!winsock_ready()) return -1;
    Address target;
    if (!look_up(address, target.ip, target.port)) return -1;
    return peer_for(target, true);
}

std::string UdpTransport::resolve(const std::string& address) {
    std::uint32_t ip = 0;
    std::uint16_t port = 0;
    if (!winsock_ready() || !look_up(address, ip, port)) return {};
    in_addr found{};
    found.s_addr = ip;
    char text[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &found, text, sizeof(text));
    return std::string(text) + ":" + std::to_string(ntohs(port));
}

bool UdpTransport::numeric(const std::string& address) {
    if (!winsock_ready()) return false;
    const auto colon = address.rfind(':');
    const std::string host = colon == std::string::npos ? address : address.substr(0, colon);
    in_addr ip{};
    return inet_pton(AF_INET, host.c_str(), &ip) == 1;
}

int UdpTransport::add_peer_exact(const std::string& address) {
    if (!winsock_ready()) return -1;
    const auto colon = address.rfind(':');
    if (colon == std::string::npos) return -1;
    const std::string host = address.substr(0, colon);
    const std::string port = address.substr(colon + 1);
    if (port.empty() || port.size() > 5 ||
        !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return -1;
    }
    const unsigned long number = std::stoul(port);
    in_addr ip{};
    if (number == 0 || number > 65535 || inet_pton(AF_INET, host.c_str(), &ip) != 1) return -1;
    return peer_for(Address{ip.s_addr, htons(static_cast<std::uint16_t>(number))}, true);
}

void UdpTransport::broadcast(std::uint16_t port, const std::vector<std::uint8_t>& datagram) {
    send_to(Address{htonl(INADDR_BROADCAST), htons(port)}, datagram, nullptr, true);
    // Some systems keep a limited broadcast off loopback, so a host on this
    // same machine is asked directly too.
    send_to(Address{htonl(INADDR_LOOPBACK), htons(port)}, datagram, nullptr, true);
}

std::vector<std::string> UdpTransport::local_addresses() {
    std::vector<std::string> found;
#if defined(_WIN32)
    if (!winsock_ready()) return found;
    char name[256] = {};
    if (gethostname(name, sizeof(name)) != 0) return found;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* list = nullptr;
    if (getaddrinfo(name, nullptr, &hints, &list) != 0) return found;
    for (const addrinfo* entry = list; entry != nullptr; entry = entry->ai_next) {
        char text[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(entry->ai_addr)->sin_addr, text, sizeof(text));
        found.emplace_back(text);
    }
    freeaddrinfo(list);
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return found;
    for (const ifaddrs* entry = list; entry != nullptr; entry = entry->ifa_next) {
        if (entry->ifa_addr == nullptr || entry->ifa_addr->sa_family != AF_INET) continue;
        const auto* address = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
        if (ntohl(address->sin_addr.s_addr) >> 24 == 127) continue;  // loopback
        char text[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &address->sin_addr, text, sizeof(text));
        found.emplace_back(text);
    }
    freeifaddrs(list);
#endif
    return found;
}

}  // namespace keyumi
