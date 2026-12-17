#pragma once
#include "body_internal.hpp"
#include "connection_internal.hpp"
#include "handler_internal.hpp"
#include "http2_internal.hpp"
#include "monitor_internal.hpp"
#include "sendfile_internal.hpp"
#include "worker_internal.hpp"
#include <unistd.h>
#include "websocket_internal.hpp"
#include <memory>
#include <system_error>
#include <type_traits>

// The HTTP/1.1 server side of a connection, shared by the plain and TLS servers.
namespace ieum::itda::http::detail {

// Returns false when the body could not be completed; the connection must then be closed.
template <class Stream> Task<bool> send_stream(Stream &stream, const Response &r, bool keep_alive, bool head_only, bool chunked, bool http10, std::chrono::milliseconds limit) {
    auto &source = *r.body_stream;
    const bool bodiless = r.status == 204 || r.status == 304;
    // A body of known length (a file) is at hand, so the head and the pieces share packets. Other streams send each part at once.
    stream.hold(!head_only && !bodiless && source.length.value_or(0) > 0);
    co_await send(stream, serialize_head(r, keep_alive, source.length, chunked, 0, http10), limit);
    if (head_only || bodiless) co_return true;
    if constexpr (std::is_same_v<Stream, TcpStream> || requires { stream.sends_files(); }) { // TLS only when the kernel encrypts
        bool direct = source.file >= 0 && *source.length >= file_piece; // a smaller one is cheaper to copy
        if constexpr (requires { stream.sends_files(); }) direct = direct && stream.sends_files();
        if (direct) {
            stream.hold(false); // the held head leaves with the start of the file
            for (std::uint64_t left = *source.length; left;) {
                const auto n = static_cast<std::size_t>(std::min<std::uint64_t>(left, file_piece));
                co_await ieum::itda::detail::warm_file(source.file, ::lseek(source.file, 0, SEEK_CUR), n);
                bool whole;
                if constexpr (std::is_same_v<Stream, TcpStream>) whole = co_await send_file(stream, source.file, n, Clock::now() + limit);
                else whole = co_await stream.send_file(source.file, n, Clock::now() + limit);
                if (!whole) co_return false; // it shrank
                left -= n;
                co_await sleep_for(std::chrono::milliseconds(0)); // let other connections run when writes never block
            }
            co_return true;
        }
    }
    std::uint64_t sent = 0;
    while (true) {
        std::optional<std::string> piece;
        try { piece = co_await source.next(); }
        catch (...) { co_return false; } // the status is already out, so closing is the only way to report it
        if (!piece) break;
        if (piece->empty()) continue; // an empty chunk would end a chunked body
        sent += piece->size();
        if (source.length && sent > *source.length) co_return false;
        stream.hold(source.length && sent < *source.length);
        if (chunked) co_await send(stream, chunk_frame(*piece), limit);
        else co_await send(stream, *piece, limit);
        co_await sleep_for(std::chrono::milliseconds(0)); // let other connections run when writes never block
    }
    stream.hold(false); // a file that shrank leaves it set
    if (chunked) co_await send(stream, "0\r\n\r\n", limit);
    co_return !source.length || sent == *source.length;
}

// Answers a request whose handler ran out of time, and closes the connection.
template <class Stream> Task<> answer_late(Stream &stream, Response late, bool head_only, std::chrono::milliseconds limit) {
    try { co_await send(stream, serialize(late, false, head_only), limit); } catch (const std::system_error &) {}
    stream.close();
}

// Answers a WebSocket handshake and runs the connection until it ends; false when it is not a valid handshake, which then gets a normal answer.
template <class Stream> Task<bool> upgrade(Stream &stream, const Handler &handler, const WebSocketHandler &socket, Head &head, std::string &buffer, std::size_t head_size, Timeouts limits, Limits sizes, Live &live, Report &report) {
    std::string reply = upgrade_reply(head);
    if (reply.empty()) co_return false;
    if (!origin_allowed(head.request, socket.origins.get())) { report.status(403); co_await send(stream, serialize({.status = 403}, false, false), limits.write); co_return true; }
    if (handler.target<Router>()) { // its middleware may refuse the handshake, so it runs before the 101
        Request asked = head.request;
        asked.probe = &head.request;
        RunHandler run(handler, std::move(asked), limits.handler, nullptr, true);
        auto outcome = co_await run;
        if (!outcome) {
            const auto late = [&](Response r) { report.status(r.status); return answer_late(stream, std::move(r), false, limits.write); };
            const auto describe = [&] { return head.request.method + " " + head.request.path(); };
            co_await run.give_up(late, describe);
            co_return true;
        }
        if (outcome->response.status != switching_protocols) {
            log_failure(head.request.method + " " + head.request.path(), outcome->reason);
            report.status(outcome->response.status);
            co_await send(stream, serialize(outcome->response, false, false), limits.write);
            stream.close();
            co_return true;
        }
        for (const auto &h : outcome->response.headers) reply.insert(reply.size() - 2, h.name + ": " + h.value + "\r\n"); // a cookie, for one
    }
    const std::shared_ptr<WsState> state(new WsState{EventLoop::current(), stream.fd(), sizes.max_message_size, sizes.max_send_queue});
    for (const auto &h : negotiate(head.request, socket.protocols.get(), *state))
        reply.insert(reply.size() - 2, (h.name == "sec-websocket-protocol" ? "Sec-WebSocket-Protocol: " : "Sec-WebSocket-Extensions: ") + h.value + "\r\n");
    co_await send(stream, reply, limits.write);
    report.status(switching_protocols);
    report.finish(); // the handshake, not the life of the connection
    buffer.erase(0, head_size);
    head.request.upgrade = state;
    Task<Response> work = socket(std::move(head.request)); // the route itself: the middleware has run
    struct Registered { Live &live; ~Registered() { live.ws = nullptr; } } registered{live};
    live.ws = state.get();
    if (live.shared.draining) live.drain();
    co_await ws_session(stream, state, std::move(buffer), limits, std::move(work)); // ws_session owns the handler until it ends
    co_return true;
}

// The rest of read_body(), for a body that has not fully arrived; status is the decoder's last answer for a chunked one.
template <class Stream> Task<bool> receive_body(Stream &stream, Head &head, std::string &buffer, std::size_t &used, Timeouts limits, ChunkedDecoder decoder, ChunkedDecoder::Status status) {
    const auto deadline = Clock::now() + limits.body;
    if (head.chunked) {
        while (status == ChunkedDecoder::Status::need_more) {
            if (!co_await fill(stream, buffer, deadline)) co_return false;
            status = decoder.feed(buffer, head.request.body);
        }
        if (status == ChunkedDecoder::Status::error) { head.error = decoder.error(); co_await send(stream, serialize({.status = head.error}, false, false), limits.write); co_return false; }
        co_return true;
    }
    while (buffer.size() - used < head.content_length)
        if (!co_await fill(stream, buffer, deadline)) co_return false;
    head.request.body = buffer.substr(used, head.content_length);
    used += head.content_length;
    co_return true;
}

// Reads a body that the handler gets whole; it starts at buffer[used] (0 for a chunked one), and used moves past it. False when the connection must close.
// Not a coroutine when the body is in buffer already, as a small one usually is, so that costs no extra frame.
template <class Stream> Task<bool> read_body(Stream &stream, Head &head, std::string &buffer, std::size_t &used, Timeouts limits, std::size_t max_body) {
    ChunkedDecoder decoder(max_body);
    auto status = ChunkedDecoder::Status::need_more;
    if (head.chunked) {
        status = decoder.feed(buffer, head.request.body);
        if (status == ChunkedDecoder::Status::done) return Task<bool>::ready(true);
    } else if (buffer.size() - used >= head.content_length) {
        head.request.body = buffer.substr(used, head.content_length);
        used += head.content_length;
        return Task<bool>::ready(true);
    }
    return receive_body(stream, head, buffer, used, limits, decoder, status);
}

template <class Stream> Task<bool> send_whole(Stream &stream, std::string text, std::chrono::milliseconds limit) {
    co_await stream.write_all(std::as_bytes(std::span(text)), Clock::now() + limit); // as send() does, without its frame
    co_return true;
}

// Writes the response; false when the connection must close because a streamed body could not be completed. Not a coroutine, so a whole body costs no extra frame.
template <class Stream> Task<bool> write_response(Stream &stream, const Response &response, bool &keep_alive, bool head_only, bool http11, std::chrono::milliseconds limit) {
    if (!response.body_stream) return send_whole(stream, serialize(response, keep_alive, head_only, !http11), limit);
    const bool chunked = !response.body_stream->length && http11 && response.status != 204 && response.status != 304;
    if (!response.body_stream->length && !http11) keep_alive = false; // the close ends the body
    return send_stream(stream, response, keep_alive, head_only, chunked, !http11, limit);
}

template <class Stream> Task<> exchange(Stream &stream, const Handler &handler, Timeouts limits, Limits sizes, Live &live) {
    bool first = true; // an HTTP/2 preface can only open a connection
    std::string buffer; // may already hold the next pipelined request
    const std::string client = client_name(stream);
    while (true) {
        if (buffer.empty()) {
            if (live.shared.draining) co_return;
            live.idle = true;
            if (!co_await fill(stream, buffer, Clock::now() + limits.idle)) co_return;
        }
        live.idle = false;
        const auto header_deadline = Clock::now() + limits.header;
        std::size_t end;
        while ((end = buffer.find("\r\n\r\n")) == std::string::npos && buffer.size() <= max_head_size)
            if (!co_await fill(stream, buffer, header_deadline)) co_return;
        if (std::exchange(first, false) && sizes.http2 && buffer.starts_with("PRI * HTTP/2.0\r\n\r\n")) {
            co_await h2_session(stream, handler, limits, sizes, std::move(buffer), live);
            co_return;
        }
        // The size of a Content-Length body is checked after routing, which decides the limit.
        Head head = end == std::string::npos || end + 4 > max_head_size ? failed(431) : parse_head(std::string_view(buffer).substr(0, end + 4), static_cast<std::size_t>(-1));
        head.request.client_name = client;
        head.request.remote_address = live.address;
        Report report(live.shared.monitor, live.address, 1);
        report.request(head.request.method, head.request.path_view());
        const Handler *special = head.error ? nullptr : special_handler(handler, head.request);
        const bool streaming = special && special->target<StreamingHandler>();
        if (!head.error && !streaming && head.content_length > sizes.max_body) head.error = 413;
        if (head.error) { report.status(head.error); co_await send(stream, serialize({.status = head.error}, false, false), limits.write); co_return; }
        if (const auto *socket = special ? special->target<WebSocketHandler>() : nullptr)
            if (co_await upgrade(stream, handler, *socket, head, buffer, end + 4, limits, sizes, live, report)) co_return;
        // The head stays at the front of buffer for the logs; where the body needs it gone, the request line is kept.
        std::size_t used = end + 4; // bytes of buffer this request takes
        std::string request_line;
        if (head.chunked && !streaming) {
            request_line = buffer.substr(0, buffer.find('\r'));
            buffer.erase(0, used);
            used = 0;
        }
        const auto expect = head.request.header_view("expect");
        const bool wants_continue = head.request.minor_version == 1 && expect && iequals(*expect, "100-continue");
        std::shared_ptr<Incoming> incoming; // the body of a streaming handler, which reads it itself
        if (streaming) {
            request_line = buffer.substr(0, buffer.find('\r'));
            buffer.erase(0, used);
            used = 0;
            incoming = std::make_shared<Incoming>(Incoming{buffer, limits, head.chunked, wants_continue, head.content_length, ChunkedDecoder(sizes.max_streamed_body)});
            incoming->pace = {sizes.min_body_rate, limits.body_rate_window, limits.body_rate_window};
            if (head.content_length > sizes.max_streamed_body) {
                report.status(413);
                co_await send(stream, serialize({.status = 413}, false, false), limits.write);
                co_await drain(stream, *incoming);
                co_return;
            }
            head.request.body_source = std::make_shared<BodyStream>();
            head.request.body_source->next = [&stream, incoming] { return read_piece(stream, incoming); };
        } else {
            if (wants_continue && (head.chunked ? buffer.empty() : buffer.size() - used < head.content_length)) co_await send(stream, "HTTP/1.1 100 Continue\r\n\r\n", limits.write);
            if ((head.chunked || head.content_length) && !co_await read_body(stream, head, buffer, used, limits, sizes.max_body)) { report.status(head.error); co_return; } // 0 when the client left
        }

        const bool head_only = head.request.method == "HEAD"; // the handler may move the request away
        const bool http11 = head.request.minor_version == 1;
        const Codec *const zip = sizes.min_compress_size && http11 ? codec() : nullptr; // HTTP/1.0 has no chunked encoding
        const std::string accepted = zip ? head.request.header("accept-encoding") : std::string();
        RunHandler run(handler, std::move(head.request), streaming ? std::chrono::milliseconds(0) : limits.handler);
        auto outcome = co_await run;
        const auto describe = [&] { // the method and path of the request line
            const std::string_view line = request_line.empty() ? std::string_view(buffer) : std::string_view(request_line);
            return std::string(line.substr(0, line.find_first_of(" ?", line.find(' ') + 1)));
        };
        if (!outcome) {
            const auto late = [&](Response r) { report.status(r.status); return answer_late(stream, std::move(r), head_only, limits.write); };
            co_await run.give_up(late, describe);
            co_return;
        }
        Response &response = outcome->response;
        if (outcome->failed) head.keep_alive = false;
        const std::string failed_request = outcome->reason.empty() ? std::string() : describe(); // before buffer lets go of the head
        buffer.erase(0, used);
        if (incoming) {
            incoming->closed = true; // a Body that outlives the handler must not read from the connection
            co_await ReadFinished{*incoming};
            if (incoming->error) {
                if (!incoming->status) co_return; // the client left or stalled: close, as for a body received whole
                if (outcome->handler_status < 400) response = {.status = incoming->status};
            }
            if (!incoming->done) head.keep_alive = false; // the rest of the body must not be read as the next request
        }
        if (response.status == 500) log_failure(failed_request, outcome->reason);
        if (zip && compress_aside(response, accepted)) co_await compress_on_thread(*zip, response, accepted, sizes.min_compress_size);
        else if (zip) zip->compress_response(response, accepted, sizes.min_compress_size);
        if (live.shared.draining) head.keep_alive = false;
        report.status(response.status);
        if (!co_await write_response(stream, response, head.keep_alive, head_only, http11, limits.write)) co_return;
        report.finish();
        if (incoming && !incoming->done) co_await drain(stream, *incoming);
        if (!head.keep_alive) co_return;
    }
}

} // namespace ieum::itda::http::detail
