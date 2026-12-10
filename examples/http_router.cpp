#include "ieum/itda/http.hpp"
#include <chrono>

using namespace ieum::itda;
using http::Request, http::Response;

int main() {
    http::Router router;
    router.get("/", [](Request) { return Response::text("itda router example\n"); })
        .post("/echo", [](Request request) { return Response{.headers = {{"Content-Type", request.header("content-type", "application/octet-stream")}}, .body = std::move(request.body)}; })
        .get("/hello/:name", [](Request request) { return Response::text("hello, " + request.param("name") + "\n"); })
        .get("/search", [](Request request) { return Response::text("q=" + request.query("q", "(none)") + "\n"); })
        .get("/slow", [](Request) -> Async<Response> {
            co_await sleep_for(std::chrono::milliseconds(200));
            co_return Response::text("done after 200 ms\n");
        })
        .get("/headers", [](Request request) {
            std::string out;
            for (const auto &h : request.headers) out += h.name + ": " + h.value + "\n";
            return Response::text(out);
        });
    http::run({.port = 8081, .timeouts = {.idle = std::chrono::seconds(30), .header = std::chrono::seconds(5)}, .limits = {.max_connections = 10'000}}, router);
}
