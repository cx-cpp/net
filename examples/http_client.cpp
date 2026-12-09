#include "ieum/itda/http.hpp"
#include <cstdio>
#include <exception>

namespace itda = ieum::itda;

int main(int argc, char **argv) {
    try {
        const auto response = itda::block_on(itda::http::get(argc > 1 ? argv[1] : "http://127.0.0.1:8080/"));
        std::printf("%d\n%s", response.status, response.body.c_str());
    } catch (const std::exception &error) {
        std::fprintf(stderr, "failed: %s\n", error.what());
        return 1;
    }
}
