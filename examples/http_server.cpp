#include "ieum/net/http.hpp"

namespace net = ieum::net;
using net::http::Response;

Response hello() { return Response::text("hello from net\n"); }

int main() {
    net::http::Router router;
    router.get("/", hello);
    net::http::run(8080, router);
}
