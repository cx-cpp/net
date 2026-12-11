#pragma once
#include "ieum/itda/http.hpp"
#include "websocket_internal.hpp"
#include <algorithm>
#include <array>
#include <exception>
#include <cstdio>
#include <memory>
#include <span>
#include <stdexcept>
#include <system_error>

// Connection logic shared by the plain and TLS servers; Stream needs read_some, write_all and close like TcpStream.
namespace ieum::itda::http::detail {

bool iequals(std::string_view a, std::string_view b) noexcept;
bool is_token(std::string_view s) noexcept;
bool is_value(std::string_view s) noexcept;
bool is_target(std::string_view s) noexcept;
bool valid(const Response &r) noexcept;
std::string serialize(const Response &r, bool keep_alive, bool head_only);
std::string serialize_head(const Response &r, bool keep_alive, std::optional<std::uint64_t> length, bool chunked);
std::string chunk_frame(std::string_view data);
Response file_under(const std::string &root, std::string_view encoded); // a file below root, or 404
Head failed(int status);
const Handler *special_handler(const Handler &handler, const Request &request); // the handler for this request if it takes http::Body or a WebSocket
std::string upgrade_reply(const Head &head); // the 101 reply to a WebSocket handshake, empty when it is not a valid one
std::string websocket_accept(std::string_view key);
bool origin_allowed(const Request &request, const std::vector<std::string> *allowed);
std::size_t default_max_connections() noexcept;
bool out_of_resources(const std::error_code &e) noexcept;

// Client pieces shared with the TLS module.
struct Url {
    std::string host, authority, target;
    std::uint16_t port = 80;
    bool tls = false;
};
Url parse_url(const std::string &url); // http:// or https://; throws std::invalid_argument
void check_request(const std::string &method, const ClientOptions &options); // throws std::invalid_argument
std::string build_request(const std::string &method, const Url &url, const std::string &body, const ClientOptions &options);
Response parse_response_head(std::string_view text);
std::size_t content_length(const Response &response); // no_length when absent
inline constexpr std::size_t no_length = static_cast<std::size_t>(-1);
[[noreturn]] void malformed(const char *why);
std::string_view trim(std::string_view s) noexcept;

struct Shared {
    Handler handler;
    Timeouts timeouts;
    std::size_t active = 0, max_connections = 0;
    Limits limits{};
};

template <class Stream> Task<> send(Stream &stream, std::string_view text, std::chrono::milliseconds limit) { co_await stream.write_all(std::as_bytes(std::span(text)), Clock::now() + limit); }

template <class Stream> Task<bool> fill(Stream &stream, std::string &buffer, Deadline deadline) {
    std::array<char, 4096> chunk;
    const auto n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), deadline);
    buffer.append(chunk.data(), n);
    co_return n != 0;
}

// Returns false when the body could not be completed; the connection must then be closed.
template <class Stream> Task<bool> send_stream(Stream &stream, const Response &r, bool keep_alive, bool head_only, bool chunked, std::chrono::milliseconds limit) {
    auto &source = *r.body_stream;
    const bool bodiless = r.status == 204 || r.status == 304;
    co_await send(stream, serialize_head(r, keep_alive, source.length, chunked), limit);
    if (head_only || bodiless) co_return true;
    std::uint64_t sent = 0;
    while (true) {
        std::optional<std::string> piece;
        try { piece = co_await source.next(); }
        catch (...) { co_return false; } // the status is already out, so closing is the only way to report it
        if (!piece) break;
        if (piece->empty()) continue; // an empty chunk would end a chunked body
        sent += piece->size();
        if (source.length && sent > *source.length) co_return false;
        if (chunked) co_await send(stream, chunk_frame(*piece), limit);
        else co_await send(stream, *piece, limit);
        co_await sleep_for(std::chrono::milliseconds(0)); // let other connections run when writes never block
    }
    if (chunked) co_await send(stream, "0\r\n\r\n", limit);
    co_return !source.length || sent == *source.length;
}

