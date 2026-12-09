#include "ieum/itda/http.hpp"
#include <cstdlib>

namespace itda = ieum::itda;

// Usage: itda_http_mt <port> <threads>
int main(int, char **argv) {
    itda::http::run({.port = static_cast<std::uint16_t>(std::atoi(argv[1])), .threads = static_cast<std::size_t>(std::atoi(argv[2]))}, [](const itda::http::Request &) {
        return itda::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello, world\n"};
    });
}
