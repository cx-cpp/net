#include "ieum/itda/tcp.hpp"
#include <array>
#include <cstdlib>

namespace itda = ieum::itda;

itda::Task<> session(itda::TcpStream stream) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}

itda::Task<> serve(itda::EventLoop &loop, itda::TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

int main(int, char **argv) {
    itda::EventLoop loop;
    itda::TcpListener listener(loop, "127.0.0.1", static_cast<std::uint16_t>(std::atoi(argv[1])));
    loop.spawn(serve(loop, listener));
    loop.run();
}
