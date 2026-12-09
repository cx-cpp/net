// Boost.Asio only, HTTP handled by hand (no Beast): isolates the cost of Asio's reactor and coroutines from Beast's HTTP layer.
#include <array>
#include <boost/asio.hpp>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace asio = boost::asio;
using asio::ip::tcp;

constexpr std::string_view response = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 13\r\n\r\nhello, world\n";

asio::awaitable<void> session(tcp::socket socket) {
    std::array<char, 4096> buffer;
    std::size_t used = 0;
    try {
        while (true) {
            used += co_await socket.async_read_some(asio::buffer(buffer.data() + used, buffer.size() - used), asio::use_awaitable);
            std::size_t end;
            while ((end = std::string_view(buffer.data(), used).find("\r\n\r\n")) != std::string_view::npos) {
                co_await asio::async_write(socket, asio::buffer(response), asio::use_awaitable);
                used -= end + 4;
                std::memmove(buffer.data(), buffer.data() + end + 4, used);
            }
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
