#include "ieum/net/tcp.hpp"
#include "stream_internal.hpp"
#include "worker_internal.hpp"
#ifdef IEUM_NET_IOURING
#include "uring_internal.hpp"
#endif
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <netdb.h>
#include <memory>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdexcept>
#include <sys/socket.h>
#include <string>
#include <system_error>
#include <unistd.h>

namespace ieum::net {

namespace {
[[noreturn]] void fail(const char *what) { throw std::system_error(errno, std::system_category(), what); }
bool would_block() noexcept { return errno == EAGAIN || errno == EWOULDBLOCK; }
// accept(2) lists these as errors of one pending connection that should be treated like EAGAIN.
bool retryable_accept_error(int e) noexcept { return e == EINTR || e == ECONNABORTED || e == EPROTO || e == ENETDOWN || e == ENOPROTOOPT || e == EHOSTDOWN || e == ENONET || e == EHOSTUNREACH || e == EOPNOTSUPP || e == ENETUNREACH; }
[[noreturn]] void timed_out(const char *what) { throw std::system_error(std::make_error_code(std::errc::timed_out), what); }
// Every write is a whole piece of a message, so Nagle's algorithm would only hold the last part back until the peer's delayed ACK.
void no_delay(int fd) noexcept { const int yes = 1; (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes); }
constexpr std::string_view unix_prefix = "unix:";
#ifdef IEUM_NET_IOURING
// Larger writes are sent at once, not through the ring: the buffer then does not live until the next poll. With many held at
// a time, glibc gave their memory back and faulted it in again for every batch, three times slower with 64 KiB responses.
constexpr std::size_t ring_send_limit = 4 * 1024;
#endif

sockaddr_un unix_address(const std::string &host) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const std::string path = host.substr(unix_prefix.size());
    if (path.empty() || path.size() >= sizeof address.sun_path) throw std::invalid_argument("net: a Unix socket path must have 1 to 107 bytes: " + host);
    path.copy(address.sun_path, path.size());
    return address;
}

// Whether a socket file is left over: nothing accepts on it.
bool stale_socket(const sockaddr_un &address) noexcept {
    struct stat info{};
    if (::stat(address.sun_path, &info) != 0 || !S_ISSOCK(info.st_mode)) return false;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    const bool refused = ::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0 && errno == ECONNREFUSED;
    ::close(fd);
    return refused;
}

Task<TcpStream> connect_unix(EventLoop &loop, std::string host, Deadline deadline) {
    const sockaddr_un address = unix_address(host);
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) fail("socket");
    TcpStream stream{loop, fd};
    // A full backlog answers EAGAIN, and nothing becomes ready when it drains, so try again shortly.
    while (::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0) {
        if (errno != EAGAIN && errno != EINTR) fail("connect");
        if (Clock::now() >= deadline) timed_out("connect");
        co_await sleep_for(std::chrono::milliseconds(1));
    }
    co_return std::move(stream);
}
} // namespace

Task<std::size_t> TcpStream::read_some(std::span<std::byte> buffer, Deadline deadline) {
#ifdef IEUM_NET_IOURING
    while (loop_->uses_io_uring()) {
        detail::RingOp op{*loop_, fd_, EventLoop::Event::read, buffer.data(), buffer.size(), deadline, 0, drained_};
        const int n = co_await op;
        if (n >= 0) { drained_ = static_cast<std::size_t>(n) < buffer.size(); co_return static_cast<std::size_t>(n); }
        if (op.timed_out) timed_out("recv");
        if (n != -EINTR && n != -EAGAIN && n != -ECANCELED) throw std::system_error(-n, std::system_category(), "recv");
    }
#endif
    while (true) {
        co_await turn();
        if (drained_ && !co_await loop_->readable(fd_, deadline)) timed_out("recv");
        drained_ = false;
        const ssize_t n = ::recv(fd_, buffer.data(), buffer.size(), 0);
        if (n >= 0) { drained_ = static_cast<std::size_t>(n) < buffer.size(); co_return static_cast<std::size_t>(n); }
        if (would_block()) drained_ = true;
        else if (errno != EINTR) fail("recv");
    }
}

