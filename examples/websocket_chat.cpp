#include "ieum/itda/http.hpp"

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

itda::Async<> echo(http::WebSocket ws) {
    while (auto message = co_await ws.receive()) co_await ws.send("echo: " + *message);
}

itda::Async<> chat(http::Request request, http::WebSocket ws, http::Group room) {
    const std::string name = request.param("name");
    room.add(ws); // leaves by itself when the connection ends
    while (auto message = co_await ws.receive()) room.post(name + ": " + *message);
}

http::Response index() { return http::Response::text("websocket: /echo and /chat/<name>\n"); }

int main() {
    http::Group room;
    http::Router router;
    router.get("/", index).websocket("/echo", echo).websocket("/chat/:name", chat, room);
    http::run({.port = 8086, .threads = 4}, router);
}
