// One whole server connection: HTTP/1.1, HTTP/2 after its preface, and WebSocket after an upgrade.
#include "fake_stream.hpp"
#include "http1_internal.hpp"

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

itda::Task<> session(itda::EventLoop &loop, FakeStream &fake, const http::Handler &handler) {
    try { co_await http::detail::exchange(fake, handler, {.handler = std::chrono::milliseconds(0)}, {.max_streamed_body = 100'000}); }
    catch (const std::system_error &) {} // as the server does: anything else is a finding
    loop.stop();
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    static const http::Handler handler = [] {
        http::Router router;
        router.get("/", hello).get("/a/:id", hello).post("/json", json).get("/stream", stream).post("/upload", upload).websocket("/ws", echo);
        return http::Handler(router);
    }();
    FakeStream fake(data, size);
    itda::EventLoop loop;
    loop.spawn(session(loop, fake, handler));
    loop.run();
    return 0;
}