// Starts the task and waits until it finishes or the deadline passes; false means it is still running.
struct TimeLimit {
    EventLoop &loop;
    Task<Response> &task;
    Deadline deadline;
    std::optional<EventLoop::Sleepers::iterator> timer{};

    bool await_ready() const noexcept { return false; }
    bool await_suspend(std::coroutine_handle<> h) {
        if (!task.await_suspend(h)) return false; // finished without suspending, so no timer
        timer = loop.wake_at(deadline, h);
        return true;
    }
    bool await_resume() noexcept {
        if (!task.await_ready()) { task.resume_on_finish(std::noop_coroutine()); return false; } // the timer fired
        if (timer) loop.cancel_wake(*timer);
        return true;
    }
};

// Waits for a task that outlived its time limit; its result or exception is dropped.
struct Finish {
    Task<Response> &task;
    bool await_ready() const noexcept { return task.await_ready(); }
    void await_suspend(std::coroutine_handle<> h) noexcept { task.resume_on_finish(h); }
    void await_resume() const noexcept {}
};

// The unread part of a streamed request body. buffer holds what was received after the head.
struct Incoming {
    std::string &buffer;
    Timeouts limits;
    bool chunked, expect_continue;
    std::size_t remaining; // of a Content-Length body
    ChunkedDecoder decoder;
    bool done = !chunked && remaining == 0;
    int status = 0;             // what to answer when the body itself is bad or too large
    std::exception_ptr error{}; // set once the body cannot be completed
    bool closed = false, reading = false; // closed: the handler returned, so the connection is no longer the body's
    std::coroutine_handle<> waiter{};     // the exchange, waiting for a read that was under way when the handler returned
};

[[noreturn]] inline void cut_short() { throw std::system_error(std::make_error_code(std::errc::connection_reset), "itda: the request body was cut short"); }

// Returns as soon as there is something, within Timeouts::body.
template <class Stream> Task<std::optional<std::string>> receive_piece(Stream &stream, Incoming &in) {
    const auto deadline = Clock::now() + in.limits.body;
    if (std::exchange(in.expect_continue, false) && in.buffer.empty()) co_await send(stream, "HTTP/1.1 100 Continue\r\n\r\n", in.limits.write);
    std::string piece;
    if (in.chunked) {
        while (true) {
            const auto status = in.decoder.feed(in.buffer, piece);
            if (status == ChunkedDecoder::Status::error) {
                in.status = in.decoder.error();
                throw Error(in.status, in.status == 413 ? "request body too large" : "bad request body");
            }
            in.done = status == ChunkedDecoder::Status::done;
            if (!piece.empty()) co_return std::move(piece);
            if (in.done) co_return std::nullopt;
            if (!co_await fill(stream, in.buffer, deadline)) cut_short();
        }
    }
    if (!in.buffer.empty()) { // arrived together with the head
        piece = in.buffer.substr(0, in.remaining);
        in.buffer.erase(0, piece.size());
    } else {
        piece.resize(std::min<std::size_t>(in.remaining, 16 * 1024));
        const auto n = co_await stream.read_some(std::as_writable_bytes(std::span(piece)), deadline);
        if (n == 0) cut_short();
        piece.resize(n);
    }
    in.remaining -= piece.size();
    in.done = in.remaining == 0;
    co_return std::move(piece);
}

// One call of Body::next(). The stream and the buffer are touched only while the handler has not returned.
template <class Stream> Task<std::optional<std::string>> read_piece(Stream &stream, std::shared_ptr<Incoming> in) {
    if (in->closed) throw std::logic_error("itda: http::Body used after its handler returned");
    if (in->reading) throw std::logic_error("itda: http::Body::next() called while another call is waiting");
    if (in->error) std::rethrow_exception(in->error);
    if (in->done) co_return std::nullopt;
    in->reading = true;
    std::optional<std::string> piece;
    try { piece = co_await receive_piece(stream, *in); }
    catch (...) { in->error = std::current_exception(); }
    in->reading = false;
    const auto error = in->error;
    if (in->waiter) EventLoop::current().wake_at(Clock::now(), std::exchange(in->waiter, {})); // runs after this call has finished
    if (error) std::rethrow_exception(error);
    co_return std::move(piece);
}

