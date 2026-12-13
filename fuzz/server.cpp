// One whole server connection: HTTP/1.1, HTTP/2 after its preface, and WebSocket after an upgrade.
#include "fake_stream.hpp"
#include "http1_internal.hpp"
#include "tree.hpp"

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

namespace {
http::Response hello(http::Request r) { return http::Response::text(r.header("x") + r.query("q") + r.path()); }
itda::Task<http::Response> json(http::Request r) { co_return http::Response::json(r.json()); }
http::Response stream(http::Request) {
    return http::Response::stream("text/plain", [n = 0]() mutable -> std::optional<std::string> {
        if (n == 3) return std::nullopt;
        return std::string(static_cast<std::size_t>(++n) * 20'000, 's');
    });
}
itda::Task<http::Response> upload(http::Request, http::Body body) {
    std::size_t size = 0;
    while (auto piece = co_await body.next()) size += piece->size();
    co_return http::Response::text(std::to_string(size));
}
itda::Task<> echo(http::WebSocket ws) {
    while (auto message = co_await ws.receive()) co_await ws.send(*message);
}
// The rest of the WebSocket API, chosen by what the peer says.
itda::Task<> talk(http::Request request, http::WebSocket ws) {
    http::Group group;
    group.add(ws);
    group.add(ws);
    ws.post(request.path());
    while (auto message = co_await ws.receive()) {
        const char order = message->empty() ? 0 : (*message)[0];
        if (order == 'c') ws.close(1000, std::string(message->size() * 40, 'r'));
        else if (order == 'b') co_await ws.send_binary(*message);
        else if (order == 'g') group.post(*message), group.post_binary(*message);
        else if (order == 'x') group.remove(ws);
        else if (order == 'p') ws.post_binary(std::string(70'000, 'p'));
        else if (order == 'q') co_return;
        else if (order == 't') throw std::runtime_error("handler");
        else co_await ws.send(std::to_string(ws.binary()) + std::to_string(ws.is_open()) + std::to_string(ws.close_code()) + std::to_string(group.members().size()));
    }
}
itda::Task<> shout(http::WebSocket ws) { // never receives
    for (int i = 0; i < 3; ++i) co_await ws.send(std::string(200, 's'));
    co_await itda::sleep_for(std::chrono::milliseconds(3));
}
http::Response reflect(http::Request r) {
    http::Response response = http::Response::text(std::to_string(r.query_int("n", 7)) + (r.has_query("v") ? "v" : "") + (r.has_header("x") ? "x" : ""));
    response.headers.push_back({"x-reflect", r.query("v", r.header("x"))}); // what a careless handler does
    return response;
}
http::Response number(http::Request r) { return http::Response::text(std::to_string(r.param_int("id")) + (r.has_param("id") ? "!" : ""), 201); }
itda::Task<http::Response> slow(http::Request) {
    co_await itda::sleep_for(std::chrono::milliseconds(3));
    co_return http::Response::text("late");
}
itda::Task<http::Response> ignore(http::Request, http::Body body) { // answers without reading all of it
    co_await body.next();
    throw std::runtime_error("handler");
}

itda::Task<http::Response> form(http::Request request, http::Body body) {
    http::Multipart parts(request, std::move(body));
    std::string out;
    while (auto part = co_await parts.next()) {
        out += part->name;
        while (auto piece = co_await parts.read()) out += std::to_string(piece->size());
    }
    co_return http::Response::text(out);
}
http::Response whole_form(http::Request r) {
    std::string out;
    for (const auto &part : r.multipart()) out += part.name + std::to_string(part.data.size());
    return http::Response::text(out);
}
http::Response rest(http::Request r) {
    http::Response response = http::Response::text(r.param("rest") + r.cookie("c") + r.remote_address);
    try { response.set_cookie({.name = r.query("n", "c"), .value = r.query("v", r.cookie("c"))}); } catch (const std::invalid_argument &) {}
    return response;
}

itda::Task<> session(itda::EventLoop &loop, FakeStream &fake, const http::Handler &handler) {
    const http::Timeouts limits{.write = std::chrono::milliseconds(20), .handler = std::chrono::milliseconds(1), .ping = std::chrono::milliseconds(1000)};
    http::detail::Shared shared{handler, limits};
    shared.active = 1;
    http::detail::Live live(shared, -1);
    try { co_await http::detail::exchange(fake, handler, limits, {.max_streamed_body = 100'000, .max_message_size = 1000, .max_send_queue = 100'000}, live); }
    catch (const std::system_error &) {} // as the server does: anything else is a finding
    loop.stop();
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    static const http::Handler handler = [] {
        static const Tree tree;
        http::Router router;
        router.get("/", hello).get("/a/:id", hello).post("/json", json).get("/stream", stream).post("/upload", upload).websocket("/ws", echo).websocket("/talk", talk).websocket("/shout", shout);
        router.allow_origin("http://ok").files("/static", tree.root);
        router.use(http::cors({.origins = {"http://ok"}}));
        router.use([](const http::Request &r) { return r.has_header("x-deny") ? std::optional(http::Response::text("no", 401)) : std::nullopt; });
        router.post("/form", form).post("/parts", whole_form).get("/w/*rest", rest);
        router.get("/reflect", reflect).get("/n/:id", number).get("/slow", slow).put("/ignore", ignore);
        return http::Handler(router);
    }();
    FakeStream fake(data, size);
    itda::EventLoop loop;
    loop.spawn(session(loop, fake, handler));
    loop.run();
    return 0;
}
