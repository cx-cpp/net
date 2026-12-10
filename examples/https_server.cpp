#include "ieum/itda/tls.hpp"
#include <cstdio>

namespace itda = ieum::itda;

itda::Async<itda::http::Response> handle(const itda::http::Request &) { co_return itda::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello over tls from itda\n"}; }

// usage: https_server cert.pem key.pem
int main(int argc, char **argv) {
    if (argc != 3) { std::fprintf(stderr, "usage: %s cert.pem key.pem\n", argv[0]); return 2; }
    itda::EventLoop loop;
    itda::TlsContext context(argv[1], argv[2]);
    itda::TcpListener listener(loop, "127.0.0.1", 8443);
    std::printf("https server on https://127.0.0.1:%u\n", unsigned{listener.port()});
    std::fflush(stdout);
    loop.spawn(itda::http::serve_tls(loop, listener, context, handle));
    loop.run();
}
