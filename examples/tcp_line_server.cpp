#include "ieum/itda/tcp.hpp"
#include <array>
#include <cstdio>
#include <string>
#include <system_error>

using namespace ieum::itda;

// Upper-cases each line; a client that stays silent for 5 seconds is disconnected.
Async<> session(TcpStream stream) {
    std::array<std::byte, 1024> chunk;
    std::string pending;
    try {
        while (true) {
            const auto n = co_await stream.read_some(chunk, Clock::now() + std::chrono::seconds(5));
            if (n == 0) co_return; // the peer closed
            pending.append(reinterpret_cast<const char *>(chunk.data()), n);
            for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
                std::string line = pending.substr(0, end + 1);
                pending.erase(0, end + 1);
                for (auto &c : line) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                co_await stream.write_all(std::as_bytes(std::span(line)), Clock::now() + std::chrono::seconds(5));
            }
        }
    } catch (const std::system_error &e) {
        if (e.code() != std::errc::timed_out) std::fprintf(stderr, "connection error: %s\n", e.what());
    }
}

Async<> accept_loop(EventLoop &loop, TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

int main() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 9001);
    std::printf("line server on 127.0.0.1:%u\n", unsigned{listener.port()});
    std::fflush(stdout);
    loop.spawn(accept_loop(loop, listener));
    loop.run();
}
