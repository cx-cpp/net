#include "ieum/itda/http.hpp"
#include <cstdlib>

namespace itda = ieum::itda;

itda::Task<itda::http::Response> handle(const itda::http::Request &) { co_return itda::http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello, world\n"}; }

int main(int, char **argv) {
    itda::EventLoop loop;
    itda::TcpListener listener(loop, "127.0.0.1", static_cast<std::uint16_t>(std::atoi(argv[1])));
    loop.spawn(itda::http::serve(loop, listener, handle));
    loop.run();
}
