#include <boost/asio.hpp>
#include <boost/beast.hpp>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using asio::ip::tcp;

asio::awaitable<void> session(tcp::socket socket) {
    beast::tcp_stream stream(std::move(socket));
    beast::flat_buffer buffer;
    try {
        while (true) {
            http::request<http::string_body> request;
            stream.expires_after(std::chrono::seconds(30));
            co_await http::async_read(stream, buffer, request, asio::use_awaitable);
            http::response<http::string_body> response{http::status::ok, request.version()};
            response.set(http::field::content_type, "text/plain");
            response.keep_alive(request.keep_alive());
            response.body() = "hello, world\n";
            response.prepare_payload();
            co_await http::async_write(stream, response, asio::use_awaitable);
            if (!request.keep_alive()) break;
        }
    } catch (const std::exception &) {}
}

asio::awaitable<void> serve(tcp::acceptor &acceptor) {
    while (true) asio::co_spawn(acceptor.get_executor(), session(co_await acceptor.async_accept(asio::use_awaitable)), asio::detached);
}

tcp::acceptor listen(asio::io_context &io, unsigned short port, bool reuse_port) {
    tcp::acceptor acceptor(io);
    const tcp::endpoint endpoint(asio::ip::make_address("127.0.0.1"), port);
    acceptor.open(endpoint.protocol());
    acceptor.set_option(asio::socket_base::reuse_address(true));
    if (reuse_port) { const int one = 1; setsockopt(acceptor.native_handle(), SOL_SOCKET, SO_REUSEPORT, &one, sizeof one); }
    acceptor.bind(endpoint);
    acceptor.listen();
    return acceptor;
}

// Usage: beast_http_mt <port> <threads> shared|reuseport
// shared:    one io_context run by <threads> threads (Asio's usual multi-threaded model)
// reuseport: one io_context and one SO_REUSEPORT acceptor per thread (the model itda uses)
int main(int, char **argv) {
    const auto port = static_cast<unsigned short>(std::atoi(argv[1]));
    const int threads = std::atoi(argv[2]);
    const bool reuse_port = std::string_view(argv[3]) == "reuseport";
    if (!reuse_port) {
        asio::io_context io(threads);
        auto acceptor = listen(io, port, false);
        asio::co_spawn(io, serve(acceptor), asio::detached);
        std::vector<std::thread> pool;
        for (int i = 1; i < threads; ++i) pool.emplace_back([&io] { io.run(); });
        io.run();
        for (auto &t : pool) t.join();
        return 0;
    }
    std::vector<std::thread> pool;
    for (int i = 0; i < threads; ++i) pool.emplace_back([port] {
        asio::io_context io(1);
        auto acceptor = listen(io, port, true);
        asio::co_spawn(io, serve(acceptor), asio::detached);
        io.run();
    });
    for (auto &t : pool) t.join();
}
