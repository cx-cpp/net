#include "ieum/itda/udp.hpp"
#include <arpa/inet.h>
#include <cerrno>
#include <memory>
#include <net/if.h>
#include <netinet/in.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <system_error>
#include <unistd.h>

namespace ieum::itda {

namespace {
[[noreturn]] void fail(const char *what) { throw std::system_error(errno, std::system_category(), what); }

struct Address {
    sockaddr_storage storage{};
    socklen_t length = 0;
    sockaddr *get() noexcept { return reinterpret_cast<sockaddr *>(&storage); }
};

// v6: an IPv4 address is then written in its IPv6 form, which a socket bound to "::" needs.
Address address_of(const std::string &host, std::uint16_t port, bool v6) {
    Address out;
    auto &four = reinterpret_cast<sockaddr_in &>(out.storage);
    auto &six = reinterpret_cast<sockaddr_in6 &>(out.storage);
    in_addr plain{};
    if (::inet_pton(AF_INET, host.c_str(), &plain) == 1) {
        if (!v6) {
            four.sin_family = AF_INET, four.sin_port = htons(port), four.sin_addr = plain;
            out.length = sizeof four;
            return out;
        }
        return address_of("::ffff:" + host, port, true);
    }
    if (::inet_pton(AF_INET6, host.c_str(), &six.sin6_addr) != 1) throw std::invalid_argument("itda: bad IP address: " + host);
    six.sin6_family = AF_INET6, six.sin6_port = htons(port);
    out.length = sizeof six;
    return out;
}

// recvfrom into a buffer the thread keeps, so a datagram costs only its own bytes. Not inside a coroutine, which must not hold it.
[[gnu::noinline]] ssize_t receive_datagram(int fd, Address &from, std::string &data) {
    static thread_local const auto buffer = std::make_unique_for_overwrite<char[]>(65'536);
    const ssize_t n = ::recvfrom(fd, buffer.get(), 65'536, 0, from.get(), &from.length);
    if (n >= 0) data.assign(buffer.get(), static_cast<std::size_t>(n));
    return n;
}
unsigned index_of(const std::string &interface) {
    if (interface.empty()) return 0;
    const unsigned index = ::if_nametoindex(interface.c_str());
    if (!index) throw std::invalid_argument("itda: no network interface named " + interface);
    return index;
}

bool is_group(const std::string &host) {
    in_addr four{};
    in6_addr six{};
    if (::inet_pton(AF_INET, host.c_str(), &four) == 1) return IN_MULTICAST(ntohl(four.s_addr));
    return ::inet_pton(AF_INET6, host.c_str(), &six) == 1 && IN6_IS_ADDR_MULTICAST(&six);
}
} // namespace

UdpSocket::UdpSocket(EventLoop &loop, const std::string &host, std::uint16_t port) : UdpSocket(loop, host, port, false, 0) {}

UdpSocket::UdpSocket(EventLoop &loop, const std::string &host, std::uint16_t port, bool shared, unsigned scope) : loop_(&loop) {
    in_addr plain{};
    v6_ = ::inet_pton(AF_INET, host.c_str(), &plain) != 1;
    Address address = address_of(host, port, v6_);
    fd_ = ::socket(address.storage.ss_family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd_ < 0) fail("socket");
    const int no = 0, yes = 1;
    if (scope && address.storage.ss_family == AF_INET6) reinterpret_cast<sockaddr_in6 &>(address.storage).sin6_scope_id = scope;
    // IPV6_V6ONLY off, whatever the system default, so that "::" takes IPv4 as well.
    if ((v6_ && ::setsockopt(fd_, IPPROTO_IPV6, IPV6_V6ONLY, &no, sizeof no) < 0) || (shared && ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) < 0) || ::bind(fd_, address.get(), address.length) < 0 || ::getsockname(fd_, address.get(), &address.length) < 0) {
        const int error = errno;
        ::close(fd_);
        throw std::system_error(error, std::system_category(), "udp bind");
    }
    port_ = ntohs(v6_ ? reinterpret_cast<sockaddr_in6 &>(address.storage).sin6_port : reinterpret_cast<sockaddr_in &>(address.storage).sin_port);
}

UdpSocket UdpSocket::subscribe(EventLoop &loop, const std::string &group, std::uint16_t port, const std::string &interface) {
    if (!is_group(group)) throw std::invalid_argument("itda: not a multicast address: " + group);
    UdpSocket socket(loop, group, port, true, index_of(interface));
    socket.join_group(group, interface);
    return socket;
}

void UdpSocket::membership(int option, const std::string &group, const std::string &interface) {
    if (!is_group(group)) throw std::invalid_argument("itda: not a multicast address: " + group);
    Address address = address_of(group, 0, false);
    group_req request{};
    request.gr_interface = index_of(interface);
    request.gr_group = address.storage;
    const int level = address.storage.ss_family == AF_INET ? IPPROTO_IP : IPPROTO_IPV6;
    if (::setsockopt(fd_, level, option, &request, sizeof request) < 0) fail("multicast group");
}

void UdpSocket::join_group(const std::string &group, const std::string &interface) { membership(MCAST_JOIN_GROUP, group, interface); }
void UdpSocket::leave_group(const std::string &group, const std::string &interface) { membership(MCAST_LEAVE_GROUP, group, interface); }

void UdpSocket::multicast_from(const std::string &interface, int ttl) {
    const int index = static_cast<int>(index_of(interface));
    ip_mreqn four{};
    four.imr_ifindex = index;
    // A "::" socket takes both sets of options, for its IPv4 and IPv6 groups.
    if (::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_IF, &four, sizeof four) < 0 || ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl) < 0) fail("multicast_from");
    if (v6_ && (::setsockopt(fd_, IPPROTO_IPV6, IPV6_MULTICAST_IF, &index, sizeof index) < 0 || ::setsockopt(fd_, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &ttl, sizeof ttl) < 0)) fail("multicast_from");
}

