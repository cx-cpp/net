#include "ieum/itda/http.hpp"
#include <cstdio>

namespace itda = ieum::itda;
using itda::http::Request, itda::http::Response;

int main(int argc, char **argv) {
    itda::http::Router router;
    // A body made piece by piece: curl -N http://127.0.0.1:8084/ticks
    router.get("/ticks", [](Request) {
        return Response::stream("text/plain", [n = 0]() mutable -> itda::Async<std::optional<std::string>> {
            if (n == 5) co_return std::nullopt;
            co_await itda::sleep_for(std::chrono::milliseconds(200));
            co_return "tick " + std::to_string(++n) + "\n";
        });
    });
    router.files("/static", argc > 1 ? argv[1] : "."); // ./build/http_files public
    std::puts("http://127.0.0.1:8084/ticks and /static/<file>");
    itda::http::run(8084, router);
}
