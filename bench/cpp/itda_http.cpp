#include "ieum/itda/http.hpp"
#include <cstdlib>

namespace itda = ieum::itda;

itda::Task<itda::http::Response> handle(const itda::http::Request &) { co_return itda::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello, world\n"}; }

// ITDA_SPIN_US and ITDA_CPU turn on busy polling and CPU pinning, for perf/tail.py.
int main(int, char **argv) {
    itda::EventLoop loop;
    if (const char *spin = std::getenv("ITDA_SPIN_US")) loop.busy_poll(std::chrono::microseconds(std::atoi(spin)));
    if (const char *cpu = std::getenv("ITDA_CPU")) itda::pin_thread(std::atoi(cpu));
    itda::TcpListener listener(loop, "127.0.0.1", static_cast<std::uint16_t>(std::atoi(argv[1])));
    loop.spawn(itda::http::serve(loop, listener, handle));
    loop.run();
}
