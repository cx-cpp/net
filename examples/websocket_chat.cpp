#include "ieum/itda/http.hpp"
#include <vector>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

struct Room { std::vector<http::WebSocket> members; };

itda::Async<> echo(http::WebSocket ws) {
    while (auto message = co_await ws.receive()) co_await ws.send("echo: " + *message);
}

itda::Async<> chat(http::Request request, http::WebSocket ws, itda::State<Room> room) {
    const std::string name = request.param("name");
    room->members.push_back(ws);
    while (auto message = co_await ws.receive())
        for (auto &member : room->members) member.post(name + ": " + *message);
    std::erase(room->members, ws);
}

http::Response index() { return http::Response::text("websocket: /echo and /chat/<name>\n"); }

int main() {
    itda::State<Room> room;
    http::Router router;
    router.get("/", index).websocket("/echo", echo).websocket("/chat/:name", chat, room);
    http::run(8086, router);
}
