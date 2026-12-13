#pragma once
#include "ieum/itda/http.hpp"
#include <string>
#include <unordered_set>

// What a server knows about its connections, for shutdown(). All of it belongs to the thread of the loop.
namespace ieum::itda::http::detail {

class H2;
struct WsState;
struct Live;

// One server: the accept loop and its connections.
struct Shared {
    Handler handler;
    Timeouts timeouts;
    std::size_t active = 0, max_connections = 0;
    Limits limits{};
    int listener = -1;        // -1 once nothing is accepted any more
    bool draining = false;    // shutdown() was called
    std::unordered_set<Live *> live{};
    Monitor monitor{};
};

// One connection, counted in Shared::active while it lives.
struct Live {
    Shared &shared;
    int fd;
    std::string address; // of the peer, empty on a Unix socket
    bool idle = true;    // nothing of a request has arrived
    H2 *h2 = nullptr;    // set while the connection speaks HTTP/2
    WsState *ws = nullptr; // set while it is an HTTP/1.1 WebSocket

    Live(Shared &server, int socket); // the accept loop has counted it already
    ~Live();
    Live(const Live &) = delete;
    void drain() noexcept;            // ends the connection as soon as that loses nothing
};

void drain(Shared &shared) noexcept; // stops accepting and drains every connection

} // namespace ieum::itda::http::detail
