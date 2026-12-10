#include "ieum/itda/tcp.hpp"
#include <arpa/inet.h>
#include <cerrno>
#include <netdb.h>
#include <netinet/in.h>
#include <stdexcept>
#include <sys/socket.h>
#include <string>
#include <system_error>
#include <unistd.h>

namespace ieum::itda {

namespace {
[[noreturn]] void fail(const char *what) { throw std::system_error(errno, std::system_category(), what); }
bool would_block() noexcept { return errno == EAGAIN || errno == EWOULDBLOCK; }
// accept(2) lists these as errors of one pending connection that should be treated like EAGAIN.
bool retryable_accept_error(int e) noexcept { return e == EINTR || e == ECONNABORTED || e == EPROTO || e == ENETDOWN || e == ENOPROTOOPT || e == EHOSTDOWN || e == ENONET || e == EHOSTUNREACH || e == EOPNOTSUPP || e == ENETUNREACH; }
[[noreturn]] void timed_out(const char *what) { throw std::system_error(std::make_error_code(std::errc::timed_out), what); }
} // namespace

Task<std::size_t> TcpStream::read_some(std::span<std::byte> buffer, Deadline deadline) {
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

Task<> TcpStream::write_all(std::span<const std::byte> data, Deadline deadline) {
    while (!data.empty()) {
        co_await turn();
        const ssize_t n = ::send(fd_, data.data(), data.size(), MSG_NOSIGNAL);
        if (n >= 0) data = data.subspan(static_cast<std::size_t>(n));
        else if (would_block()) { if (!co_await loop_->writable(fd_, deadline)) timed_out("send"); }
        else if (errno != EINTR) fail("send");
    }
}

void TcpStream::send_now(std::span<const std::byte> data) noexcept { if (fd_ >= 0) (void)::send(fd_, data.data(), data.size(), MSG_NOSIGNAL | MSG_DONTWAIT); }

void TcpStream::close() noexcept {
    if (fd_ < 0) return;
    loop_->forget(fd_);
    ::close(std::exchange(fd_, -1));
}

Task<TcpStream> connect(EventLoop &loop, std::string host, std::uint16_t port, Deadline deadline) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *found = nullptr;
    const int code = ::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found);
    if (code != 0 || !found) throw std::runtime_error("itda: cannot resolve " + host + ": " + ::gai_strerror(code));
    sockaddr_in addr = *reinterpret_cast<const sockaddr_in *>(found->ai_addr);
    ::freeaddrinfo(found);
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) fail("socket");
    TcpStream stream{loop, fd}; // closes the fd if anything below throws
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) < 0) {
        if (errno != EINPROGRESS && errno != EINTR) fail("connect");
        if (!co_await loop.writable(fd, deadline)) timed_out("connect");
        int error = 0;
        socklen_t length = sizeof error;
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0) fail("getsockopt");
        if (error) throw std::system_error(error, std::system_category(), "connect");
    }
    co_return std::move(stream);
}

TcpListener::TcpListener(EventLoop &loop, const std::string &host, std::uint16_t port, int backlog, bool reuse_port) : loop_(&loop) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) throw std::invalid_argument("itda: bad IPv4 address: " + host);
    fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd_ < 0) fail("socket");
    const int yes = 1;
    socklen_t length = sizeof addr;
    auto *sa = reinterpret_cast<sockaddr *>(&addr);
    if (::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) < 0 || (reuse_port && ::setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof yes) < 0) || ::bind(fd_, sa, length) < 0 || ::listen(fd_, backlog) < 0 || ::getsockname(fd_, sa, &length) < 0) {
        const int error = errno;
        ::close(fd_);
        throw std::system_error(error, std::system_category(), "listen");
    }
    port_ = ntohs(addr.sin_port);
}

TcpListener::~TcpListener() {
    loop_->forget(fd_);
    ::close(fd_);
}

Task<TcpStream> TcpListener::accept() {
    while (true) {
        co_await loop_->turn(budget_);
        const int client = ::accept4(fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client >= 0) co_return TcpStream{*loop_, client};
        if (would_block()) co_await loop_->readable(fd_);
        else if (!retryable_accept_error(errno)) fail("accept4");
    }
}

} // namespace ieum::itda