// Waits for the read that the handler left behind.
struct ReadFinished {
    Incoming &in;
    bool await_ready() const noexcept { return !in.reading; }
    void await_suspend(std::coroutine_handle<> h) noexcept { in.waiter = h; }
    void await_resume() const noexcept {}
};

// Discards an unread body after the last response: closing with unread data would reset the connection and lose the response.
template <class Stream> Task<> drain(Stream &stream, Incoming &in) {
    const auto deadline = Clock::now() + in.limits.body;
    bool to_end = in.status != 0; // the end of a bad or too large body cannot be found, so read until the client closes
    while (true) {
        if (in.chunked && !to_end) {
            std::string dropped;
            const auto status = in.decoder.feed(in.buffer, dropped);
            if (status == ChunkedDecoder::Status::done) co_return;
            to_end = status == ChunkedDecoder::Status::error;
        } else if (!in.chunked) {
            const auto n = std::min(in.remaining, in.buffer.size());
            in.remaining -= n;
            if (in.remaining == 0) co_return;
        }
        if (to_end || !in.chunked) in.buffer.clear();
        if (!co_await fill(stream, in.buffer, deadline)) co_return;
    }
}

template <class Stream> Task<> h2_session(Stream &stream, const Handler &handler, Timeouts limits, std::size_t max_streamed_body, std::string buffer); // http2_internal.hpp

