#include "client_internal.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <charconv>
#include <stdexcept>

namespace ieum::itda::http {

namespace detail {

namespace {
bool clean(std::string_view s) noexcept { return std::ranges::none_of(s, [](unsigned char c) { return c <= 0x20 || c >= 0x7f; }); }
bool value_ok(std::string_view s) noexcept { return std::ranges::none_of(s, [](unsigned char c) { return c == '\r' || c == '\n' || c == 0; }); }

} // namespace

Url parse_url(const std::string &url) {
    const bool tls = url.starts_with("https://");
    if (!tls && !url.starts_with("http://")) throw std::invalid_argument("itda: URL must start with http:// or https://");
    std::string rest = url.substr(tls ? 8 : 7);
    rest.erase(std::min(rest.find('#'), rest.size()));
    const auto slash = rest.find_first_of("/?");
    Url out;
    out.tls = tls;
    out.port = tls ? 443 : 80;
    out.authority = rest.substr(0, slash);
    out.target = slash == std::string::npos ? "/" : rest.substr(slash);
    if (out.target.front() == '?') out.target.insert(0, "/");
    // An IPv6 address is written in brackets, so that its colons are not taken for the port: [::1]:8080
    const bool bracketed = out.authority.starts_with('[');
    const auto close = bracketed ? out.authority.find(']') : std::string::npos;
    auto colon = out.authority.rfind(':');
    if (bracketed) {
        if (close == std::string::npos || (close + 1 != out.authority.size() && out.authority[close + 1] != ':')) throw std::invalid_argument("itda: bad URL: " + url);
        out.host = out.authority.substr(1, close - 1);
        colon = close + 1 == out.authority.size() ? std::string::npos : close + 1;
    } else out.host = out.authority.substr(0, colon);
    in6_addr address;
    const bool bad_host = bracketed ? ::inet_pton(AF_INET6, out.host.c_str(), &address) != 1 : out.host.find_first_of(":[]") != std::string::npos;
    if (colon != std::string::npos) {
        const std::string_view digits = std::string_view(out.authority).substr(colon + 1);
        unsigned port = 0;
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
        if (digits.empty() || error != std::errc{} || end != digits.data() + digits.size() || port == 0 || port > 65535) throw std::invalid_argument("itda: bad port in URL");
        out.port = static_cast<std::uint16_t>(port);
    }
    if (out.host.empty() || bad_host || !clean(out.authority) || !clean(out.target) || out.authority.find('@') != std::string::npos) throw std::invalid_argument("itda: bad URL: " + url);
    return out;
}

std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

[[noreturn]] void malformed(const char *why) { throw std::runtime_error(std::string("itda: malformed response: ") + why); }

// Parses "HTTP/1.x SSS reason" and the header lines of text (which ends with an empty line).
Response parse_response_head(std::string_view text) {
    Response response;
    bool first = true;
    while (!text.empty()) {
        const auto end = text.find("\r\n");
        if (end == std::string_view::npos) malformed("unterminated line");
        const std::string_view line = text.substr(0, end);
        text.remove_prefix(end + 2);
        if (line.empty()) break;
        if (first) {
            first = false;
            if (!line.starts_with("HTTP/1.") || line.size() < 12 || line[8] != ' ') malformed("bad status line");
            const auto [stop, error] = std::from_chars(line.data() + 9, line.data() + 12, response.status);
            if (error != std::errc{} || stop != line.data() + 12 || response.status < 100 || response.status > 599) malformed("bad status code");
            continue;
        }
        const auto colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0 || !clean(line.substr(0, colon))) malformed("bad header");
        response.headers.push_back({std::string(line.substr(0, colon)), std::string(trim(line.substr(colon + 1)))});
    }
    if (first) malformed("empty head");
    return response;
}

std::size_t content_length(const Response &response) {
    std::optional<std::size_t> found;
    for (const auto &h : response.headers) {
        if (!iequals(h.name, "content-length")) continue;
        std::size_t n = 0;
        const auto [end, error] = std::from_chars(h.value.data(), h.value.data() + h.value.size(), n);
        if (h.value.empty() || error != std::errc{} || end != h.value.data() + h.value.size() || (found && *found != n)) malformed("bad Content-Length");
        found = n;
    }
    if (found && *found > max_body_size) throw std::runtime_error("itda: response body is larger than max_body_size");
    return found.value_or(no_length);
}

void check_request(const std::string &method, const ClientOptions &options) {
    if (method.empty() || !clean(method) || method.find_first_of("()<>@,;:\\\"/[]?={}") != std::string::npos) throw std::invalid_argument("itda: bad method");
    for (const auto &h : options.headers) {
        if (h.name.empty() || !clean(h.name) || h.name.find(':') != std::string::npos || !value_ok(h.value)) throw std::invalid_argument("itda: bad header: " + h.name);
        for (const char *own : {"host", "content-length", "transfer-encoding", "connection"})
            if (iequals(h.name, own)) throw std::invalid_argument("itda: the client sets the " + h.name + " header itself");
    }
}

std::string build_request(const std::string &method, const Url &url, const std::string &body, const ClientOptions &options) {
    std::string out = method + " " + url.target + " HTTP/1.1\r\nHost: " + url.authority + "\r\nConnection: close\r\n";
    for (const auto &h : options.headers) out += h.name + ": " + h.value + "\r\n";
    if (!body.empty() || method == "POST" || method == "PUT" || method == "PATCH") out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    out += "\r\n" + body;
    return out;
}

} // namespace detail

namespace {
std::atomic<detail::HttpsFetch> g_https{nullptr};
} // namespace

void detail::set_https_fetch(HttpsFetch fetch) noexcept { g_https = fetch; }

Task<Response> fetch(std::string method, std::string url, std::string body, ClientOptions options) {
    const Deadline deadline = Clock::now() + options.timeout;
    const detail::Url target = detail::parse_url(url);
    detail::check_request(method, options);
    if (target.tls) {
        const auto https = g_https.load();
        if (!https) throw std::invalid_argument("itda: https needs the TLS module: link ieum::itda_tls and include ieum/itda/tls.hpp");
        co_return co_await https(std::move(method), std::move(url), std::move(body), std::move(options));
    }
    const std::string request = detail::build_request(method, target, body, options);
    TcpStream stream = co_await connect(target.host, target.port, deadline);
    co_await stream.write_all(std::as_bytes(std::span(request)), deadline);
    co_return co_await detail::read_response(stream, method == "HEAD", deadline);
}

} // namespace ieum::itda::http