namespace {
// Not part of the coroutine, so that the 4 KiB are on the stack and not in its frame.
[[gnu::noinline]] ssize_t recv_append(int fd, std::string &to) {
    char chunk[4096];
    const ssize_t n = ::recv(fd, chunk, sizeof chunk, 0);
    if (n > 0) to.append(chunk, static_cast<std::size_t>(n));
    return n;
}
#ifdef IEUM_NET_IOURING
// io_uring takes the buffer when the read starts, so here it lives as long as the wait.
Task<bool> append_through_ring(TcpStream &stream, std::string &to, Deadline deadline) {
    std::array<std::byte, 4096> chunk;
    const auto n = co_await stream.read_some(chunk, deadline);
    to.append(reinterpret_cast<const char *>(chunk.data()), n);
    co_return n != 0;
}
#endif
} // namespace

Task<bool> detail::StreamAccess::append(TcpStream &stream, std::string &to, Deadline deadline) {
#ifdef IEUM_NET_IOURING
    if (stream.loop_->uses_io_uring()) co_return co_await append_through_ring(stream, to, deadline);
#endif
    while (true) { // as read_some() does
        co_await stream.turn();
        if (stream.drained_ && !co_await stream.loop_->readable(stream.fd_, deadline)) timed_out("recv");
        stream.drained_ = false;
        const ssize_t n = recv_append(stream.fd_, to);
        if (n >= 0) { stream.drained_ = n < 4096; co_return n != 0; }
        if (would_block()) stream.drained_ = true;
        else if (errno != EINTR) fail("recv");
    }
}

Task<> TcpStream::write_all(std::span<const std::byte> data, Deadline deadline) {
#ifdef IEUM_NET_IOURING
    while (loop_->uses_io_uring() && !data.empty() && data.size() < ring_send_limit) {
        detail::RingOp op{*loop_, fd_, EventLoop::Event::write, const_cast<std::byte *>(data.data()), data.size(), deadline, MSG_NOSIGNAL | (hold_ ? MSG_MORE : 0)};
        const int n = co_await op;
        if (n >= 0) data = data.subspan(static_cast<std::size_t>(n));
        else if (op.timed_out) timed_out("send");
        else if (n != -EINTR && n != -EAGAIN && n != -ECANCELED) throw std::system_error(-n, std::system_category(), "send");
    }
#endif
    while (!data.empty()) {
        co_await turn();
        const ssize_t n = ::send(fd_, data.data(), data.size(), MSG_NOSIGNAL | (hold_ ? MSG_MORE : 0));
        if (n >= 0) data = data.subspan(static_cast<std::size_t>(n));
        else if (would_block()) { if (!co_await loop_->writable(fd_, deadline)) timed_out("send"); }
        else if (errno != EINTR) fail("send");
    }
}

Task<> TcpStream::write_all(std::string text, Deadline deadline) { co_await write_all(std::as_bytes(std::span(text)), deadline); }

void TcpStream::send_now(std::span<const std::byte> data) noexcept { if (fd_ >= 0) (void)::send(fd_, data.data(), data.size(), MSG_NOSIGNAL | MSG_DONTWAIT); }

void TcpStream::close() noexcept {
    if (fd_ < 0) return;
    if (loop_) loop_->forget(fd_);
    ::close(std::exchange(fd_, -1));
}

void TcpStream::shutdown_send() noexcept { if (fd_ >= 0) ::shutdown(fd_, SHUT_WR); }

void TcpStream::park() noexcept {
    if (loop_ && fd_ >= 0) loop_->forget(fd_);
    loop_ = nullptr;
}

// Tries each address of the name in turn, IPv6 and IPv4, until one connects.
Task<TcpStream> connect(EventLoop &loop, std::string host, std::uint16_t port, Deadline deadline) {
    if (host.starts_with(unix_prefix)) co_return co_await connect_unix(loop, std::move(host), deadline);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct Lookup {
        addrinfo *found = nullptr;
        int code = 0;
        ~Lookup() { if (found) ::freeaddrinfo(found); }
    };
    const auto lookup = std::make_shared<Lookup>();
    const std::string service = std::to_string(port);
    hints.ai_flags = AI_NUMERICHOST; // an address needs no lookup, so no other thread either
    lookup->code = ::getaddrinfo(host.c_str(), service.c_str(), &hints, &lookup->found);
    if (lookup->code == EAI_NONAME) {
        hints.ai_flags = 0;
        const auto resolve = [lookup, hints, host, service] { lookup->code = ::getaddrinfo(host.c_str(), service.c_str(), &hints, &lookup->found); };
        if (!co_await detail::run_aside(resolve, deadline)) throw std::system_error(std::make_error_code(std::errc::timed_out), "net: resolving " + host);
    }
    addrinfo *const found = lookup->found;
    if (lookup->code != 0 || !found) throw std::runtime_error("net: cannot resolve " + host + ": " + ::gai_strerror(lookup->code));
    int left = 0;
    for (const addrinfo *a = found; a; a = a->ai_next) ++left;
    std::error_code failure;
    for (const addrinfo *a = found; a; a = a->ai_next, --left) {
        const int fd = ::socket(a->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) { failure = {errno, std::system_category()}; continue; }
        TcpStream stream{loop, fd}; // closes the fd when this address fails
        no_delay(fd);
        if (::connect(fd, a->ai_addr, a->ai_addrlen) == 0) co_return std::move(stream);
        if (errno != EINPROGRESS && errno != EINTR) { failure = {errno, std::system_category()}; continue; }
        // An equal share of the time left, so a silent address does not use up the deadline of the others.
        const Deadline until = deadline == no_deadline ? deadline : Clock::now() + (deadline - Clock::now()) / left;
        if (!co_await loop.writable(fd, until)) { failure = std::make_error_code(std::errc::timed_out); continue; }
        int error = 0;
        socklen_t length = sizeof error;
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0) error = errno;
        if (!error) co_return std::move(stream);
        failure = {error, std::system_category()};
    }
    throw std::system_error(failure, "connect");
}

