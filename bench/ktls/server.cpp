// Serves a directory on one thread: usage: ktls_server <port> <dir> http|https|ktls <certificate> <key>
#include <ieum/itda/tls.hpp>
#include <string>

using namespace ieum::itda;

int main(int argc, char **argv) {
    if (argc != 6) return 2;
    const std::string mode = argv[3];
    http::Router router;
    router.files("/", argv[2]);
    TlsContext context(argv[4], argv[5]);
    if (mode == "ktls" && !context.enable_ktls()) return 3;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", static_cast<std::uint16_t>(std::stoi(argv[1])));
    loop.spawn(mode == "http" ? http::serve(loop, listener, router) : http::serve_tls(loop, listener, context, router));
    loop.run();
}
