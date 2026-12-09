#include <array>
#include <boost/asio.hpp>
#include <cstdlib>
#include <string_view>
#include <thread>
#include <vector>

namespace asio = boost::asio;
using asio::ip::tcp;

asio::awaitable<void> session(tcp::socket socket) {
    std::array<char, 4096> buffer;
    try {
        while (true) {
            const auto n = co_await socket.async_read_some(asio::buffer(buffer), asio::use_awaitable);
            co_await asio::async_write(socket, asio::buffer(buffer, n), asio::use_awaitable);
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

// Usage: asio_echo_mt <port> <threads> shared|reuseport (same two shapes as beast_http_mt)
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
