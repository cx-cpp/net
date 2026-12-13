#pragma once
#include "http_internal.hpp"
#include <algorithm>
#include <exception>
#include <memory>
#include <stdexcept>
#include <system_error>

// A request body that a handler taking http::Body reads itself, over HTTP/1.1.
namespace ieum::itda::http::detail {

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
    BodyPace pace{};
};

[[noreturn]] inline void cut_short() { throw std::system_error(std::make_error_code(std::errc::connection_reset), "itda: the request body was cut short"); }

// Returns as soon as there is something, within Timeouts::body.
template <class Stream> Task<std::optional<std::string>> receive_piece(Stream &stream, Incoming &in) {
    const auto start = Clock::now();
    const auto deadline = in.pace.deadline(start, in.limits.body);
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
            if (!piece.empty()) {
                in.pace.took(Clock::now() - start, piece.size());
                co_return std::move(piece);
            }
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
    in.pace.took(Clock::now() - start, piece.size());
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

} // namespace ieum::itda::http::detail
