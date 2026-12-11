#include <ieum/itda.hpp>
#include <cstdio>

using namespace ieum::itda;
using http::Request, http::Response;

constexpr int port = 9100;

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

Async<> ws_echo(http::WebSocket ws) {
    while (auto message = co_await ws.receive()) co_await ws.send(*message);
}

Async<> ws_chat(Request request, http::WebSocket ws, http::Group room) {
    const std::string name = request.param("name");
    room.add(ws);
    while (auto message = co_await ws.receive()) room.post(name + ": " + *message);
}

int main(int argc, char **argv) {
    http::Group room;
    http::Router router;
    router.get("/hello/:name", hello).post("/echo", echo).get("/data", data).get("/fail", fail).get("/slow", slow).get("/stuck", stuck);
    router.post("/upload", upload).post("/peek", peek).get("/ticks", ticks).get("/self", self);
    router.websocket("/echo", ws_echo).websocket("/chat/:name", ws_chat, room);
    router.files("/static", argc > 1 ? argv[1] : ".");
    http::run({.port = port,
               .threads = 4,
               .timeouts = {.idle = std::chrono::seconds(5), .header = std::chrono::seconds(2), .body = std::chrono::seconds(3), .write = std::chrono::seconds(5), .handler = std::chrono::seconds(1), .ping = std::chrono::seconds(5)},
               .limits = {.max_connections = 3000}},
              router);
}
