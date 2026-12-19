#include "ieum/net/http.hpp"
#include <cstdio>

namespace net = ieum::net;
using net::http::Response;

// A body made piece by piece: curl -N http://127.0.0.1:8084/ticks
Response ticks() {
    return Response::stream("text/plain", [n = 0]() mutable -> net::Async<std::optional<std::string>> {
        if (n == 5) co_return std::nullopt;
        co_await net::sleep_for(std::chrono::milliseconds(200));
        co_return "tick " + std::to_string(++n) + "\n";
    });
}

int main(int argc, char **argv) {
    net::http::Router router;
    router.get("/ticks", ticks);
    router.files("/static", argc > 1 ? argv[1] : "."); // ./build/http_files public
    std::puts("http://127.0.0.1:8084/ticks and /static/<file>");
    net::http::run(8084, router);
}
