// Answers on one thread: usage: iouring_server <port>. "/" is 13 bytes, "/2k" 2 KiB and "/64k" 64 KiB.
#include <ieum/itda/http.hpp>
#include <cstdio>
#include <string>

using namespace ieum::itda;

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    http::Router router;
    router.get("/", [] { return http::Response::text("hello, world\n"); });
    router.get("/2k", [small = std::string(2 * 1024, 'x')] { return http::Response::text(small); });
    router.get("/64k", [big = std::string(64 * 1024, 'x')] { return http::Response::text(big); });
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", static_cast<std::uint16_t>(std::stoi(argv[1])));
    loop.spawn(http::serve(loop, listener, router));
    std::fputs(loop.uses_io_uring() ? "io_uring\n" : "epoll\n", stdout);
    std::fflush(stdout);
    loop.run();
}
