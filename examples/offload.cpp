#include <ieum/net/http.hpp>
#include <ieum/net/offload.hpp>

#include <chrono>
#include <cstdio>
#include <thread>

namespace net = ieum::net;
namespace concurrency = ieum::concurrency;
using net::http::Request, net::http::Response;

Response fast(Request) { return Response::text("fast\n"); }

net::Async<Response> slow(Request, concurrency::Pool pool) {
    // A blocking call that would stop every connection if it ran on the event loop.
    const auto text = co_await net::offload(pool, [] {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        return std::string("done on a worker\n");
    });
    co_return Response::text(text);
}

int main() {
    net::http::Router router;
    router.get("/", fast).get("/slow", slow, concurrency::Pool(4));
    std::puts("http://127.0.0.1:8085/ and /slow");
    net::http::run(8085, router);
}