UdpSocket::~UdpSocket() {
    if (fd_ < 0) return;
    loop_->forget(fd_);
    ::close(fd_);
}

Task<Datagram> UdpSocket::receive(Deadline deadline) {
    while (true) {
        co_await loop_->turn(budget_);
        Address from;
        from.length = sizeof from.storage;
        std::string data;
        const ssize_t n = receive_datagram(fd_, from, data);
        if (n >= 0) {
            char text[INET6_ADDRSTRLEN]{};
            const auto &six = reinterpret_cast<const sockaddr_in6 &>(from.storage);
            const auto &four = reinterpret_cast<const sockaddr_in &>(from.storage);
            ::inet_ntop(from.storage.ss_family, v6_ ? static_cast<const void *>(&six.sin6_addr) : &four.sin_addr, text, sizeof text);
            std::string_view host = text;
            if (host.starts_with("::ffff:") && host.find('.') != host.npos) host.remove_prefix(7);
            co_return Datagram{std::move(data), std::string(host), ntohs(v6_ ? six.sin6_port : four.sin_port)};
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!co_await loop_->readable(fd_, deadline)) throw std::system_error(std::make_error_code(std::errc::timed_out), "recvfrom");
        } else if (errno != EINTR) fail("recvfrom");
    }
}

Task<> UdpSocket::send_to(std::string data, std::string host, std::uint16_t port, Deadline deadline) {
    Address to = address_of(host, port, v6_);
    while (true) {
        co_await loop_->turn(budget_);
        if (::sendto(fd_, data.data(), data.size(), MSG_NOSIGNAL, to.get(), to.length) >= 0) co_return;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!co_await loop_->writable(fd_, deadline)) throw std::system_error(std::make_error_code(std::errc::timed_out), "sendto");
        } else if (errno != EINTR) fail("sendto");
    }
}

} // namespace ieum::itda
