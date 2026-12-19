#include "cx/net/http.hpp"

namespace net = cx::net;
using net::http::Response;

Response hello() { return Response::text("hello from net\n"); }

int main() {
    net::http::Router router;
    router.get("/", hello);
    net::http::run(8080, router);
}
