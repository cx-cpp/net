#include "ieum/itda/tls.hpp"
#include <cstdio>

namespace http = ieum::itda::http;

http::Response hello() { return http::Response::text("hello over tls from itda\n"); }

// usage: https_server cert.pem key.pem   (HTTPS with HTTP/2 on https://127.0.0.1:8443)
int main(int argc, char **argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: %s cert.pem key.pem\n", argv[0]); return 2; }
    http::Router router;
    router.get("/", hello);
    http::run({.port = 8443, .limits = {.http2 = true}, .certificate = argv[1], .private_key = argv[2]}, router);
}
