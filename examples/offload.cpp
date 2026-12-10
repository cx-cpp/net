#include <ieum/itda/http.hpp>
#include <ieum/itda/offload.hpp>

#include <chrono>
#include <cstdio>
#include <thread>

namespace itda = ieum::itda;
namespace dure = ieum::dure;
using itda::http::Request, itda::http::Response;

Response fast(Request) { return Response::text("fast\n"); }

itda::Async<Response> slow(Request, dure::Pool pool) {
    // A blocking call that would stop every connection if it ran on the event loop.
    const auto text = co_await itda::offload(pool, [] {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        return std::string("done on a worker\n");
    });
    co_return Response::text(text);
}

int main() {
    itda::http::Router router;
    router.get("/", fast).get("/slow", slow, dure::Pool(4));
    std::puts("http://127.0.0.1:8085/ and /slow");
    itda::http::run(8085, router);
}
