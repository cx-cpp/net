#include "http2_client_internal.hpp"
#include "http2_frames_internal.hpp"
#include <cerrno>
#include <charconv>
#include <sys/socket.h>

namespace ieum::itda::http::detail {

using namespace h2;

namespace {
constexpr std::int64_t stream_window = 1024 * 1024, connection_window = 4 * 1024 * 1024;

std::exception_ptr failed(const char *why) { return std::make_exception_ptr(std::runtime_error(std::string("itda: ") + why)); }
std::exception_ptr timed_out() { return std::make_exception_ptr(std::system_error(std::make_error_code(std::errc::timed_out), "itda: no HTTP/2 response")); }
} // namespace

struct H2Client::Wait {
    Stream &stream;
    itda::detail::CancelState *cancel = nullptr;
    bool await_ready() const noexcept { return false; }
    template <class P> void await_suspend(std::coroutine_handle<P> h) {
        cancel = itda::detail::cancel_of(h);
        if (cancel && cancel->cancelled) return stream.loop->resume_later(h);
        stream.waiter = h;
        if (cancel) cancel->arm([](void *s) { static_cast<Stream *>(s)->wake(); }, &stream);
    }
    void await_resume() const {
        if (!cancel) return;
        cancel->disarm();
        if (cancel->cancelled) throw Cancelled();
    }
};

H2Client::H2Client(std::unique_ptr<Connection> connection) : connection_(std::move(connection)), active_(&EventLoop::current()) {
    out_ = preface;
    // No pushed responses, and a window large enough not to slow a download down.
    frame(settings_frame, 0, 0, std::string("\0\2", 2) + u32(0) + std::string("\0\4", 2) + u32(stream_window));
    frame(window_frame, 0, 0, u32(connection_window - default_window));
}

bool H2Client::usable(const EventLoop &loop) const noexcept {
    return !dead_ && !goaway_ && next_id_ < 0x7fffffff && streams_.size() < max_streams_ && (!active_ || active_ == &loop);
}

void H2Client::frame(int type, int flags, std::uint32_t id, std::string_view payload) {
    if (!dead_) append_frame(out_, type, flags, id, payload);
}

bool H2Client::waiting() const noexcept {
    for (const auto &[id, stream] : streams_)
        if (!stream->done) return true;
    return false;
}

void H2Client::activate() {
    if (active_) return;
    active_ = &EventLoop::current();
    connection_->resume(*active_);
}

void H2Client::rest() noexcept {
    if (reading_ || writing_ || dead_ || !active_ || waiting()) return;
    connection_->park();
    active_ = nullptr;
    idle_since_ = Clock::now();
}

bool H2Client::alive(Clock::duration keep) const noexcept {
    if (dead_ || goaway_) return false;
    if (active_) return true; // its reading task sees what arrives
    char byte;
    const bool quiet = ::recv(connection_->fd(), &byte, 1, MSG_PEEK | MSG_DONTWAIT) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
    return quiet && Clock::now() - idle_since_ < keep;
}

void H2Client::flush() {
    if (writing_ || out_.empty() || dead_) return;
    activate();
    writing_ = true;
    active_->spawn(write(shared_from_this()));
}

void H2Client::start_reading() {
    if (reading_ || dead_ || !waiting()) return;
    activate();
    reading_ = true;
    active_->spawn(read(shared_from_this()));
}

Task<> H2Client::write(std::shared_ptr<H2Client> self) {
    struct Gone { H2Client &c; bool ran = false; ~Gone() { if (!ran) c.dead_ = true; } } gone{*self}; // the loop was destroyed
    try {
        while (!self->out_.empty() && !self->dead_) {
            std::string batch;
            batch.swap(self->out_);
            co_await self->connection_->write_all(std::as_bytes(std::span(batch)), Clock::now() + std::chrono::seconds(30));
            for (auto &[id, stream] : self->streams_) stream->wake(); // one may be waiting to send more
        }
    } catch (const std::exception &) { self->broken(std::current_exception()); }
    gone.ran = true;
    self->writing_ = false;
    self->rest();
}

Task<> H2Client::read(std::shared_ptr<H2Client> self) {
    struct Gone { H2Client &c; bool ran = false; ~Gone() { if (!ran) c.dead_ = true; } } gone{*self};
    H2Client &c = *self;
    try {
        std::array<char, 16384> chunk;
        while (!c.dead_) {
            c.process();
            c.flush();
            if (!c.waiting() || c.dead_) break;
            // Requests come and go while this waits, so their deadlines are looked at often enough.
            Deadline deadline = Clock::now() + std::chrono::milliseconds(100);
            std::size_t n = 0;
            bool quiet = false;
            try { n = co_await c.connection_->read_some(std::as_writable_bytes(std::span(chunk)), deadline); }
            catch (const std::system_error &e) {
                if (e.code() != std::errc::timed_out) throw;
                quiet = true;
            }
            const auto now = Clock::now();
            std::vector<std::uint32_t> late;
            for (const auto &[id, stream] : c.streams_)
                if (!stream->done && now >= stream->deadline) late.push_back(id);
            for (const auto id : late) {
                auto &stream = *c.streams_.at(id);
                stream.failure = timed_out();
                stream.done = true;
                c.frame(rst_frame, 0, id, u32(cancel));
                stream.wake();
            }
            if (quiet) continue;
            if (n == 0) { c.broken(failed("connection closed before the response")); break; }
            c.in_.append(chunk.data(), n);
        }
        c.flush();
    } catch (const std::exception &) { c.broken(std::current_exception()); }
    gone.ran = true;
    c.reading_ = false;
    c.rest();
}

void H2Client::finish(Stream &stream) {
    if (stream.done) return;
    const std::string declared = stream.response.header("content-length");
    if (!declared.empty() && !stream.head && stream.response.status != 304 && declared != std::to_string(stream.response.body.size()))
        stream.failure = failed("malformed response: the body does not match its Content-Length");
    stream.done = true;
    stream.wake();
}

void H2Client::abort(std::uint32_t id, const char *why, int code) {
    auto &stream = *streams_.at(id);
    stream.failure = failed(why);
    stream.done = true;
    frame(rst_frame, 0, id, u32(static_cast<std::uint32_t>(code)));
    stream.wake();
}

void H2Client::broken(std::exception_ptr why) noexcept {
    dead_ = true;
    out_.clear();
    if (connection_->fd() >= 0) ::shutdown(connection_->fd(), SHUT_RDWR); // wakes the other task
    for (auto &[id, stream] : streams_) {
        if (!stream->done) stream->failure = why, stream->done = true;
        stream->wake();
    }
}

void H2Client::error(int code, const char *why) {
    frame(goaway_frame, 0, 0, u32(0) + u32(static_cast<std::uint32_t>(code)));
    if (!out_.empty()) { // told if it can be, without waiting for it
        [[maybe_unused]] auto ignored = connection_->write_all(std::as_bytes(std::span(out_)), Clock::now());
    }
    broken(failed(why));
}

void H2Client::process() {
    std::size_t at = 0;
    while (!dead_ && in_.size() - at >= 9) {
        const std::string_view head = std::string_view(in_).substr(at, 9);
        const std::size_t length = read_u32(head) >> 8;
        if (length > max_frame) return error(frame_size_error, "malformed response: HTTP/2 frame too large");
        if (in_.size() - at < 9 + length) break;
        handle(static_cast<unsigned char>(head[3]), static_cast<unsigned char>(head[4]), read_u32(head, 5) & 0x7fffffff, std::string_view(in_).substr(at + 9, length));
        at += 9 + length;
    }
    if (!dead_) in_.erase(0, at);
    if (out_.size() > 1024 * 1024) error(enhance_your_calm, "the server floods the connection");
}

void H2Client::handle(int type, int flags, std::uint32_t id, std::string_view payload) {
    const auto wrong = [this] { error(protocol_error, "malformed response: HTTP/2 protocol error"); };
    if (continuing_ && (type != continuation_frame || id != continuing_)) return wrong();
    const auto found = id ? streams_.find(id) : streams_.end();
    Stream *stream = found != streams_.end() && !found->second->done ? found->second.get() : nullptr;
    switch (type) {
    case data_frame: {
        const auto size = static_cast<std::uint32_t>(payload.size());
        if (!id || id >= next_id_ || !unpad(flags, payload)) return wrong();
        if (size) frame(window_frame, 0, 0, u32(size));
        if (!stream) return; // given up
        if (!stream->headers) return wrong();
        if (payload.size() > stream->max_body - stream->response.body.size()) return abort(id, "response body is larger than max_response_body", cancel);
        stream->response.body += payload;
        if (flags & end_stream) return finish(*stream);
        if (size) frame(window_frame, 0, id, u32(size));
        return;
    }
    case headers_frame:
        if (!id || id >= next_id_ || !(id % 2) || !unpad(flags, payload)) return wrong();
        if (flags & with_priority) {
            if (payload.size() < 5) return wrong();
            payload.remove_prefix(5);
        }
        continuing_ = id;
        block_flags_ = flags;
        block_ = payload;
        if (flags & end_headers) header_block();
        return;
    case continuation_frame:
        if (!continuing_) return wrong();
        block_ += payload;
        if (block_.size() > 64 * 1024) return error(enhance_your_calm, "malformed response: head too large");
        if (flags & end_headers) header_block();
        return;
    case rst_frame:
        if (!id || id >= next_id_ || payload.size() != 4) return wrong();
        if (!stream) return;
        stream->refused = read_u32(payload) == refused_stream;
        stream->failure = failed("the server reset the request");
        stream->done = true;
        return stream->wake();
    case settings_frame:
        if (id || payload.size() % 6) return wrong();
        if (flags & ack) return;
        for (std::size_t at = 0; at < payload.size(); at += 6) {
            const int name = static_cast<unsigned char>(payload[at]) << 8 | static_cast<unsigned char>(payload[at + 1]);
            const std::uint32_t value = read_u32(payload, at + 2);
            if (name == 3) max_streams_ = std::min<std::uint32_t>(value, 100);
            if (name == 4) {
                if (value > max_window) return wrong();
                for (auto &[key, s] : streams_) s->send_window += static_cast<std::int64_t>(value) - initial_window_, s->wake();
                initial_window_ = value;
            }
            if (name == 5) {
                if (value < max_frame || value > 0xffffff) return wrong();
                max_frame_ = value;
            }
        }
        return frame(settings_frame, ack, 0, {});
    case ping_frame:
        if (id || payload.size() != 8) return wrong();
        if (!(flags & ack)) frame(ping_frame, ack, 0, payload);
        return;
    case goaway_frame: {
        if (id || payload.size() < 8) return wrong();
        goaway_ = true;
        const std::uint32_t last = read_u32(payload) & 0x7fffffff;
        for (auto &[key, s] : streams_)
            if (key > last && !s->done) s->refused = true, s->failure = failed("the server is closing the connection"), s->done = true, s->wake();
        return;
    }
    case window_frame: {
        if (payload.size() != 4) return wrong();
        const std::int64_t increment = read_u32(payload) & 0x7fffffff;
        if (!id) {
            if (!increment || send_window_ + increment > max_window) return wrong();
            send_window_ += increment;
            for (auto &[key, s] : streams_) s->wake();
        } else if (stream) {
            if (!increment || stream->send_window + increment > max_window) return abort(id, "malformed response: bad HTTP/2 window", flow_control_error);
            stream->send_window += increment;
            stream->wake();
        }
        return;
    }
    case push_frame: return wrong();
    default: return; // priority and unknown frames
    }
}

void H2Client::header_block() {
    const std::uint32_t id = std::exchange(continuing_, 0);
    std::vector<Header> fields;
    bool too_large = false;
    // Every block is decoded, also of a request given up, to keep the table in step with the server.
    if (!decoder_.decode(std::exchange(block_, {}), fields, max_head_size, too_large)) return error(compression_error, "malformed response: bad header block");
    const auto found = streams_.find(id);
    if (found == streams_.end() || found->second->done) return;
    Stream &stream = *found->second;
    const bool ended = block_flags_ & end_stream;
    if (too_large) return abort(id, "malformed response: head too large", cancel);
    if (stream.headers) { // trailers are not kept
        if (!ended) return abort(id, "malformed response: headers after the body began", protocol_error);
        return finish(stream);
    }
    int status = 0;
    for (auto &[name, value] : fields) {
        if (name == ":status" && !status) {
            const auto [end, bad] = std::from_chars(value.data(), value.data() + value.size(), status);
            if (bad != std::errc{} || end != value.data() + value.size() || status < 100 || status > 999) status = -1;
        } else if (name.starts_with(':') || !is_token(name) || !is_value(value)) status = -1;
        if (status < 0) return abort(id, "malformed response: bad header", protocol_error);
    }
    if (!status) return abort(id, "malformed response: no status", protocol_error);
    if (status < 200) return; // interim
    stream.headers = true;
    stream.response.status = status;
    for (auto &[name, value] : fields)
        if (!name.starts_with(':')) stream.response.headers.push_back({std::move(name), std::move(value)});
    if (ended) finish(stream);
}

Task<Response> H2Client::send(std::string method, Url url, const std::string &body, const ClientOptions &options, Deadline deadline, bool &repeat) {
    repeat = false;
    activate();
    const std::uint32_t id = next_id_;
    next_id_ += 2;
    const auto stream = std::make_shared<Stream>();
    stream->send_window = initial_window_;
    stream->max_body = options.max_response_body;
    stream->deadline = deadline;
    stream->head = method == "HEAD";
    stream->loop = active_;
    streams_.emplace(id, stream);
    // Also when this coroutine is cancelled or destroyed: the server is told to stop.
    struct Leave {
        H2Client &c;
        std::uint32_t id;
        ~Leave() {
            const auto it = c.streams_.find(id);
            if (it == c.streams_.end()) return;
            const bool unfinished = !it->second->done;
            c.streams_.erase(it);
            if (unfinished) {
                c.frame(rst_frame, 0, id, u32(cancel));
                try { c.flush(); } catch (const std::exception &) { c.broken(std::current_exception()); }
            }
        }
    } leave{*this, id};

    std::string block;
    hpack_encode(block, ":method", method);
    hpack_encode(block, ":scheme", url.tls ? "https" : "http");
    hpack_encode(block, ":authority", url.authority);
    hpack_encode(block, ":path", url.target);
    for (const auto &h : options.headers) {
        std::string name = h.name;
        for (char &c : name) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (name == "keep-alive" || name == "upgrade" || name == "proxy-connection" || (name == "te" && h.value != "trailers")) continue; // not in HTTP/2
        hpack_encode(block, name, h.value);
    }
    if (!body.empty() || method == "POST" || method == "PUT" || method == "PATCH") hpack_encode(block, "content-length", std::to_string(body.size()));
    for (std::size_t at = 0; at == 0 || at < block.size(); at += max_frame_) {
        const bool last = at + max_frame_ >= block.size();
        const int flags = (last ? end_headers : 0) | (at == 0 && body.empty() ? end_stream : 0);
        frame(at == 0 ? headers_frame : continuation_frame, flags, id, std::string_view(block).substr(at, max_frame_));
    }
    flush();
    start_reading();

    for (std::size_t at = 0; at < body.size() && !stream->done;) {
        const std::int64_t window = std::min(send_window_, stream->send_window);
        if (window <= 0 || out_.size() > 256 * 1024) { co_await Wait{*stream}; continue; } // the server or the socket is behind
        const std::size_t n = std::min({body.size() - at, max_frame_, max_frame, static_cast<std::size_t>(window)});
        frame(data_frame, at + n == body.size() ? end_stream : 0, id, std::string_view(body).substr(at, n));
        send_window_ -= static_cast<std::int64_t>(n);
        stream->send_window -= static_cast<std::int64_t>(n);
        at += n;
        flush();
    }
    while (!stream->done) co_await Wait{*stream};
    if (stream->failure) {
        const bool repeatable = method == "GET" || method == "HEAD" || method == "PUT" || method == "DELETE" || method == "OPTIONS" || method == "TRACE";
        repeat = stream->refused || (dead_ && !stream->headers && repeatable);
        std::rethrow_exception(stream->failure);
    }
    co_return std::move(stream->response);
}

} // namespace ieum::itda::http::detail
