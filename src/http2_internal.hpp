#pragma once
#include "hpack.hpp"
#include "coroutine_internal.hpp"
#include "http2_frames_internal.hpp"
#include "connection_internal.hpp"
#include "monitor_internal.hpp"
#include "http_internal.hpp"
#include <deque>
#include <map>
#include <memory>
#include <sys/socket.h>

// An HTTP/2 connection (RFC 9113). H2 holds the protocol state; one coroutine reads, one writes and each request runs in its own.
namespace ieum::itda::http::detail {

struct H2Stream {
    std::int64_t send_window = 0;
    Request request{};
    std::optional<std::uint64_t> expected{}; // the content-length of the request
    bool remote_closed = false, reset = false;
    Deadline body_deadline = no_deadline, stall_deadline = no_deadline; // of receiving the body, of waiting for window
    // A body read through http::Body:
    bool streaming = false, reading = false, closed = false; // closed: the handler returned
    bool expect_continue = false, too_large = false;
    std::string inbox{};                    // received, not yet taken by next()
    std::int64_t recv_window = 0;           // what the peer may still send
    std::uint64_t received = 0;
    Deadline read_deadline = no_deadline;   // of the next() that is waiting
    BodyPace pace{};
    bool running = false;  // the handler has not returned
    itda::detail::CancelState cancel{}; // of the handler
    Signal arrived{};                       // data, the end of the body, or a read that finished
    // A WebSocket (RFC 8441): DATA frames both ways carry what a TCP connection would.
    bool tunnel = false, timed = false, ended = false; // timed: the deadline of the read passed; ended: END_STREAM was sent
    std::weak_ptr<struct WsState> socket{}; // weak: the state refers back to this stream
    Deadline tunnel_deadline = no_deadline;
    std::string method{}, path{};           // for the report, kept only by a watched server
    Deadline started{};
};

struct WsState;
struct H2Tunnel;

class H2 {
public:
    H2(EventLoop &loop, int fd, const Handler &handler, Timeouts timeouts, const Limits &sizes);
    void process(std::string &buffer); // handles every complete frame in it
    void tick();                       // acts on the deadlines that have passed
    Deadline next_deadline() const;
    void fail() noexcept;              // the connection broke
    void stop() noexcept;              // nothing more will be read: streams are dropped, running handlers are left to finish
    void drain() noexcept;             // GOAWAY: what has started is finished, then the connection closes

    EventLoop &loop;
    int fd; // -1 once the connection is closed
    std::string client_name{}, remote_address{}; // of every request on this connection
    const Monitor *monitor = nullptr;
    std::string out{};
    std::uint64_t queued = 0, written = 0;
    bool dead = false, closing = false; // closing: GOAWAY is queued or the peer is gone
    bool draining = false;              // shutting down: no new streams
    Signal outgoing{}, progress{};      // something to write; a window grew or a write finished
    std::map<std::uint32_t, Task<>> tasks{}; // last member: destroyed first

private:
    friend struct H2Tunnel;
    Report report(const H2Stream &stream) const; // of the response to its request
    void start_tunnel(std::uint32_t id, const WebSocketHandler &socket);
    Task<> serve_tunnel(std::uint32_t id, std::shared_ptr<H2Stream> stream, std::shared_ptr<WsState> state, const WebSocketHandler &socket);
    void wake_reader_when_done(); // while draining
    Task<std::size_t> tunnel_read(std::uint32_t id, std::shared_ptr<H2Stream> stream, std::span<std::byte> buffer, Deadline deadline);
    Task<> tunnel_write(std::uint32_t id, std::shared_ptr<H2Stream> stream, std::span<const std::byte> data);
    void frame(int type, int flags, std::uint32_t stream, std::string_view payload);
    void handle(int type, int flags, std::uint32_t id, std::string_view payload);
    void data(int flags, std::uint32_t id, std::string_view payload);
    void headers(int flags, std::uint32_t id, std::string_view payload);
    void header_block();
    void settings(int flags, std::uint32_t id, std::string_view payload);
    void window_update(std::uint32_t id, std::string_view payload);
    void error(int code);                       // connection error: GOAWAY
    void reset(std::uint32_t id, int code);     // stream error: RST_STREAM
    void close_stream(std::uint32_t id, bool by_us);
    void cancel_handler(const std::shared_ptr<H2Stream> &stream); // on the loop's next turn, not in the middle of a frame
    bool idle_stream(std::uint32_t id) const noexcept { return id % 2 == 0 || id > last_stream_; }
    void end_request(std::uint32_t id);
    void start(std::uint32_t id, int status);   // runs the handler, or answers with status when it is not 0
    void start_streaming(std::uint32_t id, bool ended);
    void send_continue(std::uint32_t id);
    void wake(H2Stream &stream) noexcept { stream.arrived.notify(loop); }
    Task<std::optional<std::string>> read_body(std::uint32_t id, std::shared_ptr<H2Stream> stream); // one Body::next()
    void reap();
    Task<> serve_stream(std::uint32_t id, std::shared_ptr<H2Stream> stream, int status);
    Task<> respond(std::uint32_t id, std::shared_ptr<H2Stream> stream, Response response, bool head_only);
    Task<bool> send_data(std::uint32_t id, std::shared_ptr<H2Stream> stream, std::string_view data, bool last); // false: the stream is gone

