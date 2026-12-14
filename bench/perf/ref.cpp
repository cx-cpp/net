// The reference floor: one thread, edge-triggered epoll, no library. ref <echo|plain> <port>
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string>
#include <string_view>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

// The bytes itda's plain handler puts on the wire.
static constexpr std::string_view reply = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 13\r\nConnection: keep-alive\r\n\r\nhello, world\n";

struct Conn { std::string in, out; std::size_t sent = 0; };

static volatile std::sig_atomic_t stopped = 0;

int main(int argc, char **argv) {
    if (argc < 3) return std::fprintf(stderr, "usage: ref <echo|plain> <port>\n"), 2;
    const bool http = std::strcmp(argv[1], "plain") == 0;
    struct sigaction action{};
    action.sa_handler = [](int) { stopped = 1; };
    sigaction(SIGTERM, &action, nullptr);
    std::signal(SIGPIPE, SIG_IGN);

    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), one = 1;
    ::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in address{};
    address.sin_family = AF_INET, address.sin_port = htons(static_cast<std::uint16_t>(std::atoi(argv[2]))), address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof address) < 0 || ::listen(listener, 1024) < 0) return std::perror("listen"), 1;
    const int poller = ::epoll_create1(0);
    epoll_event add{.events = EPOLLIN, .data = {.fd = listener}};
    ::epoll_ctl(poller, EPOLL_CTL_ADD, listener, &add);

    std::vector<Conn> conns;
    static char buffer[65536];
    epoll_event events[64];
    const auto drop = [&](int fd) { ::close(fd); conns[static_cast<std::size_t>(fd)] = {}; };
    // Sends what it can; false when the connection is gone.
    const auto put = [](int fd, Conn &c, const char *data, std::size_t size) {
        if (c.out.empty()) {
            const ssize_t n = ::send(fd, data, size, MSG_NOSIGNAL);
            if (n < 0 && errno != EAGAIN) return false;
            const std::size_t done = n > 0 ? static_cast<std::size_t>(n) : 0;
            if (done < size) c.out.assign(data + done, size - done), c.sent = 0;
        } else c.out.append(data, size);
        return true;
    };
    while (!stopped) {
        const int count = ::epoll_wait(poller, events, 64, -1);
        for (int i = 0; i < count; ++i) {
            const int fd = events[i].data.fd;
            if (fd == listener) {
                for (int client; (client = ::accept4(listener, nullptr, nullptr, SOCK_NONBLOCK)) >= 0;) {
                    ::setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                    if (static_cast<std::size_t>(client) >= conns.size()) conns.resize(static_cast<std::size_t>(client) + 1);
                    epoll_event ev{.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET, .data = {.fd = client}};
                    ::epoll_ctl(poller, EPOLL_CTL_ADD, client, &ev);
                }
                continue;
            }
            Conn &c = conns[static_cast<std::size_t>(fd)];
            const bool closing = events[i].events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR);
            bool alive = true;
            if ((events[i].events & EPOLLOUT) && !c.out.empty()) {
                const ssize_t n = ::send(fd, c.out.data() + c.sent, c.out.size() - c.sent, MSG_NOSIGNAL);
                if (n > 0 && (c.sent += static_cast<std::size_t>(n)) == c.out.size()) c.out.clear(), c.sent = 0;
                else if (n < 0 && errno != EAGAIN) alive = false;
            }
            while (alive && (events[i].events & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR))) {
                const ssize_t n = ::recv(fd, buffer, sizeof buffer, 0);
                if (n == 0 || (n < 0 && errno != EAGAIN)) alive = false;
                if (n <= 0) break;
                if (!http) alive = put(fd, c, buffer, static_cast<std::size_t>(n));
                else {
                    c.in.append(buffer, static_cast<std::size_t>(n));
                    std::size_t used = 0;
                    for (std::size_t end; alive && (end = c.in.find("\r\n\r\n", used)) != std::string::npos; used = end + 4) alive = put(fd, c, reply.data(), reply.size());
                    c.in.erase(0, used);
                }
                if (!closing && static_cast<std::size_t>(n) < sizeof buffer) break; // a short read emptied the socket
            }
            if (!alive) drop(fd);
        }
    }
}
