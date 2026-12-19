#include "ieum/net/http.hpp"
#include <cstdio>
#include <exception>

namespace net = ieum::net;

int main(int argc, char **argv) {
    try {
        const auto response = net::block_on(net::http::get(argc > 1 ? argv[1] : "http://127.0.0.1:8080/"));
        std::printf("%d\n%s", response.status, response.body.c_str());
    } catch (const std::exception &error) {
        std::fprintf(stderr, "failed: %s\n", error.what());
        return 1;
    }
}
