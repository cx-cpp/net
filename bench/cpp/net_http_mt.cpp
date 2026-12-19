#include "ieum/net/http.hpp"
#include <cstdlib>

namespace net = ieum::net;

// Usage: net_http_mt <port> <threads>
int main(int, char **argv) {
    net::http::run({.port = static_cast<std::uint16_t>(std::atoi(argv[1])), .threads = static_cast<std::size_t>(std::atoi(argv[2]))}, [](const net::http::Request &) {
        return net::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello, world\n"};
    });
}
