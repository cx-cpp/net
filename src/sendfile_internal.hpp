#pragma once
#include "ieum/itda/tcp.hpp"
#include <cerrno>
#include <csignal>
#include <sys/sendfile.h>
#include <system_error>

namespace ieum::itda::http::detail {

// sendfile(2) has no MSG_NOSIGNAL, so SIGPIPE is held back for the call, and one that the call raised is taken off the thread.
inline ssize_t sendfile_quietly(int socket, int file, std::size_t count) noexcept {
    sigset_t pipe, old, pending;
    ::sigemptyset(&pipe);
    ::sigaddset(&pipe, SIGPIPE);
    ::pthread_sigmask(SIG_BLOCK, &pipe, &old);
    ::sigpending(&pending);
    const bool was_pending = ::sigismember(&pending, SIGPIPE) == 1; // then it is the program's own, and stays
    const ssize_t n = ::sendfile(socket, file, nullptr, count);
    const int error = errno;
    if (n < 0 && error == EPIPE && !was_pending) {
        const timespec now{};
        ::sigtimedwait(&pipe, nullptr, &now);
    }
    ::pthread_sigmask(SIG_SETMASK, &old, nullptr);
    errno = error;
    return n;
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
