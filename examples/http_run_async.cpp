#include "ieum/net/http.hpp"
#include <chrono>

namespace net = ieum::net;
using net::http::Response;

// A coroutine handler can wait without blocking other connections.
net::Async<Response> slow() {
    co_await net::sleep_for(std::chrono::milliseconds(200));
    co_return Response::text("done after 200 ms\n");
}

int main() {
    net::http::Router router;
    router.get("/", slow);
    net::http::run({.host = "0.0.0.0", .port = 8082}, router);
}
