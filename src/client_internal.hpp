#pragma once
#include "http_internal.hpp"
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
std::string build_request(const std::string &method, const Url &url, const std::string &body, const ClientOptions &options);
Response parse_response_head(std::string_view text);
std::size_t content_length(const Response &response); // no_length when absent
inline constexpr std::size_t no_length = static_cast<std::size_t>(-1);
[[noreturn]] void malformed(const char *why);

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

} // namespace ieum::itda::http::detail
