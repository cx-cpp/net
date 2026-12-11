#pragma once
#include "ieum/itda/http.hpp"
#include "text_internal.hpp"
#include <array>
#include <span>

// Pieces shared by the HTTP code; Stream needs read_some, write_all and close like TcpStream.
namespace ieum::itda::http::detail {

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

inline constexpr std::size_t file_piece = 64 * 1024; // what a file is sent in, each within Timeouts::write

template <class Stream> Task<> send(Stream &stream, std::string_view text, std::chrono::milliseconds limit) { co_await stream.write_all(std::as_bytes(std::span(text)), Clock::now() + limit); }

template <class Stream> Task<bool> fill(Stream &stream, std::string &buffer, Deadline deadline) {
    std::array<char, 4096> chunk;
    const auto n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), deadline);
    buffer.append(chunk.data(), n);
    co_return n != 0;
}

} // namespace ieum::itda::http::detail
