#include "ieum/itda/http.hpp"

namespace itda = ieum::itda;
using itda::http::Response;

Response hello() { return Response::text("hello from itda\n"); }

int main() {
    itda::http::Router router;
    router.get("/", hello);
    itda::http::run(8080, router);
}
