#pragma once
#include "ieum/itda/http.hpp"
#include "coroutine_internal.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <exception>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

// A WebSocket connection (RFC 6455). One task reads and one writes; handlers only touch WsState, never the stream.
namespace ieum::itda::http::detail {

enum Opcode { ws_continuation = 0, ws_text = 1, ws_binary = 2, ws_close = 8, ws_ping = 9, ws_pong = 10 };

struct WsState {
    EventLoop &loop;
    int fd; // -1 once the connection is gone
    std::size_t max_message, max_queue;
    std::thread::id owner = std::this_thread::get_id();
    EventLoop::Remote remote = loop.remote(); // how other threads reach the connection
    std::atomic<int> ended{0};                // the close code once nothing more can be sent, for other threads
    std::atomic<std::size_t> posted{0};       // bytes other threads have posted that have not arrived yet

    struct Message { std::string data; bool binary; };
    std::deque<Message> inbox{};
    std::size_t inbox_size = 0;
    std::string out{};                  // frames not yet taken by the writer
    std::uint64_t queued = 0, written = 0; // bytes, since the start
    bool close_sent = false, close_received = false, dead = false; // dead: broken, nothing more can be sent
    bool receiving = false, discard = false, binary = false;       // discard: closed by the handler
    bool received = false, unwanted = false;                       // receive() was ever called; unwanted: never, so drop them
    int code = 0;
    bool client = false, deflate = false; // client: our frames are masked, theirs are not
    int window_bits = 15;                 // of what we compress
    std::string protocol{};
    Signal incoming{}, outgoing{}, sent{}, closing{};
    std::function<void()> interrupt{}; // ends a read or write that has no fd of its own (an HTTP/2 stream)
    struct Paused { EventLoop::Sleepers::iterator timer; std::coroutine_handle<> handle; };
    std::optional<Paused> paused{}; // the reader, while the inbox is full

    void check_thread() const;
    bool open() const noexcept { return !dead && !close_sent; }
    void push(int opcode, std::string_view payload);
    bool enqueue(int opcode, std::string_view data);       // a message from the application
    void arrived(int opcode, std::string_view data);       // one posted from another thread, after reserve()
    void close(int status, std::string_view reason = {});  // starts the closing handshake
    void finish(int status);                               // close() by the application: unread messages are dropped
    void fail() noexcept;                                  // the connection broke: stop reading and writing
    void notify_all() noexcept;
    void wake_reader() noexcept;
    bool on_owner_thread() const noexcept { return std::this_thread::get_id() == owner; }
    bool finished() const noexcept { return close_received && !dead && written == queued; } // both sides closed and flushed
};

// Pauses the reader until wake_reader() or the deadline; true when the deadline passed.
struct Pause {
    WsState &state;
    Deadline deadline;
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) { state.paused = {state.loop.wake_at(deadline, h), h}; }
    bool await_resume() noexcept { return std::exchange(state.paused, std::nullopt).has_value(); }
};

// One frame taken from the front of buffer. status is 0, or the close code for a protocol violation.
struct Frame {
    bool fin = false;
    int opcode = 0, status = 0;
    std::string payload{};
    bool compressed = false; // RSV1 of permessage-deflate
};
// std::nullopt: more bytes are needed. From a client every frame is masked, from a server none.
std::optional<Frame> parse_frame(std::string &buffer, std::size_t max_message, bool from_server = false, bool deflate = false);

// Picks the subprotocol and extension of a handshake, sets them on state and returns the headers that say so.
std::vector<Header> negotiate(const Request &request, const std::vector<std::string> *protocols, WsState &state);

// Reassembles messages and answers control frames; false once nothing more should be read.
class MessageReader {
public:
    bool handle(WsState &state, Frame frame);

private:
    std::string message_;
    int opcode_ = 0; // of the message being reassembled, 0 between messages
    bool compressed_ = false;
};