template <class Stream> Task<> exchange(Stream &stream, const Handler &handler, Timeouts limits, Limits sizes) {
    bool first = true; // an HTTP/2 preface can only open a connection
    std::string buffer; // may already hold the next pipelined request
    while (true) {
        if (buffer.empty() && !co_await fill(stream, buffer, Clock::now() + limits.idle)) co_return;
        const auto header_deadline = Clock::now() + limits.header;
        std::size_t end;
        while ((end = buffer.find("\r\n\r\n")) == std::string::npos && buffer.size() <= max_head_size)
            if (!co_await fill(stream, buffer, header_deadline)) co_return;
        if (std::exchange(first, false) && sizes.http2 && buffer.starts_with("PRI * HTTP/2.0\r\n\r\n")) {
            co_await h2_session(stream, handler, limits, sizes.max_streamed_body, std::move(buffer));
            co_return;
        }
        // The size of a Content-Length body is checked after routing, which decides the limit.
        Head head = end == std::string::npos || end + 4 > max_head_size ? failed(431) : parse_head(std::string_view(buffer).substr(0, end + 4), static_cast<std::size_t>(-1));
        const Handler *special = head.error ? nullptr : special_handler(handler, head.request);
        const bool streaming = special && special->target<StreamingHandler>();
        if (!head.error && !streaming && head.content_length > max_body_size) head.error = 413;
        if (head.error) { co_await send(stream, serialize({.status = head.error}, false, false), limits.write); co_return; }
        if (const auto *socket = special ? special->target<WebSocketHandler>() : nullptr) {
            if (const std::string reply = upgrade_reply(head); !reply.empty()) {
                if (!origin_allowed(head.request, socket->origins.get())) { co_await send(stream, serialize({.status = 403}, false, false), limits.write); co_return; }
                co_await send(stream, reply, limits.write);
                buffer.erase(0, end + 4);
                const std::shared_ptr<WsState> state(new WsState{EventLoop::current(), stream.fd(), sizes.max_message_size, sizes.max_send_queue});
                head.request.upgrade = state;
                Task<Response> work = handler(std::move(head.request));
                co_await ws_session(stream, state, std::move(buffer), limits, std::move(work));
                co_return;
            }
        }
        // The head stays at the front of buffer for the time limit log; a chunked body needs it gone, so keep a copy then.
        std::size_t used = end + 4; // bytes of buffer this request takes
        std::string chunked_line;
        if (head.chunked && !streaming) {
            chunked_line = buffer.substr(0, buffer.find('\r'));
            buffer.erase(0, used);
            used = 0;
        }
        const auto expect = head.request.header_view("expect");
        const bool wants_continue = head.request.minor_version == 1 && expect && iequals(*expect, "100-continue");
        std::shared_ptr<Incoming> incoming; // the body of a streaming handler, which reads it itself
        if (streaming) {
            buffer.erase(0, used); // no time limit, so no log line that needs the head
            used = 0;
            incoming = std::make_shared<Incoming>(Incoming{buffer, limits, head.chunked, wants_continue, head.content_length, ChunkedDecoder(sizes.max_streamed_body)});
            if (head.content_length > sizes.max_streamed_body) {
                co_await send(stream, serialize({.status = 413}, false, false), limits.write);
                co_await drain(stream, *incoming);
                co_return;
            }
            head.request.body_source = std::make_shared<BodyStream>();
        } else if (wants_continue && (head.chunked ? buffer.empty() : buffer.size() - used < head.content_length)) {
            co_await send(stream, "HTTP/1.1 100 Continue\r\n\r\n", limits.write);
        }
        const auto source = head.request.body_source;
        if (source) source->next = [&stream, incoming] { return read_piece(stream, incoming); };
        const auto body_deadline = Clock::now() + limits.body;
        if (streaming) {
        } else if (head.chunked) {
            ChunkedDecoder decoder;
            ChunkedDecoder::Status status;
            while ((status = decoder.feed(buffer, head.request.body)) == ChunkedDecoder::Status::need_more)
                if (!co_await fill(stream, buffer, body_deadline)) co_return;
            if (status == ChunkedDecoder::Status::error) { co_await send(stream, serialize({.status = decoder.error()}, false, false), limits.write); co_return; }
        } else {
            while (buffer.size() - used < head.content_length)
                if (!co_await fill(stream, buffer, body_deadline)) co_return;
            head.request.body = buffer.substr(used, head.content_length);
            used += head.content_length;
        }

        const bool head_only = head.request.method == "HEAD"; // the handler may move the request away
        const bool http11 = head.request.minor_version == 1;
        Response response;
        try {
            Task<Response> work = handler(std::move(head.request));
            // A plain function is already finished here and skips this.
            if (!streaming && limits.handler.count() > 0 && !work.await_ready() && !co_await TimeLimit{EventLoop::current(), work, Clock::now() + limits.handler}) {
                const Response late = Response::json(Json{{"error", "handler timed out"}}, 503);
                // Nothing may leave this scope before the handler ends: destroying a suspended handler is unsafe.
                try { co_await send(stream, serialize(late, false, head_only), limits.write); } catch (const std::system_error &) {}
                stream.close();
                const std::string_view line = chunked_line.empty() ? std::string_view(buffer) : std::string_view(chunked_line);
                const auto method_end = line.find(' ');
                const auto path_end = line.find_first_of(" ?", method_end + 1);
                std::fprintf(stderr, "itda: handler timed out: %.*s\n", static_cast<int>(path_end), line.data());
                co_await Finish{work}; // the connection keeps counting toward max_connections until then
                co_return;
            }
            response = co_await work;
        }
        catch (const Error &e) { response = Response::json(Json{{"error", e.what()}}, e.status()); }
        catch (const BadRequest &e) { response = Response::json(Json{{"error", e.what()}}, 400); }
        catch (...) { response = {.status = 500}; head.keep_alive = false; }
        buffer.erase(0, used);
        if (incoming) {
            incoming->closed = true; // a Body that outlives the handler must not read from the connection
            co_await ReadFinished{*incoming};
            if (incoming->error) {
                if (!incoming->status) co_return; // the client left or stalled: close, as for a body received whole
                if (response.status < 400) response = {.status = incoming->status};
            }
            if (!incoming->done) head.keep_alive = false; // the rest of the body must not be read as the next request
        }
        if (!valid(response)) { response = {.status = 500}; head.keep_alive = false; }
        if (response.body_stream) {
            const bool chunked = !response.body_stream->length && http11 && response.status != 204 && response.status != 304;
            if (!response.body_stream->length && !http11) head.keep_alive = false; // the close ends the body
            if (!co_await send_stream(stream, response, head.keep_alive, head_only, chunked, limits.write)) co_return;
        } else co_await send(stream, serialize(response, head.keep_alive, head_only), limits.write);
        if (incoming && !incoming->done) co_await drain(stream, *incoming);
        if (!head.keep_alive) co_return;
    }
}

