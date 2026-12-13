#pragma once
#include "http_internal.hpp"
#include <algorithm>
#include <stdexcept>

// The client: pieces shared with the TLS module.
namespace ieum::itda::http::detail {

struct Url {
    std::string host, authority, target;
    std::uint16_t port = 80;
    bool tls = false;
};
Url parse_url(const std::string &url); // http:// or https://; throws std::invalid_argument
void check_request(const std::string &method, const ClientOptions &options); // throws std::invalid_argument
std::string build_request(const std::string &method, const Url &url, const std::string &body, const ClientOptions &options, bool keep_alive);
Response parse_response_head(std::string_view text);
std::size_t content_length(const Response &response, std::size_t max_body); // no_length when absent
inline constexpr std::size_t no_length = static_cast<std::size_t>(-1);
[[noreturn]] void malformed(const char *why);

struct Connection {
    virtual ~Connection() = default;
    virtual Task<std::size_t> read_some(std::span<std::byte> buffer, Deadline deadline) = 0;
    virtual Task<> write_all(std::span<const std::byte> data, Deadline deadline) = 0;
    virtual void shutdown_send() noexcept {} // as TcpStream::shutdown_send; an HTTP/2 stream has none
    virtual int fd() const noexcept = 0;
    virtual void park() noexcept = 0;                  // as TcpStream::park
    virtual void resume(EventLoop &loop) noexcept = 0;
    virtual bool negotiated_http2() const noexcept { return false; } // by ALPN
};

// A connection to the server of url, with the TLS handshake done for https.
Task<std::unique_ptr<Connection>> open_connection(const Url &url, const ClientOptions &options, Deadline deadline);

// What the response said about the connection it came on.
struct Received {
    bool started = false;  // at least one byte of a response arrived
    bool reusable = false; // another request may follow
};

// Reads one response from a connected stream; the request was already sent.
template <class Stream> Task<Response> read_response(Stream &stream, bool head_request, Deadline deadline, Received *received = nullptr, std::size_t max_body = max_body_size) {
    std::string buffer;
    Response response;
    bool http11 = false;
    while (true) { // an interim 1xx response (other than 101) is skipped
        std::size_t end;
        while ((end = buffer.find("\r\n\r\n")) == std::string::npos) {
            if (buffer.size() > max_head_size) malformed("head too large");
            if (!co_await fill(stream, buffer, deadline)) throw std::runtime_error("itda: connection closed before the response head");
            if (received) received->started = true;
        }
        if (received) received->started = true;
        http11 = buffer.starts_with("HTTP/1.1 ");
        response = parse_response_head(std::string_view(buffer).substr(0, end + 4));
        buffer.erase(0, end + 4);
        if (response.status < 200 && response.status != 101) continue;
        break;
    }
    const bool staying = http11 && std::ranges::none_of(response.headers, [](const Header &h) { return iequals(h.name, "connection") && iequals(trim(h.value), "close"); });
    const auto reusable = [&](bool nothing_left) { if (received) received->reusable = staying && nothing_left; };
    if (head_request || response.status < 200 || response.status == 204 || response.status == 304) {
        reusable(response.status >= 200 && buffer.empty());
        co_return response;
    }
    const std::string encoding = response.header("transfer-encoding");
    if (!encoding.empty()) {
        if (!iequals(trim(encoding), "chunked")) throw std::runtime_error("itda: unsupported Transfer-Encoding: " + encoding);
        ChunkedDecoder decoder(max_body);
        ChunkedDecoder::Status status;
        while ((status = decoder.feed(buffer, response.body)) == ChunkedDecoder::Status::need_more)
            if (!co_await fill(stream, buffer, deadline)) malformed("truncated chunked body");
        if (status == ChunkedDecoder::Status::error && decoder.error() == 413) throw std::runtime_error("itda: response body is larger than max_response_body");
        if (status == ChunkedDecoder::Status::error) malformed("bad chunked body");
        reusable(buffer.empty());
        co_return response;
    }
    const std::size_t length = content_length(response, max_body);
    if (length != no_length) {
        while (buffer.size() < length)
            if (!co_await fill(stream, buffer, deadline)) malformed("truncated body");
        response.body = buffer.substr(0, length);
        reusable(buffer.size() == length);
    } else { // no length: the body ends when the server closes
        while (co_await fill(stream, buffer, deadline))
            if (buffer.size() > max_body) throw std::runtime_error("itda: response body is larger than max_response_body");
        response.body = std::move(buffer);
    }
    co_return response;
}

} // namespace ieum::itda::http::detail
