#include "ieum/itda/http.hpp"
#include <chrono>

using namespace ieum::itda;
using http::Request, http::Response;

Response index() { return Response::text("itda router example\n"); }
Response echo(Request request) { return Response{.headers = {{"Content-Type", request.header("content-type", "application/octet-stream")}}, .body = std::move(request.body)}; }
Response hello(Request request) { return Response::text("hello, " + request.param("name") + "\n"); }
Response search(Request request) { return Response::text("q=" + request.query("q", "(none)") + "\n"); }

Async<Response> slow() {
    co_await sleep_for(std::chrono::milliseconds(200));
    co_return Response::text("done after 200 ms\n");
}

// curl --data-binary @file localhost:8081/upload
Async<Response> upload(Request, http::Body body) {
    std::size_t size = 0;
    while (auto piece = co_await body.next()) size += piece->size();
    co_return Response::text("received " + std::to_string(size) + " bytes\n");
}

Response headers(Request request) {
    std::string out;
    for (const auto &h : request.headers) out += h.name + ": " + h.value + "\n";
    return Response::text(out);
}

int main() {
    http::Router router;
    router.get("/", index);
    router.post("/echo", echo);
    router.get("/hello/:name", hello);
    router.get("/search", search);
    router.get("/slow", slow);
    router.get("/headers", headers);
    router.post("/upload", upload);
    http::run({.port = 8081, .timeouts = {.idle = std::chrono::seconds(30), .header = std::chrono::seconds(5)}, .limits = {.max_connections = 10'000}}, router);
}
