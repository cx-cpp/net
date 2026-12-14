// UDP echo servers and their load: udp <itda|ref> <port>, or udp load <port> [sockets] [bytes] [seconds]
#include "ieum/itda/udp.hpp"
#include <arpa/inet.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <netinet/in.h>
#include <string>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace itda = ieum::itda;
using Clock = std::chrono::steady_clock;

static itda::Task<> echo(itda::UdpSocket &socket) {
    while (true) {
        auto datagram = co_await socket.receive();
        co_await socket.send_to(std::move(datagram.data), std::move(datagram.host), datagram.port);
    }
}

static sockaddr_in loopback(int port) {
    sockaddr_in address{};
    address.sin_family = AF_INET, address.sin_port = htons(static_cast<std::uint16_t>(port)), address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return address;
}

// The reference floor: blocking calls, no library.
static int reference(int port) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    auto address = loopback(port);
    if (::bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) < 0) return std::perror("bind"), 1;
    static char buffer[65536];
    while (true) {
        sockaddr_in from{};
        socklen_t length = sizeof from;
        const ssize_t n = ::recvfrom(fd, buffer, sizeof buffer, 0, reinterpret_cast<sockaddr *>(&from), &length);
        if (n >= 0) ::sendto(fd, buffer, static_cast<std::size_t>(n), 0, reinterpret_cast<sockaddr *>(&from), length);
    }
}

// Closed loop: each socket has one datagram out; one without a reply for 100 ms is sent again and counted as lost.
static int load(int port, int sockets, std::size_t bytes, int seconds) {
    const int poller = ::epoll_create1(0);
    const std::string message(bytes, 'u');
    std::vector<int> fds;
    std::vector<Clock::time_point> sent;
    auto address = loopback(port);
    for (int i = 0; i < sockets; ++i) {
        fds.push_back(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0));
        ::connect(fds[i], reinterpret_cast<sockaddr *>(&address), sizeof address);
        epoll_event event{.events = EPOLLIN, .data = {.u32 = static_cast<std::uint32_t>(i)}};
        ::epoll_ctl(poller, EPOLL_CTL_ADD, fds[i], &event);
        ::send(fds[i], message.data(), message.size(), 0);
        sent.push_back(Clock::now());
    }
    const auto start = Clock::now() + std::chrono::seconds(1), end = start + std::chrono::seconds(seconds);
    long replies = 0, lost = 0, wrong = 0;
    std::vector<char> buffer(65536);
    epoll_event events[256];
    for (auto now = Clock::now(); now < end; now = Clock::now()) {
        const int count = ::epoll_wait(poller, events, 256, 10);
        for (int k = 0; k < count; ++k) {
            const auto i = events[k].data.u32;
            const ssize_t n = ::recv(fds[i], buffer.data(), buffer.size(), 0);
            if (n < 0) continue;
            if (static_cast<std::size_t>(n) != bytes || buffer[0] != 'u') ++wrong;
            else if (now >= start) ++replies;
            ::send(fds[i], message.data(), message.size(), 0);
            sent[i] = now;
        }
        for (std::size_t i = 0; i < fds.size(); ++i)
            if (now - sent[i] > std::chrono::milliseconds(100)) ++lost, ::send(fds[i], message.data(), message.size(), 0), sent[i] = now;
    }
    std::printf("{\"rps\": %.1f, \"lost\": %ld, \"wrong\": %ld}\n", static_cast<double>(replies) / seconds, lost, wrong);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) return std::fprintf(stderr, "usage: udp <itda|ref|load> <port> [sockets] [bytes] [seconds]\n"), 2;
    const std::string mode = argv[1];
    const int port = std::atoi(argv[2]);
    if (mode == "ref") return reference(port);
    if (mode == "load") return load(port, argc > 3 ? std::atoi(argv[3]) : 64, argc > 4 ? std::stoul(argv[4]) : 64, argc > 5 ? std::atoi(argv[5]) : 8);
    itda::EventLoop loop;
    itda::UdpSocket socket(loop, "127.0.0.1", static_cast<std::uint16_t>(port));
    loop.spawn(echo(socket));
    loop.run();
}
