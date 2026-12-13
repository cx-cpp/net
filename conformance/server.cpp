// The server h2spec and the Autobahn Testsuite talk to; run.py starts it. It listens on 127.0.0.1 only.
// usage: itda_conformance_server <certificate> <private key>   (9500: HTTP and WebSocket, 9501: HTTPS)
#include <ieum/itda.hpp>
#include <ieum/itda/compress.hpp>
#include <ieum/itda/tls.hpp>
#include <cstdio>

using namespace ieum::itda;
using http::Request, http::Response;

Response hello() { return Response::text("hello\n"); }

// Echoes each message as the type it came in.
Async<> echo(http::WebSocket socket) {
    while (auto message = co_await socket.receive()) {
        if (socket.binary()) co_await socket.send_binary(*message);
        else co_await socket.send(*message);
    }
}

int main(int argc, char **argv) {
    if (argc != 3) return std::fputs("usage: itda_conformance_server <certificate> <private key>\n", stderr), 2;
    http::Router router;
    router.get("/", hello).post("/", hello).websocket("/echo", echo);
    const http::Limits limits{.max_message_size = 32 << 20, .max_send_queue = 64 << 20}; // Autobahn sends up to 16 MiB

    EventLoop loop;
    TlsContext context(argv[1], argv[2]);
    TcpListener plain(loop, "127.0.0.1", 9500), secure(loop, "127.0.0.1", 9501);
    loop.spawn(http::serve(loop, plain, router, {}, limits));
    loop.spawn(http::serve_tls(loop, secure, context, router, {}, limits));
    loop.run();
}
