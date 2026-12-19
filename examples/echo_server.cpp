#include "ieum/net/tcp.hpp"
#include <array>
#include <cstdio>

namespace net = ieum::net;

net::Async<> session(net::TcpStream stream) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}

net::Async<> serve(net::EventLoop &loop, net::TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

int main() {
    net::EventLoop loop;
    net::TcpListener listener(loop, "127.0.0.1", 9000);
    std::printf("echo server on 127.0.0.1:%u\n", unsigned{listener.port()});
    std::fflush(stdout);
    loop.spawn(serve(loop, listener));
    loop.run();
}
