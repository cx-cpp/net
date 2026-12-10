#include "ieum/itda/http.hpp"
#include <chrono>

namespace itda = ieum::itda;
using itda::http::Response;

// A coroutine handler can wait without blocking other connections.
itda::Async<Response> slow() {
    co_await itda::sleep_for(std::chrono::milliseconds(200));
    co_return Response::text("done after 200 ms\n");
}

int main() {
    itda::http::Router router;
    router.get("/", slow);
    itda::http::run({.host = "0.0.0.0", .port = 8082}, router);
}
