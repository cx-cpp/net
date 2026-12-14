// HTTP on 9100, HTTPS on 9101 and UDP echo on 9102. Needs the compression module. usage: soak_server <dir of files, with cert.pem and key.pem>
#include <ieum/itda.hpp>
#include <ieum/itda/compress.hpp>
#include <ieum/itda/udp.hpp>
#include <ieum/itda/password.hpp>
#include <ieum/itda/tls.hpp>
#include <cstdio>
#include <thread>

using namespace ieum::itda;
using http::Request, http::Response;

constexpr int port = 9100, tls_port = 9101, udp_port = 9102;

Response hello(Request request) { return Response::text("hello, " + request.param("name") + "\n"); }
Response echo(Request request) { return Response{.headers = {{"Content-Type", request.header("content-type", "application/octet-stream")}}, .body = std::move(request.body)}; }
Response data() { return Response::json(Json{{"ok", true}, {"list", Json::array({1, 2, 3})}}); }
Response fail() { throw http::Error(418, "teapot"); }

Async<Response> slow() {
    co_await sleep_for(std::chrono::milliseconds(20));
    co_return Response::text("slow\n");
}

Async<Response> stuck() { // longer than the handler limit: 503 and close
    co_await sleep_for(std::chrono::seconds(3));
    co_return Response::text("late\n");
}

Async<Response> upload(Request, http::Body body) { // reads it all
    std::size_t size = 0;
    while (auto piece = co_await body.next()) size += piece->size();
    co_return Response::text(std::to_string(size) + "\n");
}

Async<Response> peek(Request, http::Body body) { // answers after the first piece and leaves the rest
    auto piece = co_await body.next();
    co_return Response::text(std::to_string(piece ? piece->size() : 0) + "\n");
}

Response ticks() {
    return Response::stream("text/plain", [n = 0]() mutable -> Async<std::optional<std::string>> {
        if (n == 20) co_return std::nullopt;
        co_await sleep_for(std::chrono::milliseconds(5));
        co_return std::string(1000, 'a' + ++n % 26);
    });
}

Async<Response> self() { // the client talking to this same server
    auto reply = co_await http::get("http://127.0.0.1:" + std::to_string(port) + "/hello/self");
    co_return Response::text("self: " + reply.body);
}

Response big() { // large enough to be compressed on another thread
    static const std::string text = [] {
        std::string out;
        for (int i = 0; out.size() < 300'000; ++i) out += "line " + std::to_string(i * 7919 % 100'000) + " of the big response\n";
        return out;
    }();
    return Response::text(text);
}

Async<> udp_echo(UdpSocket &socket) {
    while (true) {
        auto datagram = co_await socket.receive();
        co_await socket.send_to(std::move(datagram.data), std::move(datagram.host), datagram.port);
    }
}

Async<> ws_echo(http::WebSocket ws) {
    while (auto message = co_await ws.receive()) co_await ws.send(*message);
}

Async<> ws_chat(Request request, http::WebSocket ws, http::Group room) {
    const std::string name = request.param("name");
    room.add(ws);
    while (auto message = co_await ws.receive()) room.post(name + ": " + *message);
}

// What a service adds: login with a hashed password, sessions, uploads, a gate and a middleware around everything.
struct Account { std::string dir, stored; };

