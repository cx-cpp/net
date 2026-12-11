// Built with ThreadSanitizer. Two event loops serve WebSockets that join one Group; other threads send, post and close while
// the loops run, and handlers hand work to a thread pool. The input is the list of what the other threads do.
#include "ieum/itda/http.hpp"
#include "ieum/itda/offload.hpp"
#include <arpa/inet.h>
#include <array>
#include <future>
#include <netinet/in.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

namespace {
struct Shared {
    http::Group group;
    ieum::dure::Pool pool{2};
};

itda::Task<> join(http::WebSocket ws, Shared *shared) {
    shared->group.add(ws);
    while (auto message = co_await ws.receive()) {
        const auto length = co_await itda::offload(shared->pool, [shared, text = *message] { return shared->group.post(text) + text.size(); });
        ws.post(std::to_string(length));
    }
}

void act(Shared &shared, std::string_view orders) {
    for (const char c : orders) {
        const auto order = static_cast<unsigned char>(c);
        auto members = shared.group.members();
        if (members.empty()) { std::this_thread::yield(); continue; }
        http::WebSocket ws = members[order / 16 % members.size()];
        const std::string text(order % 3 == 0 ? 70'000 : order, 't');
        switch (order % 8) {
        case 0: ws.post(text); break;
        case 1: ws.post_binary(text); break;
        case 2: itda::block_on(ws.send(text)); break;
        case 3: shared.group.post(text); break;
        case 4: shared.group.post_binary(text); break;
        case 5: ws.close(1000, "bye"); break;
        case 6: (void)(ws.is_open() ? ws.close_code() : shared.group.size()); break;
        default: shared.group.remove(ws); break;
        }
    }
}

// A plain blocking client: upgrades, says a few things, reads for a while and leaves.
void peer(std::uint16_t port, int messages) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    const timeval wait{0, 2000};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) == 0) {
        std::string out = "GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
        for (int i = 0; i < messages; ++i) out += std::string("\x81\x82\0\0\0\0hi", 8);
        (void)::send(fd, out.data(), out.size(), MSG_NOSIGNAL);
        std::array<char, 4096> in;
        for (int i = 0; i < 64 && ::recv(fd, in.data(), in.size(), 0) > 0; ++i) {}
    }
    ::close(fd);
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    if (!size) return 0;
    const std::string_view orders(reinterpret_cast<const char *>(data) + 1, std::min<std::size_t>(size - 1, 64));
    Shared shared;
    http::Router router;
    router.websocket("/ws", join, &shared);
    // Each server thread owns its loop and destroys it as soon as run() returns, as http::run does. That is what releases a
    // thread still waiting in send(): a loop that is stopped but not destroyed never answers it.
    std::array<std::promise<std::pair<std::uint16_t, itda::EventLoop::Remote>>, 2> ready;
    std::vector<std::thread> servers, others;
    for (int i = 0; i < 2; ++i)
        servers.emplace_back([&, i] {
            itda::EventLoop loop;
            itda::TcpListener listener(loop, "127.0.0.1", 0);
            loop.spawn(http::serve(loop, listener, router, {.write = std::chrono::milliseconds(20), .handler = std::chrono::milliseconds(0)}));
            ready[i].set_value({listener.port(), loop.remote()});
            loop.run();
        });
    std::array<std::uint16_t, 2> ports{};
    std::array<std::optional<itda::EventLoop::Remote>, 2> remotes;
    for (int i = 0; i < 2; ++i) {
        auto [port, remote] = ready[i].get_future().get();
        ports[i] = port;
        remotes[i] = remote;
    }
    for (int i = 0; i < 3; ++i) others.emplace_back(peer, ports[i % 2], data[0] % 8);
    others.emplace_back(act, std::ref(shared), orders.substr(0, orders.size() / 2));
    others.emplace_back(act, std::ref(shared), orders.substr(orders.size() / 2));
    if (data[0] & 0x80) { // one loop stops while the others still use its connections
        remotes[0]->call([] { itda::EventLoop::current().stop(); });
    }
    for (auto &thread : others) thread.join();
    for (int i = 0; i < 2; ++i) remotes[i]->call([] { itda::EventLoop::current().stop(); });
    for (auto &thread : servers) thread.join();
    return 0;
}
