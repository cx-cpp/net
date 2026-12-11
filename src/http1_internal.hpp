#pragma once
#include "body_internal.hpp"
#include "http2_internal.hpp"
#include "websocket_internal.hpp"
#include <cstdio>
#include <memory>
#include <system_error>

// The HTTP/1.1 server side of a connection, shared by the plain and TLS servers.
namespace ieum::itda::http::detail {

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
                co_await Joined{work}; // the connection keeps counting toward max_connections until then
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

} // namespace ieum::itda::http::detail
