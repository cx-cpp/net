#include "ieum/net/tcp.hpp"
#include <array>
#include <cstdlib>

namespace net = ieum::net;

net::Task<> session(net::TcpStream stream) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}

net::Task<> serve(net::EventLoop &loop, net::TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

int main(int, char **argv) {
    net::EventLoop loop;
    net::TcpListener listener(loop, "127.0.0.1", static_cast<std::uint16_t>(std::atoi(argv[1])));
    loop.spawn(serve(loop, listener));
    loop.run();
}
