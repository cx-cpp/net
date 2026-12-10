#include <ieum/itda.hpp>

using namespace ieum::itda;
using http::Request, http::Response;

Response status() { return Response::json(Json{{"service", "itda"}, {"ok", true}}); }

Response greet(Request request) {
    const Json body = request.json(); // a body that is not JSON is answered with 400
    if (!body.contains("name")) return Response::json(Json{{"error", "name is required"}}, 400);
    return Response::json(Json{{"hello", body["name"].as_string()}, {"tags", Json::array({"a", "b"})}}, 201);
}

int main() {
    http::Router router;
    router.get("/", status);
    router.post("/greet", greet);
    http::run({.port = 8083, .threads = 2}, router);
}
