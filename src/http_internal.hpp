#pragma once
#include <algorithm>
#include "ieum/itda/http.hpp"
#include "stream_internal.hpp"
#include "text_internal.hpp"
#include <array>
#include <span>

// Pieces shared by the HTTP code; Stream needs read_some, write_all and close like TcpStream.
namespace ieum::itda::http::detail {

bool valid(const Response &r) noexcept;
std::string serialize(const Response &r, bool keep_alive, bool head_only, bool http10 = false);
std::string serialize_head(const Response &r, bool keep_alive, std::optional<std::uint64_t> length, bool chunked, std::size_t extra = 0, bool http10 = false); // extra: room for a body to append
std::string chunk_frame(std::string_view data);
Response file_under(const std::string &root, std::string_view encoded, const Request &request, const std::string &cache_control = {}); // a file below root, honouring Range and the validators, or 404
Head failed(int status);
const Handler *special_handler(const Handler &handler, Request &request); // the handler for this request if it takes http::Body or a WebSocket
inline constexpr int switching_protocols = 101; // what a WebSocket route answers to a probe
std::string upgrade_reply(const Head &head); // the 101 reply to a WebSocket handshake, empty when it is not a valid one
std::string websocket_accept(std::string_view key);

enum class Inflated { ok, too_large, bad };
// What the compression module provides; see <ieum/itda/compress.hpp>.
struct Codec {
    std::string (*deflate_message)(std::string_view data, int window_bits);                  // permessage-deflate, no context takeover
    Inflated (*inflate_message)(std::string_view data, std::string &out, std::size_t max);
    Inflated (*inflate_body)(std::string_view encoding, std::string_view data, std::string &out, std::size_t max); // gzip or deflate
    void (*compress_response)(Response &response, std::string_view accept_encoding, std::size_t min_size); // gzip, where it helps
};
void set_codec(const Codec *codec) noexcept;
const Codec *codec() noexcept; // null without the module
// A whole body this large is compressed on a background thread: it takes about a millisecond or more, and the loop serves others meanwhile.
inline constexpr std::size_t compress_aside_from = 64 * 1024;
inline bool compress_aside(const Response &response, std::string_view accept_encoding) {
    return !response.body_stream && response.body.size() >= compress_aside_from && accept_encoding.find("gzip") != std::string_view::npos;
}
Task<> compress_on_thread(const Codec &zip, Response &response, std::string accept_encoding, std::size_t min_size);
bool origin_allowed(const Request &request, const std::vector<std::string> *allowed);

inline constexpr std::size_t file_piece = 64 * 1024; // what a file is sent in, each within Timeouts::write

template <class Stream> Task<> send(Stream &stream, std::string_view text, std::chrono::milliseconds limit) { co_await stream.write_all(std::as_bytes(std::span(text)), Clock::now() + limit); }

template <class Stream> Task<bool> fill(Stream &stream, std::string &buffer, Deadline deadline) {
    std::array<char, 4096> chunk;
    const auto n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), deadline);
    buffer.append(chunk.data(), n);
    co_return n != 0;
}
// A plain connection needs no buffer while it waits, so an idle one costs less.
inline Task<bool> fill(TcpStream &stream, std::string &buffer, Deadline deadline) { return ieum::itda::detail::StreamAccess::append(stream, buffer, deadline); }

// The waiting a streamed body may still use up: received bytes earn it back at Limits::min_body_rate, up to Timeouts::body_rate_window.
struct BodyPace {
    std::size_t rate = 0;
    Clock::duration window{}, left{};

    Deadline deadline(Deadline now, std::chrono::milliseconds piece) const { return now + (rate ? std::min<Clock::duration>(piece, left) : Clock::duration(piece)); }
    void took(Clock::duration waited, std::size_t bytes) {
        const std::chrono::duration<double> earned(static_cast<double>(bytes) / static_cast<double>(rate ? rate : 1));
        if (rate) left = std::min(window, left - waited + std::chrono::duration_cast<Clock::duration>(earned));
    }
};

} // namespace ieum::itda::http::detail
