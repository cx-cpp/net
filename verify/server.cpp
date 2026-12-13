// A server with the features to check switched on; check.py starts it and talks to it with other programs.
// It listens on 127.0.0.1 only. usage: itda_verify_server <port> <certificate dir> <public dir>
// port: HTTP, port+1: HTTPS asking for client certificates, port+2: HTTPS whose certificate is revoked.
#include <ieum/itda.hpp>
#include <ieum/itda/compress.hpp>
#include <ieum/itda/tls.hpp>
#include <cstdio>

using namespace ieum::itda;
using http::Request, http::Response;

Response hello() { return Response::text("hello\n"); }
Response whoami(Request request) { return Response::text("client=[" + request.client_name + "]\n"); }

Async<> echo(http::WebSocket socket) {
    while (auto message = co_await socket.receive()) co_await socket.send(*message);
}

// Uses the HTTP client on ?url= and reports what it got: ?max= body limit, ?ca= and ?crl= for https.
Async<Response> get(Request request) {
    http::ClientOptions options;
    options.max_response_body = static_cast<std::size_t>(request.query_int("max", 1024 * 1024));
    options.ca_file = request.query("ca");
    options.crl_file = request.query("crl");
    try {
        const auto reply = co_await http::get(request.query("url"), options);
        co_return Response::text("status=" + std::to_string(reply.status) + " bytes=" + std::to_string(reply.body.size()) + " start=" + reply.body.substr(0, 40));
    } catch (const std::exception &error) { co_return Response::text(std::string("error=") + error.what()); }
}

// Uses the WebSocket client on ?url=, offering the subprotocol "chat": sends 5000 bytes and waits for them to come back.
Async<Response> ws_client(Request request) {
    http::ClientOptions options;
    options.protocols = {"chat"};
    options.ca_file = request.query("ca");
    try {
        auto socket = co_await http::connect_websocket(request.query("url"), options);
        const std::string message(5000, 'z');
        co_await socket.send(message);
        const auto back = co_await socket.receive();
        co_return Response::text("protocol=" + socket.protocol() + " echoed=" + (back == message ? "yes" : "no"));
    } catch (const std::exception &error) { co_return Response::text(std::string("error=") + error.what()); }
}

// Sends a line to ?port=, closes only its sending side and reads the answer.
Async<Response> half_close(Request request) {
    TcpStream stream = co_await connect("127.0.0.1", static_cast<std::uint16_t>(request.query_int("port")));
    const std::string line = "question\n";
    co_await stream.write_all(std::as_bytes(std::span(line)));
    stream.shutdown_send();
    std::string answer;
    char buffer[256];
    while (const auto n = co_await stream.read_some(std::as_writable_bytes(std::span(buffer)), Clock::now() + std::chrono::seconds(2))) answer.append(buffer, n);
    co_return Response::text("answer=" + answer);
}

int main(int argc, char **argv) {
    if (argc != 4) return std::fputs("usage: itda_verify_server <port> <certificate dir> <public dir>\n", stderr), 2;
    const auto port = static_cast<std::uint16_t>(std::stoi(argv[1]));
    const std::string certs = std::string(argv[2]) + "/";

    http::Router router;
    router.get("/hello", hello).get("/whoami", whoami).get("/get", get).get("/ws-client", ws_client).get("/half", half_close);
    router.subprotocol("chat").websocket("/ws", echo);
    router.files("/static", argv[3], "max-age=60");

    TlsContext asking(certs + "server.pem", certs + "server.key");
    asking.request_client_certificate(certs + "ca.pem");
    asking.add_revocation_list(certs + "ca.crl");
    TlsContext revoked(certs + "revoked.pem", certs + "revoked.key");

    EventLoop loop;
    TcpListener plain(loop, "127.0.0.1", port), tls(loop, "127.0.0.1", port + 1), bad(loop, "127.0.0.1", port + 2);
    loop.spawn(http::serve(loop, plain, router));
    loop.spawn(http::serve_tls(loop, tls, asking, router));
    loop.spawn(http::serve_tls(loop, bad, revoked, router));
    std::printf("listening on 127.0.0.1:%d (http), :%d and :%d (https)\n", port, port + 1, port + 2);
    std::fflush(stdout);
    loop.run();
}
