#pragma once
#include "ieum/itda/http.hpp"
#include <array>
#include <atomic>
#include <coroutine>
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

// Coroutines waiting for a change; they check their condition again when resumed.
struct Signal {
    std::vector<std::coroutine_handle<>> waiters{};
    struct Awaiter {
        Signal &signal;
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> h) { signal.waiters.push_back(h); }
        void await_resume() const noexcept {}
    };
    Awaiter wait() noexcept { return {*this}; }
    void notify(EventLoop &loop) {
        for (const auto h : waiters) loop.resume_later(h);
        waiters.clear();
    }
};

struct WsState {
    EventLoop &loop;
    int fd; // -1 once the connection is gone
    std::size_t max_message, max_queue;
    std::thread::id owner = std::this_thread::get_id();
    EventLoop::Remote remote = loop.remote(); // how other threads reach the connection
    std::atomic<int> ended{0};                // the close code once nothing more can be sent, for other threads

    struct Message { std::string data; bool binary; };
    std::deque<Message> inbox{};
    std::size_t inbox_size = 0;
    std::string out{};                  // frames not yet taken by the writer
    std::uint64_t queued = 0, written = 0; // bytes, since the start
    bool close_sent = false, close_received = false, dead = false; // dead: broken, nothing more can be sent
    bool receiving = false, discard = false, binary = false;       // discard: closed by the handler
    bool received = false, unwanted = false;                       // receive() was ever called; unwanted: never, so drop them
    int code = 0;
    Signal incoming{}, outgoing{}, sent{};
    struct Paused { EventLoop::Sleepers::iterator timer; std::coroutine_handle<> handle; };
    std::optional<Paused> paused{}; // the reader, while the inbox is full

    void check_thread() const;
    bool open() const noexcept { return !dead && !close_sent; }
    void push(int opcode, std::string_view payload);
    bool enqueue(int opcode, std::string_view data);       // a message from the application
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
};
std::optional<Frame> parse_frame(std::string &buffer, std::size_t max_message); // std::nullopt: more bytes are needed

// Reassembles messages and answers control frames; false once nothing more should be read.
class MessageReader {
public:
    bool handle(WsState &state, Frame frame);

private:
    std::string message_;
    int opcode_ = 0; // of the message being reassembled, 0 between messages
};

template <class Stream> Task<> ws_read(Stream &stream, WsState &state, std::string buffer, Timeouts limits) {
    const auto ping = limits.ping;
    MessageReader messages;
    bool pinged = false, ignoring = false, ended = false; // ignoring: after a violation, read to the end so that the close frame arrives
    std::array<char, 4096> chunk;
    try {
        while (!state.close_received && !state.dead) {
            while (!ignoring && !state.close_received) {
                auto frame = parse_frame(buffer, state.max_message);
                if (!frame) break;
                ignoring = !messages.handle(state, std::move(*frame));
            }
            if (state.close_received) break;
            if (ignoring) buffer.clear();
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

// Waits until a started task finishes or the deadline passes.
struct Within {
    EventLoop &loop;
    Task<> &task;
    Deadline deadline;
    std::optional<EventLoop::Sleepers::iterator> timer{};

    bool await_ready() const noexcept { return task.await_ready(); }
    void await_suspend(std::coroutine_handle<> h) {
        task.resume_on_finish(h);
        timer = loop.wake_at(deadline, h);
    }
    void await_resume() noexcept {
        if (!timer) return;
        if (task.await_ready()) loop.cancel_wake(*timer);
        else task.resume_on_finish(std::noop_coroutine()); // the timer fired
    }
};

struct Joined {
    Task<> &task;
    bool await_ready() const noexcept { return task.await_ready(); }
    void await_suspend(std::coroutine_handle<> h) noexcept { task.resume_on_finish(h); }
    void await_resume() const noexcept {}
};

struct Start { // runs the task until it first waits
    Task<> &task;
    bool await_ready() const noexcept { return false; }
    bool await_suspend(std::coroutine_handle<>) noexcept { task.await_suspend(std::noop_coroutine()); return false; }
    void await_resume() const noexcept {}
};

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
        }
    } gone{*state};
    Task<> reader = ws_read(stream, *state, std::move(buffer), limits);
    Task<> writer = ws_write(stream, *state, limits.write);
    co_await Start{reader};
    co_await Start{writer};
    int status = 1000;
    try { co_await handler; }
    catch (...) { status = 1011; }
    state->finish(status);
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
