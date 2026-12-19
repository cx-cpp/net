#pragma once
#include "ieum/itda/task.hpp"
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ieum::itda::http {

namespace detail {
struct WsState;
struct GroupState;
} // namespace detail

// A WebSocket connection, given to a handler registered with Router::websocket(). Copies are the same connection, so they can be
// kept and used by other handlers and threads: send, post and close work from any thread, receive() only in its own handler.
// Once the connection has ended, or its handler has returned, receive() gives std::nullopt and sending gives false.
class WebSocket {
public:
    explicit WebSocket(std::shared_ptr<detail::WsState> state) noexcept : state_(std::move(state)) {}

    // The next message, or std::nullopt however the connection ended (close_code() tells how). One receive() at a time.
    Task<std::optional<std::string>> receive();
    bool binary() const noexcept; // whether the last received message was binary
    std::string protocol() const;  // the subprotocol agreed in the handshake, empty when none

    // Waits until the message is written; false when the connection has ended.
    Task<bool> send(std::string text);
    Task<bool> send_binary(std::string data);
    // Queues the message and returns at once, for sending to many. Disconnects when Limits::max_send_queue piles up, because the
    // peer does not read or, for a connection of another thread, because that thread does not keep up.
    bool post(std::string text);
    bool post_binary(std::string data);

    // Starts the closing handshake; receive() gives std::nullopt from now on. code is 1000-1003, 1007-1014 or 3000-4999.
    void close(int code = 1000, std::string reason = {});
    bool is_open() const noexcept;
    int close_code() const noexcept; // 0 while open, 1005 when the peer gave none, 1006 when the connection just broke

    friend bool operator==(const WebSocket &, const WebSocket &) = default; // the same connection

private:
    friend class Group;
    std::shared_ptr<detail::WsState> state_;
};

// A set of connections to send to at once. Copies are the same group; every function may be called from any thread.
// A connection that has ended leaves by itself.
class Group {
public:
    Group();
    void add(WebSocket socket);
    void remove(const WebSocket &socket);
    std::size_t post(const std::string &text); // returns how many connections it was queued for
    std::size_t post_binary(const std::string &data);
    std::vector<WebSocket> members() const;
    std::size_t size() const { return members().size(); }

private:
    std::size_t post_all(int opcode, const std::string &data);
    std::shared_ptr<detail::GroupState> state_;
};

} // namespace ieum::itda::http
