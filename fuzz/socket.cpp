// The HTTP/1.1 server on a real socket, which covers the event loop, partial sends and sendfile. The first byte picks how the
// client behaves: the size of its writes (low 6 bits), whether it reads the reply (bit 6) and whether it leaves early (bit 7).
#include "http1_internal.hpp"
#include "tree.hpp"
#include <algorithm>
#include <array>
#include <fcntl.h>
#include <sys/socket.h>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

namespace {
itda::Task<> serve(itda::TcpStream stream, const http::Handler &handler) {
    http::detail::Shared shared{handler, {}};
    shared.active = 1;
    http::detail::Live live(shared, stream.fd());
    try { co_await http::detail::exchange(stream, handler, {.write = std::chrono::milliseconds(20), .handler = std::chrono::milliseconds(0)}, {}, live); }
    catch (const std::system_error &) {}
}

itda::Task<> drain(itda::TcpStream &stream) {
    std::array<std::byte, 4096> buffer;
    try { while (co_await stream.read_some(buffer, itda::Clock::now() + std::chrono::milliseconds(100))) {} }
    catch (const std::system_error &) {}
}

itda::Task<> client(itda::EventLoop &loop, itda::TcpStream stream, std::string_view input, std::uint8_t how) {
    const std::size_t piece = how & 0x3f ? (how & 0x3f) * 3 : 65536;
    try {
        while (!input.empty()) {
            const auto part = input.substr(0, piece);
            co_await stream.write_all(std::as_bytes(std::span(part)), itda::Clock::now() + std::chrono::milliseconds(100));
            input.remove_prefix(part.size());
            co_await itda::sleep_for(std::chrono::milliseconds(0));
        }
        ::shutdown(stream.fd(), SHUT_WR);
        if (how & 0x80) { // takes a little and hangs up in the middle
            std::array<std::byte, 64> buffer;
            co_await stream.read_some(buffer, itda::Clock::now() + std::chrono::milliseconds(100));
        } else if (how & 0x40) co_await itda::sleep_for(std::chrono::milliseconds(40)); // does not read for longer than the write limit
        else co_await drain(stream);
    } catch (const std::system_error &) {}
    stream.close();
    co_await itda::sleep_for(std::chrono::milliseconds(1)); // the server finishes with a closed peer
    loop.stop();
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    if (!size) return 0;
    static const Tree tree;
    static const http::Handler handler = [] {
        http::Router router;
        router.post("/", [](http::Request r) { return http::Response::text(r.body); }).files("/static", tree.root);
        return http::Handler(router);
    }();
    int fds[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) != 0) std::abort();
    itda::EventLoop loop;
    loop.spawn(serve(itda::TcpStream(loop, fds[0]), handler));
    loop.spawn(client(loop, itda::TcpStream(loop, fds[1]), {reinterpret_cast<const char *>(data) + 1, size - 1}, data[0]));
    loop.run();
    return 0;
}
