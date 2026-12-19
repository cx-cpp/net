#include "ieum/net/tcp.hpp"
#include <array>
#include <cstdlib>
#include <thread>
#include <vector>

namespace net = ieum::net;

net::Task<> session(net::TcpStream stream) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}

net::Task<> serve(net::EventLoop &loop, net::TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

void run_loop(std::uint16_t port) {
    net::EventLoop loop;
    net::TcpListener listener(loop, "127.0.0.1", port, 1024, true);
    loop.spawn(serve(loop, listener));
    loop.run();
}

// Usage: net_echo_mt <port> <threads>. One loop and one SO_REUSEPORT listener per thread, the shape http::run uses.
int main(int, char **argv) {
    const auto port = static_cast<std::uint16_t>(std::atoi(argv[1]));
    std::vector<std::thread> pool;
    for (int i = 1; i < std::atoi(argv[2]); ++i) pool.emplace_back(run_loop, port);
    run_loop(port);
    for (auto &t : pool) t.join();
}
