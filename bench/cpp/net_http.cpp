#include "ieum/net/http.hpp"
#include <cstdlib>

namespace net = ieum::net;

net::Task<net::http::Response> handle(const net::http::Request &) { co_return net::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello, world\n"}; }

// IEUM_NET_SPIN_US and IEUM_NET_CPU turn on busy polling and CPU pinning, for perf/tail.py.
int main(int, char **argv) {
    net::EventLoop loop;
    if (const char *spin = std::getenv("IEUM_NET_SPIN_US")) loop.busy_poll(std::chrono::microseconds(std::atoi(spin)));
    if (const char *cpu = std::getenv("IEUM_NET_CPU")) net::pin_thread(std::atoi(cpu));
    net::TcpListener listener(loop, "127.0.0.1", static_cast<std::uint16_t>(std::atoi(argv[1])));
    loop.spawn(net::http::serve(loop, listener, handle));
    loop.run();
}