template <class Stream> Task<> ws_read(Stream &stream, WsState &state, std::string buffer, Timeouts limits) {
    const auto ping = limits.ping;
    MessageReader messages;
    bool pinged = false, violated = false, ended = false;
    std::array<char, 4096> chunk;
    try {
        while (!state.close_received && !state.dead) {
            while (!violated && !state.close_received) {
                auto frame = parse_frame(buffer, state.max_message, state.client, state.deflate);
                if (!frame) break;
                violated = !messages.handle(state, std::move(*frame));
            }
            if (state.close_received || violated) break;
            // Reading stops while the handler is behind, so the peer is slowed down. A handler that takes nothing for
            // Timeouts::write is not coming soon: reading goes on, for pings and the closing handshake.
            while (!state.inbox.empty() && state.inbox_size >= state.max_message && state.open()) {
                if (!co_await Pause{state, Clock::now() + limits.write}) continue;
                if (!state.received) { // it only sends
                    state.unwanted = true;
                    state.inbox.clear();
                    state.inbox_size = 0;
                } else state.close(1008, "messages not read");
            }
            const Deadline deadline = ping.count() > 0 && state.open() ? Clock::now() + ping : no_deadline;
            std::size_t n = 0;
            bool quiet = false;
            try { n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), deadline); }
            catch (const std::system_error &e) {
                if (e.code() != std::errc::timed_out) throw;
                quiet = true;
            }
            if (quiet) {
                if (!state.open()) continue;
                if (std::exchange(pinged, true)) break; // no answer to the last ping
                state.push(ws_ping, {});
                continue;
            }
            if (n == 0) { ended = true; break; }
            pinged = false;
            buffer.append(chunk.data(), n);
        }
    } catch (const std::exception &) {}
    if (violated) { // the close frame, then the end of TCP (RFC 6455 7.1.7), without waiting for an answer
        while (state.written < state.queued && !state.dead) co_await state.sent.wait();
        if (!state.dead) {
            stream.shutdown_send();
            // Closing with input unread resets the connection, which can lose the close frame: read it away, but not for long.
            const Deadline deadline = Clock::now() + std::min<std::chrono::milliseconds>(limits.write, std::chrono::seconds(1));
            try { while (Clock::now() < deadline && co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), deadline) > 0) {} }
            catch (const std::exception &) {}
            state.fd = -1;
            stream.close();
            co_return;
        }
    }
    if (!state.close_received && !(ended && state.close_sent)) state.fail(); // a close frame may still be waiting to be written
    if (state.finished()) { state.fd = -1; stream.close(); } // the server ends TCP first
}

template <class Stream> Task<> ws_write(Stream &stream, WsState &state, std::chrono::milliseconds limit) {
    try {
        while (!state.dead) {
            while (state.out.empty() && !state.dead) co_await state.outgoing.wait();
            if (state.dead) break;
            std::string batch;
            batch.swap(state.out);
            co_await stream.write_all(std::as_bytes(std::span(batch)), Clock::now() + limit);
            state.written += batch.size();
            state.sent.notify(state.loop);
            if (state.close_sent && state.out.empty()) break; // nothing follows a close frame
        }
    } catch (const std::exception &) { state.fail(); }
    if (state.finished()) { state.fd = -1; stream.close(); }
}

// Runs the connection after the 101 reply until both the handler and the closing handshake are over.
template <class Stream> Task<> ws_session(Stream &stream, std::shared_ptr<WsState> state, std::string buffer, Timeouts limits, Task<Response> handler) {
    struct Gone { // also when the loop is destroyed: copies of the WebSocket must not reach for it
        WsState &s;
        ~Gone() {
            s.dead = true;
            s.fd = -1;
            int none = 0;
            s.ended.compare_exchange_strong(none, 1006);
            s.paused.reset();
            s.incoming.waiters.clear();
            s.outgoing.waiters.clear();
            s.sent.waiters.clear();
            s.closing.waiters.clear();
        }
    } gone{*state};
    Task<> reader = ws_read(stream, *state, std::move(buffer), limits);
    Task<> writer = ws_write(stream, *state, limits.write);
    co_await Start{reader};
    co_await Start{writer};
    int status = 1000;
    try { co_await handler; }
    catch (...) { status = 1011; }
    if (!state->client) state->finish(status); // a client's handler only ends once closed, and unread messages stay readable
    const Deadline deadline = Clock::now() + limits.write;
    co_await Within{state->loop, writer, deadline};
    co_await Within{state->loop, reader, deadline};
    if (!writer.await_ready() || !reader.await_ready()) state->fail(); // the peer does not finish the handshake
    co_await Joined{writer};
    co_await Joined{reader};
    state->dead = true; // copies of the WebSocket may live on
    state->notify_all();
}

} // namespace ieum::itda::http::detail
