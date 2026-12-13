#pragma once
#include "ieum/itda/tcp.hpp"
#include <cerrno>
#include <csignal>
#include <sys/sendfile.h>
#include <system_error>

namespace ieum::itda::http::detail {

// Holds SIGPIPE back for calls that cannot pass MSG_NOSIGNAL; one that they raised is taken off the thread. errno is kept.
class QuietPipe {
public:
    QuietPipe() noexcept {
        ::sigemptyset(&pipe_);
        ::sigaddset(&pipe_, SIGPIPE);
        ::pthread_sigmask(SIG_BLOCK, &pipe_, &old_);
        sigset_t pending;
        ::sigpending(&pending);
        was_pending_ = ::sigismember(&pending, SIGPIPE) == 1; // then it is the program's own, and stays
    }
    QuietPipe(const QuietPipe &) = delete;
    ~QuietPipe() {
        const int error = errno;
        sigset_t pending;
        ::sigpending(&pending);
        if (!was_pending_ && ::sigismember(&pending, SIGPIPE) == 1) {
            const timespec now{};
            ::sigtimedwait(&pipe_, nullptr, &now);
        }
        ::pthread_sigmask(SIG_SETMASK, &old_, nullptr);
        errno = error;
    }

private:
    sigset_t pipe_, old_;
    bool was_pending_;
};

inline ssize_t sendfile_quietly(int socket, int file, std::size_t count) noexcept {
    const QuietPipe quiet;
    return ::sendfile(socket, file, nullptr, count);
}

// Sends the next count bytes of file without copying them through user space; false when the file ends first.
inline Task<bool> send_file(TcpStream &stream, int file, std::size_t count, Deadline deadline) {
    while (count) {
        co_await stream.turn();
        const ssize_t n = sendfile_quietly(stream.fd(), file, count);
        if (n > 0) count -= static_cast<std::size_t>(n);
        else if (n == 0) co_return false;
        else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (!co_await stream.loop().writable(stream.fd(), deadline)) throw std::system_error(std::make_error_code(std::errc::timed_out), "sendfile");
        } else if (errno != EINTR) throw std::system_error(errno, std::system_category(), "sendfile");
    }
    co_return true;
}

} // namespace ieum::itda::http::detail