Async<Response> login(Request request, State<Account> account, http::Sessions sessions) {
    if (!co_await verify_password(request.body, account->stored)) co_return Response::text("wrong\n", 401);
    Response response = Response::text("ok\n");
    sessions.start(response, Json{{"user", "soak"}, {"filler", std::string(500, 's')}});
    co_return response;
}
Response me(Request request, http::Sessions sessions) {
    return sessions.get(request) ? Response::text("me\n") : Response::text("who\n", 401);
}
Response logout(Request request, http::Sessions sessions) {
    Response response = Response::text("bye\n");
    sessions.end(request, response);
    return response;
}
Response limited() { return Response::text("in\n"); }
Response wild(Request request) { return Response::text(request.param("rest") + " " + request.remote_address + " " + request.cookie("c") + "\n"); }
Response parts(Request request) { return Response::text(std::to_string(request.multipart().size()) + "\n"); }
Async<Response> form(Request request, http::Body body) {
    http::Multipart multipart(request, std::move(body));
    std::size_t count = 0, size = 0;
    while (co_await multipart.next()) {
        ++count;
        while (auto piece = co_await multipart.read()) size += piece->size();
    }
    co_return Response::text(std::to_string(count) + " " + std::to_string(size) + "\n");
}
Async<Response> self_tls(State<Account> account) { // the client over TLS: sessions are resumed, and certificates checked
    http::ClientOptions options;
    options.ca_file = account->dir + "/cert.pem";
    auto reply = co_await http::get("https://localhost:" + std::to_string(tls_port) + "/hello/tls", options);
    co_return Response::text("self: " + reply.body);
}
Async<Response> around(Request request, http::Next next) {
    auto response = co_await next(std::move(request));
    response.headers.push_back({"X-Around", "1"});
    co_return response;
}

Async<> reload_now_and_then(std::shared_ptr<TlsContext> context) {
    while (true) {
        co_await sleep_for(std::chrono::seconds(20));
        context->reload();
    }
}

int main(int argc, char **argv) {
    const std::string dir = argc > 1 ? argv[1] : ".";
    http::Group room;
    http::Router router;
    const State<Account> account;
    account->dir = dir;
    account->stored = block_on(hash_password("open sesame"));
    const http::Sessions sessions({.idle = std::chrono::seconds(60), .max_sessions = 2000, .secure = false});
    router.use(http::cors({.origins = {"https://app.example"}, .credentials = true}));
    router.use(http::rate_limit({.requests = 50, .per = std::chrono::seconds(10),
                                 .key = [](const Request &r) { return r.path() == "/limited" ? r.header("x-client") : std::string(); }, .max_keys = 1000}));
    router.use([](const Request &r) { return r.has_header("x-deny") ? std::optional(Response::text("denied\n", 403)) : std::nullopt; });
    router.use(around);
    router.post("/login", login, account, sessions).get("/me", me, sessions).post("/logout", logout, sessions);
    router.get("/limited", limited).get("/w/*rest", wild).post("/parts", parts).post("/form", form).get("/self-tls", self_tls, account);
    router.get("/hello/:name", hello).post("/echo", echo).get("/data", data).get("/fail", fail).get("/slow", slow).get("/stuck", stuck);
    router.get("/big", big);
    router.post("/upload", upload).post("/peek", peek).get("/ticks", ticks).get("/self", self);
    router.websocket("/echo", ws_echo).websocket("/chat/:name", ws_chat, room);
    router.files("/static", dir);

    // HTTPS on a loop of its own, with the certificate read again every 20 seconds.
    const auto context = std::make_shared<TlsContext>(dir + "/cert.pem", dir + "/key.pem");
    EventLoop secure;
    std::thread tls([&] {
        TcpListener listener(secure, "127.0.0.1", tls_port);
        secure.spawn(http::serve_tls(secure, listener, *context, router,
                                     {.idle = std::chrono::seconds(5), .header = std::chrono::seconds(2), .body = std::chrono::seconds(3), .write = std::chrono::seconds(5), .handshake = std::chrono::seconds(2), .handler = std::chrono::seconds(2), .ping = std::chrono::seconds(5)}));
        secure.spawn(reload_now_and_then(context));
        UdpSocket udp(secure, "127.0.0.1", udp_port);
        secure.spawn(udp_echo(udp));
        secure.run();
    });
    http::run({.port = port,
               .threads = 4,
               .timeouts = {.idle = std::chrono::seconds(5), .header = std::chrono::seconds(2), .body = std::chrono::seconds(3), .write = std::chrono::seconds(5), .handler = std::chrono::seconds(1), .ping = std::chrono::seconds(5)},
               .limits = {.max_connections = 3000}},
              router);
    secure.stop();
    tls.join();
    std::printf("stopped\n");
}
