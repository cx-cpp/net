#include "handler_internal.hpp"
#include "http2_internal.hpp"
#include "websocket_internal.hpp"
#include <sys/socket.h>
#include <algorithm>
#include <charconv>
#include <cstring>

namespace ieum::itda::http::detail {

using namespace h2;

namespace {
constexpr std::size_t max_block = 64 * 1024, max_streams = 100, max_resets = 1000; // max_resets: cancels allowed beyond twice the completed requests
// Windows given out: what one streamed body may have waiting, and the whole connection.
constexpr std::int64_t stream_window = 256 * 1024, connection_window = 4 * 1024 * 1024;

// Builds the Request from the header fields; false when they break the rules of RFC 9113 section 8.
bool make_request(std::vector<Header> &fields, Request &request, std::optional<std::uint64_t> &length, std::string &protocol) {
    std::string authority, scheme, cookie;
    bool regular = false;
    request.major_version = 2;
    request.minor_version = 0;
    for (auto &[name, value] : fields) {
        if (!is_value(value)) return false;
        if (name.starts_with(':')) {
            std::string *target = name == ":method" ? &request.method : name == ":path" ? &request.target : name == ":scheme" ? &scheme : name == ":authority" ? &authority : name == ":protocol" ? &protocol : nullptr;
            if (!target || regular || !target->empty() || value.empty()) return false;
            *target = std::move(value);
            continue;
        }
        regular = true;
        if (!is_token(name) || std::ranges::any_of(name, [](char c) { return c >= 'A' && c <= 'Z'; })) return false;
        if (name == "connection" || name == "keep-alive" || name == "proxy-connection" || name == "transfer-encoding" || name == "upgrade" || (name == "te" && value != "trailers")) return false;
        if (name == "cookie") { cookie += (cookie.empty() ? "" : "; ") + value; continue; }
        if (name == "content-length") {
            std::uint64_t n = 0;
            const auto [end, bad] = std::from_chars(value.data(), value.data() + value.size(), n);
            if (value.empty() || bad != std::errc{} || end != value.data() + value.size() || (length && *length != n)) return false;
            length = n;
        }
        request.headers.push_back({std::move(name), std::move(value)});
    }
    if (!is_token(request.method) || !is_target(request.target) || scheme.empty()) return false;
    if (!protocol.empty()) { // extended CONNECT (RFC 8441); routes see the GET that HTTP/1.1 would have sent
        if (request.method != "CONNECT" || authority.empty()) return false;
        request.method = "GET";
    }
    if (!cookie.empty()) request.headers.push_back({"cookie", std::move(cookie)});
    if (!authority.empty()) {
        std::erase_if(request.headers, [](const Header &h) { return h.name == "host"; });
        request.headers.insert(request.headers.begin(), {"host", std::move(authority)});
    }
    return true;
}
} // namespace

H2::H2(EventLoop &loop, int fd, const Handler &handler, Timeouts timeouts, const Limits &sizes)
    : loop(loop), fd(fd), handler_(handler), timeouts_(timeouts), max_body_(sizes.max_body), max_streamed_body_(sizes.max_streamed_body), min_body_rate_(sizes.min_body_rate), max_message_(sizes.max_message_size), max_queue_(sizes.max_send_queue), min_compress_size_(sizes.min_compress_size) {
    const std::string settings = std::string("\0\3", 2) + u32(max_streams) + std::string("\0\6", 2) + u32(max_head_size) + std::string("\0\10", 2) + u32(1); // 8: WebSockets
    frame(settings_frame, 0, 0, settings);
    frame(window_frame, 0, 0, u32(connection_window - default_window));
}

void H2::frame(int type, int flags, std::uint32_t stream, std::string_view payload) {
    if (dead) return;
    const auto before = out.size();
    append_frame(out, type, flags, stream, payload);
    queued += out.size() - before;
    outgoing.notify(loop);
    if (out.size() > 1024 * 1024) fail(); // response data is held back far below this: the peer floods and does not read
}

void H2::fail() noexcept {
    if (dead) return;
    dead = true;
    if (fd >= 0) ::shutdown(fd, SHUT_RDWR);
    outgoing.notify(loop);
    progress.notify(loop);
}

void H2::stop() noexcept {
    closing = true;
    for (auto &[id, stream] : streams_) {
        stream->reset = true;
        wake(*stream);
        cancel_handler(stream);
    }
    streams_.clear();
    outgoing.notify(loop);
    progress.notify(loop);
}

void H2::drain() noexcept {
    if (draining || closing || dead) return;
    draining = true;
    frame(goaway_frame, 0, 0, u32(last_stream_) + u32(no_error));
    for (auto &[id, stream] : streams_)
        if (const auto socket = stream->socket.lock()) socket->close(1001, "server shutting down");
    wake_reader_when_done();
}

// The reader may be waiting for a peer that has nothing to say: ending its direction brings it back to close the connection.
void H2::wake_reader_when_done() {
    if (draining && streams_.empty() && !closing && fd >= 0) ::shutdown(fd, SHUT_RD);
}

void H2::cancel_handler(const std::shared_ptr<H2Stream> &stream) {
    if (stream->running) loop.remote().call([stream] { stream->cancel.cancel(); });
}

void H2::error(int code) {
    if (closing) return;
    frame(goaway_frame, 0, 0, u32(last_stream_) + u32(static_cast<std::uint32_t>(code)));
    closing = true;
}

void H2::close_stream(std::uint32_t id, bool by_us) {
    if (const auto it = streams_.find(id); it != streams_.end()) {
        it->second->reset = true; // for the coroutine that may be sending or reading
        wake(*it->second);
        cancel_handler(it->second);
        streams_.erase(it);
        if (streams_.empty()) idle_since_ = Clock::now();
        progress.notify(loop);
        wake_reader_when_done();
    }
    closed_.emplace_back(id, by_us);
    if (closed_.size() > 2 * max_streams) closed_.pop_front();
}

void H2::reset(std::uint32_t id, int code) {
    frame(rst_frame, 0, id, u32(static_cast<std::uint32_t>(code)));
    close_stream(id, true);
}

void H2::process(std::string &buffer) {
    std::size_t at = 0;
    while (!closing && !dead && buffer.size() - at >= 9) {
        const std::string_view head = std::string_view(buffer).substr(at, 9);
        const std::size_t length = read_u32(head) >> 8;
        if (length > max_frame) { error(frame_size_error); break; }
        if (buffer.size() - at < 9 + length) break;
        handle(static_cast<unsigned char>(head[3]), static_cast<unsigned char>(head[4]), read_u32(head, 5) & 0x7fffffff, std::string_view(buffer).substr(at + 9, length));
        at += 9 + length;
    }
    buffer.erase(0, at);
    reap();
    if (draining && streams_.empty() && tasks.empty()) closing = true; // the GOAWAY is out already
}

void H2::handle(int type, int flags, std::uint32_t id, std::string_view payload) {
    if (!greeted_ && (type != settings_frame || (flags & ack))) return error(protocol_error);
    if (continuing_ && (type != continuation_frame || id != continuing_)) return error(protocol_error);
    switch (type) {
    case data_frame: return data(flags, id, payload);
    case headers_frame: return headers(flags, id, payload);
    case priority_frame:
        if (!id) return error(protocol_error);
        if (payload.size() != 5) return error(frame_size_error);
        if ((read_u32(payload) & 0x7fffffff) == id) return error(protocol_error);
        return;
    case rst_frame:
        if (!id || idle_stream(id)) return error(protocol_error);
        if (payload.size() != 4) return error(frame_size_error);
        close_stream(id, false);
        if (++resets_ > max_resets + 2 * completed_) error(enhance_your_calm); // opening and cancelling requests over and over
        return;
    case settings_frame: return settings(flags, id, payload);
    case push_frame: return error(protocol_error);
    case ping_frame:
        if (id) return error(protocol_error);
        if (payload.size() != 8) return error(frame_size_error);
        if (!(flags & ack)) frame(ping_frame, ack, 0, payload);
        return;
    case goaway_frame:
        if (id) return error(protocol_error);
        if (payload.size() < 8) return error(frame_size_error);
        return; // the requests under way are still answered
    case window_frame: return window_update(id, payload);
    case continuation_frame:
        if (!continuing_) return error(protocol_error);
        block_ += payload;
        if (block_.size() > max_block) return error(enhance_your_calm);
        if (flags & end_headers) header_block();
        return;
    default: return; // unknown frame types are ignored
    }
}

void H2::data(int flags, std::uint32_t id, std::string_view payload) {
    if (!id || idle_stream(id)) return error(protocol_error);
    const auto size = static_cast<std::uint32_t>(payload.size());
    if (!unpad(flags, payload)) return error(protocol_error);
    if (size) frame(window_frame, 0, 0, u32(size)); // bodies are limited per request, not by the connection window
    const auto it = streams_.find(id);
    if (it == streams_.end()) {
        const bool ours = std::ranges::any_of(closed_, [id](const auto &c) { return c.first == id && c.second; });
        if (!ours) frame(rst_frame, 0, id, u32(stream_closed)); // after a reset of ours, data on the way is expected
        return;
    }
    H2Stream &stream = *it->second;
    if (stream.remote_closed) return reset(id, stream_closed);
    if (stream.tunnel) {
        if (size > stream.recv_window) return reset(id, flow_control_error);
        // The window opens again as the data is read; padding is done with at once.
        const auto padding = size - static_cast<std::uint32_t>(payload.size());
        stream.recv_window -= static_cast<std::int64_t>(payload.size());
        if (padding && !(flags & end_stream)) frame(window_frame, 0, id, u32(padding));
        stream.inbox += payload;
        if (flags & end_stream) stream.remote_closed = true;
        return wake(stream);
    }
    if (stream.streaming) {
        if (size > stream.recv_window) return reset(id, flow_control_error);
        stream.recv_window -= size;
        stream.received += payload.size();
        if (stream.received > max_streamed_body_) stream.too_large = true;
        if ((stream.closed && !stream.reading) || stream.too_large) { // nothing more is wanted; the response ends the stream
            wake(stream);
            if (flags & end_stream) stream.remote_closed = true;
            return;
        }
        stream.inbox += payload;
        // The window opens again as next() takes the data; padding is done with at once.
        if (const auto padding = size - static_cast<std::uint32_t>(payload.size()); padding && !(flags & end_stream)) {
            stream.recv_window += padding;
            frame(window_frame, 0, id, u32(padding));
        }
        if (flags & end_stream) return end_request(id);
        return wake(stream);
    }
    if (tasks.contains(id)) return; // answered already (413)
    if (stream.request.body.size() + payload.size() > max_body_) return start(id, 413);
    stream.request.body += payload;
    if (flags & end_stream) return end_request(id);
    if (size) frame(window_frame, 0, id, u32(size));
}

void H2::headers(int flags, std::uint32_t id, std::string_view payload) {
    if (!id || !unpad(flags, payload)) return error(protocol_error);
    if (flags & with_priority) {
        if (payload.size() < 5) return error(frame_size_error);
        if ((read_u32(payload) & 0x7fffffff) == id) return error(protocol_error);
        payload.remove_prefix(5);
    }
    continuing_ = id;
    block_flags_ = flags;
    block_ = payload;
    block_deadline_ = Clock::now() + timeouts_.header;
    if (flags & end_headers) header_block();
}

void H2::header_block() {
    const std::uint32_t id = std::exchange(continuing_, 0);
    block_deadline_ = no_deadline;
    std::vector<Header> fields;
    bool too_large = false;
    // Every block is decoded, whatever happens to the stream, to keep the table in step with the peer.
    if (!decoder_.decode(std::exchange(block_, {}), fields, max_head_size, too_large)) return error(compression_error);
    if (const auto it = streams_.find(id); it != streams_.end()) { // trailers
        if (it->second->remote_closed) return reset(id, stream_closed);
        if (it->second->tunnel) return reset(id, protocol_error);
        if (!(block_flags_ & end_stream) || std::ranges::any_of(fields, [](const Header &h) { return h.name.starts_with(':'); })) return reset(id, protocol_error);
        if (it->second->streaming || !tasks.contains(id)) end_request(id);
        return;
    }
    if (id <= last_stream_) {
        const auto found = std::ranges::find_if(closed_, [id](const auto &c) { return c.first == id; });
        if (found == closed_.end()) return error(protocol_error); // stream numbers only grow
        if (!found->second) error(stream_closed);
        return;
    }
    if (id % 2 == 0) return error(protocol_error);
    last_stream_ = id;
    reap();
    // A reset stream still counts while its handler runs.
    const auto waiting = std::ranges::count_if(streams_, [this](const auto &s) { return !tasks.contains(s.first); });
    if (draining || tasks.size() + static_cast<std::size_t>(waiting) >= max_streams) return reset(id, refused_stream); // the client may try again elsewhere
    auto stream = std::make_shared<H2Stream>();
    stream->send_window = initial_window_;
    if (watched(*monitor)) stream->started = Clock::now();
    streams_.emplace(id, stream);
    const bool ended = block_flags_ & end_stream;
    if (too_large) {
        stream->remote_closed = ended;
        return start(id, 431);
    }
    std::string protocol;
    if (!make_request(fields, stream->request, stream->expected, protocol)) return reset(id, protocol_error);
    if (watched(*monitor)) stream->method = stream->request.method, stream->path = stream->request.path();
    if (!protocol.empty()) {
        if (ended) return reset(id, protocol_error);
        if (protocol != "websocket") return start(id, 501);
        if (stream->request.header("sec-websocket-version") != "13") return start(id, 400);
        const Handler *route = special_handler(handler_, stream->request);
        const auto *socket = route ? route->target<WebSocketHandler>() : nullptr;
        if (!socket) return start(id, 404); // a 2xx would tell the client that the tunnel is open
        if (!origin_allowed(stream->request, socket->origins.get())) return start(id, 403);
        return start_tunnel(id, *socket);
    }
    const auto expect = stream->request.header_view("expect");
    stream->expect_continue = !ended && expect && iequals(*expect, "100-continue");
    const Handler *special = special_handler(handler_, stream->request);
    if (special && special->target<StreamingHandler>()) return start_streaming(id, ended);
    if (ended) return end_request(id);
    if (std::exchange(stream->expect_continue, false)) send_continue(id);
    if (stream->expected && *stream->expected > max_body_) return start(id, 413);
    stream->body_deadline = Clock::now() + timeouts_.body;
}

Report H2::report(const H2Stream &stream) const {
    Report report(*monitor, remote_address, 2, stream.started);
    report.request(stream.method, stream.path);
    return report;
}

void H2::end_request(std::uint32_t id) {
    H2Stream &stream = *streams_.at(id);
    stream.remote_closed = true;
    stream.body_deadline = no_deadline;
    const std::uint64_t length = stream.streaming ? stream.received : stream.request.body.size();
    if (stream.expected && *stream.expected != length) return reset(id, protocol_error);
    if (stream.streaming) wake(stream); // its handler runs already
    else start(id, 0);
}

void H2::send_continue(std::uint32_t id) {
    std::string block;
    hpack_encode(block, ":status", "100");
    frame(headers_frame, end_headers, id, block);
}

// The handler runs as soon as the header is in and reads the body itself.
void H2::start_streaming(std::uint32_t id, bool ended) {
    const auto stream = streams_.at(id);
    if (stream->expected && *stream->expected > max_streamed_body_) {
        stream->remote_closed = ended;
        return start(id, 413);
    }
    if (ended && stream->expected && *stream->expected) return reset(id, protocol_error);
    stream->streaming = true;
    stream->remote_closed = ended;
    stream->recv_window = stream_window;
    if (!ended) frame(window_frame, 0, id, u32(stream_window - default_window));
    stream->request.body_source = std::make_shared<BodyStream>();
    stream->pace = {min_body_rate_, timeouts_.body_rate_window, timeouts_.body_rate_window};
    stream->request.body_source->next = [this, id, stream] { return read_body(id, stream); };
    start(id, 0);
}

// The stream of one WebSocket, as ws_session reads and writes it.
struct H2Tunnel {
    H2 &h2;
    std::uint32_t id;
    std::shared_ptr<H2Stream> stream;
    Task<std::size_t> read_some(std::span<std::byte> buffer, Deadline deadline) { return h2.tunnel_read(id, stream, buffer, deadline); }
    Task<> write_all(std::span<const std::byte> data, Deadline) { return h2.tunnel_write(id, stream, data); } // Timeouts::write is kept by the window wait
    void shutdown_send() {
        if (!stream->reset && !h2.dead && !std::exchange(stream->ended, true)) h2.frame(data_frame, end_stream, id, {});
    }
    void close() { shutdown_send(); }
};

void H2::start_tunnel(std::uint32_t id, const WebSocketHandler &socket) {
    const auto stream = streams_.at(id);
    stream->tunnel = true;
    stream->recv_window = stream_window;
    stream->request.client_name = client_name;
    stream->request.remote_address = remote_address;
    const std::shared_ptr<WsState> state(new WsState{loop, -1, max_message_, max_queue_});
    state->interrupt = [this, id, stream] { if (!stream->reset) reset(id, cancel); };
    auto [it, added] = tasks.emplace(id, serve_tunnel(id, stream, state, socket));
    if (added) it->second.await_suspend(std::noop_coroutine());
}

Task<> H2::serve_tunnel(std::uint32_t id, std::shared_ptr<H2Stream> stream, std::shared_ptr<WsState> state, const WebSocketHandler &socket) {
    H2Tunnel tunnel{*this, id, stream};
    std::vector<Header> added;
    if (handler_.target<Router>()) { // its middleware may refuse the handshake
        Request asked = stream->request;
        asked.probe = &stream->request;
        RunHandler run(handler_, std::move(asked), timeouts_.handler, &stream->cancel, true);
        stream->running = true;
        auto outcome = co_await run;
        if (!outcome) {
            const auto late = [&](Response r) { return respond(id, stream, std::move(r), false); };
            const auto describe = [&] { return stream->request.method + " " + stream->request.path(); };
            co_await run.give_up(late, describe);
            stream->running = false;
            co_return;
        }
        stream->running = false;
        if (stream->reset || dead) co_return;
        if (outcome->response.status != switching_protocols) {
            log_failure(stream->request.method + " " + stream->request.path(), outcome->reason);
            Response refusal = std::move(outcome->response);
            if (refusal.status < 300) refusal = {.status = 403}; // a 2xx would tell the client that the tunnel is open
            co_return co_await respond(id, stream, std::move(refusal), false);
        }
        added = std::move(outcome->response.headers);
    }
    std::string block;
    hpack_encode(block, ":status", "200");
    for (const auto &h : negotiate(stream->request, socket.protocols.get(), *state)) hpack_encode(block, h.name, h.value);
    for (const auto &h : added) {
        std::string name = h.name;
        for (char &c : name) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        hpack_encode(block, name, h.value);
    }
    frame(headers_frame, end_headers, id, block);
    frame(window_frame, 0, id, u32(stream_window - default_window));
    { Report accepted = report(*stream); accepted.status(200); }
    stream->request.upgrade = state;
    stream->socket = state;
    if (draining) state->close(1001, "server shutting down");
    Task<Response> work = socket(std::move(stream->request));
    co_await ws_session(tunnel, state, {}, timeouts_, std::move(work));
    if (stream->reset || dead) co_return;
    tunnel.close();
    ++completed_;
    // The peer ends its side after the closing handshake; one that does not is told to stop.
    stream->tunnel_deadline = Clock::now() + std::chrono::seconds(1);
    stream->timed = false;
    while (!stream->remote_closed && !stream->reset && !stream->timed) co_await stream->arrived.wait();
    if (stream->reset || dead) co_return;
    if (stream->remote_closed) close_stream(id, false);
    else reset(id, no_error);
}

Task<std::size_t> H2::tunnel_read(std::uint32_t id, std::shared_ptr<H2Stream> stream, std::span<std::byte> buffer, Deadline deadline) {
    stream->tunnel_deadline = deadline;
    stream->timed = false;
    while (stream->inbox.empty() && !stream->remote_closed && !stream->reset && !stream->timed) co_await stream->arrived.wait();
    stream->tunnel_deadline = no_deadline;
    if (stream->reset) throw std::system_error(std::make_error_code(std::errc::connection_reset), "itda: the WebSocket stream was reset");
    if (const auto n = std::min(buffer.size(), stream->inbox.size())) {
        std::memcpy(buffer.data(), stream->inbox.data(), n);
        stream->inbox.erase(0, n);
        if (!stream->remote_closed) {
            stream->recv_window += static_cast<std::int64_t>(n);
            frame(window_frame, 0, id, u32(static_cast<std::uint32_t>(n)));
        }
        co_return n;
    }
    if (stream->remote_closed) co_return 0;
    throw std::system_error(std::make_error_code(std::errc::timed_out), "itda: nothing from the WebSocket peer");
}

Task<> H2::tunnel_write(std::uint32_t id, std::shared_ptr<H2Stream> stream, std::span<const std::byte> data) {
    if (!co_await send_data(id, stream, {reinterpret_cast<const char *>(data.data()), data.size()}, false))
        throw std::system_error(std::make_error_code(std::errc::connection_reset), "itda: the WebSocket stream was reset");
}

Task<std::optional<std::string>> H2::read_body(std::uint32_t id, std::shared_ptr<H2Stream> stream) {
    // A Body that outlives its handler must not reach for the connection.
    if (stream->closed) throw std::logic_error("itda: http::Body used after its handler returned");
    if (stream->reading) throw std::logic_error("itda: http::Body::next() called while another call is waiting");
    if (std::exchange(stream->expect_continue, false) && stream->inbox.empty() && !stream->remote_closed && !stream->reset) send_continue(id);
    stream->reading = true;
    const auto start = Clock::now();
    stream->read_deadline = stream->pace.deadline(start, timeouts_.body);
    while (stream->inbox.empty() && !stream->remote_closed && !stream->reset && !stream->too_large) co_await stream->arrived.wait();
    stream->reading = false;
    stream->read_deadline = no_deadline;
    if (stream->closed) wake(*stream); // the handler returned and waits for this call
    if (stream->too_large) throw Error(413, "request body too large");
    if (stream->reset) throw std::system_error(std::make_error_code(std::errc::connection_reset), "itda: the request body was cut short");
    if (stream->inbox.empty()) co_return std::nullopt;
    std::string piece = std::exchange(stream->inbox, {});
    stream->pace.took(Clock::now() - start, piece.size());
    if (!stream->remote_closed) {
        stream->recv_window += static_cast<std::int64_t>(piece.size());
        frame(window_frame, 0, id, u32(static_cast<std::uint32_t>(piece.size())));
    }
    co_return std::move(piece);
}

void H2::settings(int flags, std::uint32_t id, std::string_view payload) {
    if (id) return error(protocol_error);
    if (flags & ack) { if (!payload.empty()) error(frame_size_error); return; }
    if (payload.size() % 6) return error(frame_size_error);
    for (std::size_t at = 0; at < payload.size(); at += 6) {
        const int name = static_cast<unsigned char>(payload[at]) << 8 | static_cast<unsigned char>(payload[at + 1]);
        const std::uint32_t value = read_u32(payload, at + 2);
        if (name == 2 && value > 1) return error(protocol_error);
        if (name == 4) {
            if (value > max_window) return error(flow_control_error);
            for (auto &[stream_id, stream] : streams_) stream->send_window += static_cast<std::int64_t>(value) - initial_window_;
            initial_window_ = value;
        }
        if (name == 5) {
            if (value < max_frame || value > 0xffffff) return error(protocol_error);
            max_frame_ = value;
        }
    }
    greeted_ = true;
    frame(settings_frame, ack, 0, {});
    progress.notify(loop);
}

void H2::window_update(std::uint32_t id, std::string_view payload) {
    if (payload.size() != 4) return error(frame_size_error);
    const std::int64_t increment = read_u32(payload) & 0x7fffffff;
    if (!id) {
        if (!increment) return error(protocol_error);
        if (send_window_ + increment > max_window) return error(flow_control_error);
        send_window_ += increment;
    } else {
        if (idle_stream(id)) return error(protocol_error);
        const auto it = streams_.find(id);
        if (it == streams_.end()) return;
        if (!increment) return reset(id, protocol_error);
        if (it->second->send_window + increment > max_window) return reset(id, flow_control_error);
        it->second->send_window += increment;
    }
    progress.notify(loop);
}

void H2::start(std::uint32_t id, int status) {
    auto [it, added] = tasks.emplace(id, serve_stream(id, streams_.at(id), status));
    if (added) it->second.await_suspend(std::noop_coroutine()); // runs until it first waits
}

void H2::reap() {
    const auto erased = std::erase_if(tasks, [](const auto &task) { return task.second.await_ready(); });
    if (erased && tasks.empty() && streams_.empty()) idle_since_ = Clock::now();
}

Task<> H2::serve_stream(std::uint32_t id, std::shared_ptr<H2Stream> stream, int status) {
    const bool head_only = stream->request.method == "HEAD", streaming = stream->streaming;
    Response response{.status = status};
    const Codec *const zip = min_compress_size_ ? codec() : nullptr;
    const std::string accepted = zip ? stream->request.header("accept-encoding") : std::string();
    if (!status) {
        stream->request.client_name = client_name;
        stream->request.remote_address = remote_address;
        const std::string line = stream->request.method + " " + stream->request.path(); // for the logs
        // Only this request fails on a timeout; the connection goes on.
        RunHandler run(handler_, std::move(stream->request), streaming ? std::chrono::milliseconds(0) : timeouts_.handler, &stream->cancel);
        stream->running = true;
        auto outcome = co_await run;
        if (!outcome) {
            const auto late = [&](Response r) { return respond(id, stream, std::move(r), head_only); };
            const auto describe = [&] { return line; };
            co_await run.give_up(late, describe);
            stream->running = false;
            co_return;
        }
        stream->running = false;
        if (!stream->reset && !dead) log_failure(line, outcome->reason); // a client that left gets no 500
        response = std::move(outcome->response);
    }
    if (streaming) {
        stream->closed = true;
        while (stream->reading) co_await stream->arrived.wait(); // a next() that the handler left behind
        if (stream->too_large && response.status < 400) response = {.status = 413};
        stream->inbox.clear();
    }
    if (zip && compress_aside(response, accepted)) co_await compress_on_thread(*zip, response, accepted, min_compress_size_);
    else if (zip) zip->compress_response(response, accepted, min_compress_size_);
    co_await respond(id, std::move(stream), std::move(response), head_only);
}

Task<> H2::respond(std::uint32_t id, std::shared_ptr<H2Stream> stream, Response response, bool head_only) {
    if (stream->reset || dead) co_return;
    Report sent_report = report(*stream); // made when this returns
    sent_report.status(response.status);
    const bool bodiless = response.status == 204 || response.status == 304;
    const auto source = response.body_stream;
    std::optional<std::uint64_t> length = response.body.size();
    if (source) length = source->length;
    std::string block;
    hpack_encode(block, ":status", std::to_string(response.status));
    for (const auto &h : response.headers) {
        std::string name = h.name;
        for (char &c : name) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        hpack_encode(block, name, h.value);
    }
    if (!bodiless && length) hpack_encode(block, "content-length", std::to_string(*length));
    const bool headers_only = head_only || bodiless || (!source && response.body.empty());
    for (std::size_t at = 0; at == 0 || at < block.size(); at += max_frame_) {
        const bool last = at + max_frame_ >= block.size();
        const int flags = (last ? end_headers : 0) | (at == 0 && headers_only ? end_stream : 0);
        frame(at == 0 ? headers_frame : continuation_frame, flags, id, std::string_view(block).substr(at, max_frame_));
    }
    if (!headers_only && !source) {
        if (!co_await send_data(id, stream, response.body, true)) co_return;
    } else if (!headers_only) {
        std::uint64_t sent = 0;
        while (true) {
            std::optional<std::string> piece;
            bool failed = false;
            try { piece = co_await source->next(); }
            catch (...) { failed = true; }
            if (stream->reset || dead) co_return;
            if (piece) sent += piece->size();
            // The status is already out, so a reset is the only way to say that the body is incomplete.
            if (failed || (length && (sent > *length || (!piece && sent != *length)))) co_return reset(id, internal_error);
            if (!piece) break;
            if (!co_await send_data(id, stream, *piece, false)) co_return;
            co_await loop.sleep_for(std::chrono::milliseconds(0)); // let others run when nothing makes this wait
        }
        frame(data_frame, end_stream, id, {});
    }
    if (stream->reset || dead) co_return;
    ++completed_;
    if (stream->remote_closed) close_stream(id, false);
    else reset(id, no_error); // answered before the request ended: the rest is not wanted
}

Task<bool> H2::send_data(std::uint32_t id, std::shared_ptr<H2Stream> stream, std::string_view data, bool last) {
    for (std::size_t at = 0; at < data.size();) {
        if (stream->reset || dead) co_return false;
        const std::int64_t window = std::min(send_window_, stream->send_window);
        if (queued - written > 256 * 1024) { co_await progress.wait(); continue; } // the socket is slower than this loop
        if (window <= 0) {
            if (stream->stall_deadline == no_deadline) stream->stall_deadline = Clock::now() + timeouts_.write;
            co_await progress.wait();
            continue;
        }
        stream->stall_deadline = no_deadline;
        const std::size_t n = std::min({data.size() - at, max_frame_, max_frame, static_cast<std::size_t>(window)});
        frame(data_frame, last && at + n == data.size() ? end_stream : 0, id, data.substr(at, n));
        send_window_ -= static_cast<std::int64_t>(n);
        stream->send_window -= static_cast<std::int64_t>(n);
        at += n;
    }
    co_return !stream->reset && !dead;
}

void H2::tick() {
    const auto now = Clock::now();
    if (now >= block_deadline_) return error(protocol_error);
    std::vector<std::uint32_t> late;
    for (const auto &[id, stream] : streams_) {
        if ((now >= stream->body_deadline && !tasks.contains(id)) || now >= stream->stall_deadline || now >= stream->read_deadline) late.push_back(id);
        else if (now >= stream->tunnel_deadline) stream->tunnel_deadline = no_deadline, stream->timed = true, wake(*stream);
    }
    for (const auto id : late) reset(id, cancel);
    reap();
    if (draining && streams_.empty() && tasks.empty()) closing = true;
    else if (streams_.empty() && tasks.empty() && now >= idle_since_ + timeouts_.idle) error(no_error);
}

Deadline H2::next_deadline() const {
    const auto now = Clock::now();
    if (streams_.empty() && tasks.empty()) return std::min(idle_since_ + timeouts_.idle, block_deadline_);
    // Deadlines are set while the reader waits, so look at them often enough.
    return now + std::clamp(std::min({timeouts_.body, timeouts_.body_rate_window, timeouts_.write, timeouts_.header, timeouts_.ping.count() ? timeouts_.ping : timeouts_.body}) / 4, std::chrono::milliseconds(10), std::chrono::milliseconds(1000));
}

} // namespace ieum::itda::http::detail