TcpListener::TcpListener(EventLoop &loop, const std::string &host, std::uint16_t port, int backlog, bool reuse_port) : loop_(&loop) {
    if (host.starts_with(unix_prefix)) {
        const sockaddr_un address = unix_address(host);
        const auto *sa = reinterpret_cast<const sockaddr *>(&address);
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd_ < 0) fail("socket");
        bool bound = ::bind(fd_, sa, sizeof address) == 0;
        if (!bound && errno == EADDRINUSE && stale_socket(address)) bound = ::unlink(address.sun_path) == 0 && ::bind(fd_, sa, sizeof address) == 0;
        if (!bound || ::listen(fd_, backlog) != 0) {
            const int error = errno;
            if (bound) ::unlink(address.sun_path);
            ::close(fd_);
            throw std::system_error(error, std::system_category(), "listen " + host);
        }
        path_ = address.sun_path;
        return;
    }
    sockaddr_storage storage{};
    auto &v4 = reinterpret_cast<sockaddr_in &>(storage);
    auto &v6 = reinterpret_cast<sockaddr_in6 &>(storage);
    socklen_t length = 0;
    if (::inet_pton(AF_INET, host.c_str(), &v4.sin_addr) == 1) { v4.sin_family = AF_INET; v4.sin_port = htons(port); length = sizeof v4; }
    else if (::inet_pton(AF_INET6, host.c_str(), &v6.sin6_addr) == 1) { v6.sin6_family = AF_INET6; v6.sin6_port = htons(port); length = sizeof v6; }
    else throw std::invalid_argument("net: bad IP address: " + host);
    fd_ = ::socket(storage.ss_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd_ < 0) fail("socket");
    const int yes = 1, no = 0;
    auto *sa = reinterpret_cast<sockaddr *>(&storage);
    // IPV6_V6ONLY off, whatever the system default, so that "::" accepts IPv4 as well.
    if ((storage.ss_family == AF_INET6 && ::setsockopt(fd_, IPPROTO_IPV6, IPV6_V6ONLY, &no, sizeof no) < 0) || ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) < 0 || (reuse_port && ::setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof yes) < 0) || ::bind(fd_, sa, length) < 0 || ::listen(fd_, backlog) < 0 || ::getsockname(fd_, sa, &length) < 0) {
        const int error = errno;
        ::close(fd_);
        throw std::system_error(error, std::system_category(), "listen");
    }
    port_ = ntohs(storage.ss_family == AF_INET ? v4.sin_port : v6.sin6_port);
}

TcpListener::TcpListener(EventLoop &loop, const TcpListener &first) : loop_(&loop), fd_(::fcntl(first.fd_, F_DUPFD_CLOEXEC, 0)), port_(first.port_) {
    if (fd_ < 0) fail("dup");
}

TcpListener::~TcpListener() {
    loop_->forget(fd_);
    ::close(fd_);
    if (!path_.empty()) ::unlink(path_.c_str());
}

Task<TcpStream> TcpListener::accept() {
    while (true) {
        co_await loop_->turn(budget_);
        const int client = ::accept4(fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client >= 0) { no_delay(client); co_return TcpStream{*loop_, client}; }
        if (would_block()) co_await loop_->readable(fd_);
        else if (!retryable_accept_error(errno)) fail("accept4");
    }
}

} // namespace ieum::net
