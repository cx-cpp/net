#include "ieum/itda/http.hpp"
#include <chrono>

namespace itda = ieum::itda;

int main() {
    // A coroutine handler can wait without blocking other connections.
    itda::http::run({.host = "0.0.0.0", .port = 8082}, [](itda::http::Request) -> itda::Async<itda::http::Response> {
        co_await itda::sleep_for(std::chrono::milliseconds(200));
        co_return itda::http::Response{.body = "done after 200 ms\n"};
    });
}
