#pragma once
#include "cx/net/tcp.hpp"
#include <string>

namespace cx::net::detail {

struct StreamAccess {
    // Waits for data and appends what one recv gives, up to 4 KiB; false when the peer closed. No buffer is held while waiting.
    static Task<bool> append(TcpStream &stream, std::string &to, Deadline deadline);
};

} // namespace cx::net::detail
