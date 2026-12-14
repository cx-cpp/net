#pragma once
#include "ieum/itda/event_loop.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace ieum::itda {

// Non-blocking connected socket; do not move or destroy it while an operation is pending.
namespace detail { struct StreamAccess; } // reads for the library's own buffers

class TcpStream {
public:
    TcpStream(EventLoop &loop, int fd) noexcept : loop_(&loop), fd_(fd) {}
    TcpStream(TcpStream &&other) noexcept : loop_(other.loop_), fd_(std::exchange(other.fd_, -1)), drained_(other.drained_), hold_(other.hold_), budget_(other.budget_) {}
    TcpStream &operator=(TcpStream &&) = delete;
    ~TcpStream() { close(); }

    // Both throw std::system_error(std::errc::timed_out) when the deadline passes while waiting.
    Task<std::size_t> read_some(std::span<std::byte> buffer, Deadline deadline = no_deadline); // 0 means the peer closed
    Task<> write_all(std::span<const std::byte> data, Deadline deadline = no_deadline);
    Task<> write_all(std::string text, Deadline deadline = no_deadline);
    void send_now(std::span<const std::byte> data) noexcept; // one non-blocking attempt, errors ignored
    void shutdown_send() noexcept; // no more writing; the peer reads the end, and reading still works
    void close() noexcept;
    void hold(bool more) noexcept { hold_ = more; } // true: more follows at once, so a partly filled packet may wait for it
    EventLoop &loop() const noexcept { return *loop_; }
    int fd() const noexcept { return fd_; } // for layers such as TLS that do their own I/O
    // For an idle connection that is kept: park() leaves the loop, which may then be destroyed; resume() joins one again.
    void park() noexcept;
    void resume(EventLoop &loop) noexcept { loop_ = &loop, drained_ = false, budget_ = {}; }
    EventLoop::TurnAwaiter turn() noexcept { return loop_->turn(budget_); } // likewise: co_await once per operation

private:
    friend struct detail::StreamAccess;
    EventLoop *loop_;
    int fd_;
    bool drained_ = false; // the last read was short, so wait for readiness before reading again
    bool hold_ = false;
    EventLoop::Budget budget_;
};

// Listening socket on a numeric IPv4 or IPv6 address ("::" takes both); port 0 picks a free port.
// A host "unix:/path/to.sock" listens on a Unix domain socket instead: port is ignored and port() is 0. A socket file that nothing
// listens on any more is replaced, and the file is removed with the listener.
class TcpListener {
public:
    TcpListener(EventLoop &loop, const std::string &host, std::uint16_t port, int backlog = 1024, bool reuse_port = false); // reuse_port lets several listeners share a port
    TcpListener(EventLoop &loop, const TcpListener &first);     // accepts from the socket of first on another loop (for Unix sockets)
    TcpListener(const TcpListener &) = delete;
    TcpListener &operator=(const TcpListener &) = delete;
    ~TcpListener();

    Task<TcpStream> accept();
    std::uint16_t port() const noexcept { return port_; }
    int fd() const noexcept { return fd_; }

private:
    EventLoop *loop_;
    int fd_ = -1;
    std::uint16_t port_ = 0;
    std::string path_; // the socket file to remove
    EventLoop::Budget budget_;
};

// Connects to host:port over IPv4 or IPv6, trying each address of the name; "unix:/path" connects to a Unix domain socket. A name is looked up on a background thread, within the deadline.
// Throws std::system_error on failure or timeout (std::errc::timed_out) and std::runtime_error when the name cannot be resolved.
Task<TcpStream> connect(EventLoop &loop, std::string host, std::uint16_t port, Deadline deadline = no_deadline);
inline Task<TcpStream> connect(std::string host, std::uint16_t port, Deadline deadline = no_deadline) { return connect(EventLoop::current(), std::move(host), port, deadline); } // on the loop running this thread

} // namespace ieum::itda
