#include <array>
#include <boost/asio.hpp>
#include <cstdlib>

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

int main(int, char **argv) {
    asio::io_context io(1);
    tcp::acceptor acceptor(io, {asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(std::atoi(argv[1]))});
    asio::co_spawn(io, serve(acceptor), asio::detached);
    io.run();
}