    const Handler &handler_;
    Timeouts timeouts_;
    std::size_t max_body_, max_streamed_body_, min_body_rate_, max_message_, max_queue_, min_compress_size_;
    HpackDecoder decoder_;
    std::map<std::uint32_t, std::shared_ptr<H2Stream>> streams_;
    std::deque<std::pair<std::uint32_t, bool>> closed_; // recently closed streams, true when this side reset them
    std::uint32_t last_stream_ = 0;
    std::int64_t send_window_ = 65535, initial_window_ = 65535;
    std::size_t max_frame_ = 16384;                    // what the peer accepts
    std::uint32_t continuing_ = 0;                     // the stream of a header block that is not complete
    int block_flags_ = 0;
    std::string block_;
    Deadline block_deadline_ = no_deadline, idle_since_ = Clock::now();
    bool greeted_ = false;                             // the peer's SETTINGS arrived
    std::size_t resets_ = 0, completed_ = 0;
};

inline std::string client_name(const TcpStream &) { return {}; }
template <class Stream> std::string client_name(const Stream &stream) { return stream.client_name(); }

template <class Stream> Task<> h2_write(Stream &stream, H2 &h2, std::chrono::milliseconds limit) {
    try {
        while (!h2.dead) {
            while (h2.out.empty() && !h2.dead && !h2.closing) co_await h2.outgoing.wait();
            if (h2.dead || h2.out.empty()) break;
            std::string batch;
            batch.swap(h2.out);
            co_await stream.write_all(std::as_bytes(std::span(batch)), Clock::now() + limit);
            h2.written += batch.size();
            h2.progress.notify(h2.loop);
        }
    } catch (const std::exception &) { h2.fail(); }
}

// buffer holds what was read already, from the start of the client preface.
template <class Stream> Task<> h2_session(Stream &stream, const Handler &handler, Timeouts limits, Limits sizes, std::string buffer, Live &live) {
    const auto h2 = std::make_unique<H2>(EventLoop::current(), stream.fd(), handler, limits, sizes);
    h2->client_name = client_name(stream);
    h2->remote_address = live.address;
    h2->monitor = &live.shared.monitor;
    struct Registered { Live &live; ~Registered() { live.h2 = nullptr; } } registered{live};
    live.h2 = h2.get();
    if (live.shared.draining) h2->drain();
    Task<> writer = h2_write(stream, *h2, limits.write);
    co_await Start{writer};
    try {
        const auto preface_deadline = Clock::now() + limits.header;
        while (buffer.size() < h2::preface.size() && h2::preface.starts_with(buffer))
            if (!co_await fill(stream, buffer, preface_deadline)) break;
        if (buffer.starts_with(h2::preface)) {
            buffer.erase(0, h2::preface.size());
            std::array<char, 16384> chunk;
            while (true) {
                h2->process(buffer);
                if (h2->closing || h2->dead) break;
                std::size_t n = 0;
                bool quiet = false;
                try { n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), h2->next_deadline()); }
                catch (const std::system_error &e) {
                    if (e.code() != std::errc::timed_out) throw;
                    quiet = true;
                }
                if (!quiet) {
                    if (n == 0) break;
                    buffer.append(chunk.data(), n);
                }
                h2->tick();
            }
        }
    } catch (const std::exception &) { h2->fail(); }
    h2->stop();
    co_await Within{h2->loop, writer, Clock::now() + limits.write};
    if (!writer.await_ready()) h2->fail();
    co_await Joined{writer};
    if (!h2->dead) {
        // Reading to the end first: closing with unread data would reset the connection and lose the GOAWAY.
        stream.shutdown_send();
        const auto deadline = Clock::now() + std::chrono::seconds(1);
        try { for (std::string rest; co_await fill(stream, rest, deadline); rest.clear()) {} } catch (const std::system_error &) {}
    }
    h2->fd = -1;
    stream.close();
    for (auto &[id, task] : h2->tasks) co_await Joined{task}; // the connection counts until its handlers end
}

} // namespace ieum::itda::http::detail
