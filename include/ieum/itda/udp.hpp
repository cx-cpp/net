#pragma once
#include "ieum/itda/event_loop.hpp"
#include <cstdint>
#include <string>
#include <utility>

namespace ieum::itda {

// One received datagram and where it came from.
struct Datagram {
    std::string data;
    std::string host; // numeric address; IPv4 is written as IPv4 also on a "::" socket
    std::uint16_t port = 0;
};

// A UDP socket bound to a numeric IPv4 or IPv6 address ("::" takes both); port 0 picks a free port, as a client wants.
// Do not move or destroy it while an operation is pending. One receive and one send may wait at the same time.
class UdpSocket {
public:
    UdpSocket(EventLoop &loop, const std::string &host, std::uint16_t port);
    // A receiver of one multicast group. Others on this machine may subscribe to the same group and port.
    // interface is a name such as "eth0"; "" lets the kernel choose by its routes.
    static UdpSocket subscribe(EventLoop &loop, const std::string &group, std::uint16_t port, const std::string &interface = "");
    UdpSocket(UdpSocket &&other) noexcept : loop_(other.loop_), fd_(std::exchange(other.fd_, -1)), port_(other.port_), v6_(other.v6_), budget_(other.budget_) {}
    UdpSocket &operator=(UdpSocket &&) = delete;
    ~UdpSocket();

    // Both throw std::system_error, with std::errc::timed_out when the deadline passes while waiting.
    Task<Datagram> receive(Deadline deadline = no_deadline);
    // One datagram to a numeric address. It may be lost; more than about 65,500 bytes throws std::errc::message_size.
    Task<> send_to(std::string data, std::string host, std::uint16_t port, Deadline deadline = no_deadline);
    // One more group, or one fewer, on a bound socket. A socket made by subscribe() gets only the group it is bound to.
    void join_group(const std::string &group, const std::string &interface = "");
    void leave_group(const std::string &group, const std::string &interface = "");
    // Where send_to() sends a datagram for a group, and how many routers it may cross (1: none, the default).
    void multicast_from(const std::string &interface, int ttl = 1);
    std::uint16_t port() const noexcept { return port_; }

private:
    UdpSocket(EventLoop &loop, const std::string &host, std::uint16_t port, bool shared, unsigned scope);
    void membership(int option, const std::string &group, const std::string &interface);
    EventLoop *loop_;
    int fd_ = -1;
    std::uint16_t port_ = 0;
    bool v6_ = false;
    EventLoop::Budget budget_;
};

} // namespace ieum::itda
