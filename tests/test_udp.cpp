#include "ieum/itda.hpp"
#include <cstdio>
#include <cstdlib>
#include <system_error>

using namespace ieum::itda;

#define CHECK(...) do { if (!(__VA_ARGS__)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #__VA_ARGS__); std::exit(1); } } while (0)

// Sends back what arrives, to wherever it came from, until "stop".
Task<> echo(UdpSocket &socket) {
    while (true) {
        const Datagram in = co_await socket.receive();
        if (in.data == "stop") co_return;
        co_await socket.send_to(in.data, in.host, in.port);
    }
}

Task<> talk(EventLoop &loop, std::string server, std::string from, std::uint16_t port, std::string seen) {
    UdpSocket socket(loop, from, 0);
    CHECK(socket.port() != 0);
    for (const std::string &text : {std::string("hello"), std::string(), std::string("a\0b", 3), std::string(60'000, 'x')}) {
        co_await socket.send_to(text, server, port);
        const Datagram back = co_await socket.receive(Clock::now() + std::chrono::seconds(2));
        CHECK(back.data == text && back.host == seen && back.port == port);
    }
    bool timed_out = false;
    try { co_await socket.receive(Clock::now() + std::chrono::milliseconds(30)); }
    catch (const std::system_error &e) { timed_out = e.code() == std::errc::timed_out; }
    CHECK(timed_out);
    bool too_large = false;
    try { co_await socket.send_to(std::string(70'000, 'x'), server, port); }
    catch (const std::system_error &e) { too_large = e.code() == std::errc::message_size; }
    CHECK(too_large);
    bool bad = false;
    try { co_await socket.send_to("x", "localhost", port); } catch (const std::invalid_argument &) { bad = true; }
    CHECK(bad);
    co_await socket.send_to("stop", server, port);
}

Task<> exchange(EventLoop &loop, std::string bound, std::string server, std::string from, std::string seen) {
    UdpSocket socket(loop, bound, 0);
    loop.spawn(talk(loop, server, from, socket.port(), seen));
    co_await echo(socket);
    loop.stop();
}

int main() {
    // The last two: a "::" socket with an IPv4 peer, from each side.
    const char *cases[][4] = {{"127.0.0.1", "127.0.0.1", "127.0.0.1", "127.0.0.1"}, {"::1", "::1", "::1", "::1"},
                              {"::", "127.0.0.1", "127.0.0.1", "127.0.0.1"}, {"127.0.0.1", "127.0.0.1", "::", "127.0.0.1"}};
    for (const auto &c : cases) {
        EventLoop loop;
        loop.spawn(exchange(loop, c[0], c[1], c[2], c[3]));
        loop.run();
    }
    bool taken = false;
    {
        EventLoop loop;
        UdpSocket first(loop, "127.0.0.1", 0);
        try { UdpSocket second(loop, "127.0.0.1", first.port()); } catch (const std::system_error &) { taken = true; }
    }
    CHECK(taken);
    std::puts("all udp tests passed");
}
