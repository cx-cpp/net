#pragma once
#include "client_internal.hpp"
#include <memory>

// One HTTP/2 stream opened with extended CONNECT (RFC 8441), seen as a connection of its own. It has the whole HTTP/2
// connection to itself, so whatever speaks WebSocket over HTTP/1.1 also works on it.
namespace ieum::itda::http::detail {

struct Tunnel {
    std::unique_ptr<Connection> stream; // null when the server does not take WebSockets over HTTP/2
    Response response{};                // to the CONNECT request
};

// connection is open with HTTP/2 agreed; headers are the fields after the pseudo-headers, names in lower case.
Task<Tunnel> open_tunnel(std::unique_ptr<Connection> connection, Url url, std::vector<Header> headers, Deadline deadline);

} // namespace ieum::itda::http::detail