// Accepts connections and runs make(stream, shared) for each; busy_reply sends a plaintext 503 to connections over the limit.
// Reads one response from a connected stream; the request was already sent.
template <class Stream> Task<Response> read_response(Stream &stream, bool head_request, Deadline deadline) {
    std::string buffer;
    Response response;
    while (true) { // an interim 1xx response (other than 101) is skipped
        std::size_t end;
        while ((end = buffer.find("\r\n\r\n")) == std::string::npos) {
            if (buffer.size() > max_head_size) malformed("head too large");
            if (!co_await fill(stream, buffer, deadline)) throw std::runtime_error("itda: connection closed before the response head");
        }
        response = parse_response_head(std::string_view(buffer).substr(0, end + 4));
        buffer.erase(0, end + 4);
        if (response.status < 200 && response.status != 101) continue;
        break;
    }
    if (head_request || response.status < 200 || response.status == 204 || response.status == 304) co_return response;
    const std::string encoding = response.header("transfer-encoding");
    if (!encoding.empty()) {
        if (!iequals(trim(encoding), "chunked")) throw std::runtime_error("itda: unsupported Transfer-Encoding: " + encoding);
        ChunkedDecoder decoder;
        ChunkedDecoder::Status status;
        while ((status = decoder.feed(buffer, response.body)) == ChunkedDecoder::Status::need_more)
            if (!co_await fill(stream, buffer, deadline)) malformed("truncated chunked body");
        if (status == ChunkedDecoder::Status::error) malformed("bad chunked body");
        co_return response;
    }
    const std::size_t length = content_length(response);
    if (length != no_length) {
        while (buffer.size() < length)
            if (!co_await fill(stream, buffer, deadline)) malformed("truncated body");
        response.body = buffer.substr(0, length);
    } else { // no length: the body ends when the server closes
        while (co_await fill(stream, buffer, deadline))
            if (buffer.size() > max_body_size) throw std::runtime_error("itda: response body is larger than max_body_size");
        response.body = std::move(buffer);
    }
    co_return response;
}

template <class Make> Task<> accept_loop(EventLoop &loop, TcpListener &listener, Handler handler, Timeouts timeouts, Limits limits, bool busy_reply, Make make) {
    const auto shared = std::make_shared<Shared>(Shared{std::move(handler), timeouts, 0, limits.max_connections ? limits.max_connections : default_max_connections(), limits});
    static constexpr std::string_view busy = "HTTP/1.1 503 Service Unavailable\r\nRetry-After: 1\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
    while (true) {
        std::optional<TcpStream> stream;
        bool exhausted = false;
        try { stream.emplace(co_await listener.accept()); }
        catch (const std::system_error &e) { if (!out_of_resources(e.code())) throw; exhausted = true; }
        if (exhausted) { co_await loop.sleep_for(limits.accept_backoff); continue; }
        if (shared->active >= shared->max_connections) { if (busy_reply) stream->send_now(std::as_bytes(std::span(busy))); continue; } // the stream closes here
        ++shared->active;
        loop.spawn(make(std::move(*stream), shared));
    }
}

} // namespace ieum::itda::http::detail
