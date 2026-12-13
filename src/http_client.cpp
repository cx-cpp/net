#include "client_internal.hpp"
#include "http2_client_internal.hpp"
#include <thread>
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <charconv>
#include <map>
#include <mutex>
#include <stdexcept>
#include <sys/socket.h>

namespace ieum::itda::http {

namespace detail {

namespace {
// Looser than is_value: only what would break the request apart.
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
    if (out.host.empty() || bad_host || !visible(out.authority) || !visible(out.target) || out.authority.find('@') != std::string::npos) throw std::invalid_argument("itda: bad URL: " + url);
    return out;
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
        if (colon == std::string_view::npos || colon == 0 || !visible(line.substr(0, colon))) malformed("bad header");
        response.headers.push_back({std::string(line.substr(0, colon)), std::string(trim(line.substr(colon + 1)))});
    }
    if (first) malformed("empty head");
    return response;
}

std::size_t content_length(const Response &response, std::size_t max_body) {
    std::optional<std::size_t> found;
    for (const auto &h : response.headers) {
        if (!iequals(h.name, "content-length")) continue;
        std::size_t n = 0;
        const auto [end, error] = std::from_chars(h.value.data(), h.value.data() + h.value.size(), n);
        if (h.value.empty() || error != std::errc{} || end != h.value.data() + h.value.size() || (found && *found != n)) malformed("bad Content-Length");
        found = n;
    }
    if (found && *found > max_body) throw std::runtime_error("itda: response body is larger than max_response_body");
    return found.value_or(no_length);
}

void check_request(const std::string &method, const ClientOptions &options) {
    if (!is_token(method)) throw std::invalid_argument("itda: bad method");
    for (const auto &h : options.headers) {
        if (h.name.empty() || !visible(h.name) || h.name.find(':') != std::string::npos || !value_ok(h.value)) throw std::invalid_argument("itda: bad header: " + h.name);
        for (const char *own : {"host", "content-length", "transfer-encoding", "connection"})
            if (iequals(h.name, own)) throw std::invalid_argument("itda: the client sets the " + h.name + " header itself");
    }
}

std::string build_request(const std::string &method, const Url &url, const std::string &body, const ClientOptions &options, bool keep_alive) {
    std::string out = method + " " + url.target + " HTTP/1.1\r\nHost: " + url.authority + "\r\n";
    if (!keep_alive) out += "Connection: close\r\n";
    for (const auto &h : options.headers) out += h.name + ": " + h.value + "\r\n";
    if (!body.empty() || method == "POST" || method == "PUT" || method == "PATCH") out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    out += "\r\n" + body;
    return out;
}

} // namespace detail

namespace detail {

struct Pool {
    static constexpr std::size_t max_idle = 8; // per server
    static constexpr std::chrono::seconds keep{30};
    struct Idle { std::unique_ptr<Connection> connection; Clock::time_point since; };

    explicit Pool(ClientOptions options) : options(std::move(options)) {}
    const ClientOptions options;
    std::mutex mutex{};
    std::map<std::string, std::vector<Idle>> idle{};
    // HTTP/2 connections stay here while they are used. They are kept per thread, so no thread touches another's.
    std::map<std::pair<std::thread::id, std::string>, std::vector<std::shared_ptr<H2Client>>> shared{};

    std::shared_ptr<H2Client> take_shared(const std::string &key) {
        const std::lock_guard lock(mutex);
        auto &kept = shared[{std::this_thread::get_id(), key}];
        std::erase_if(kept, [](const auto &c) { return !c->alive(keep); });
        for (const auto &c : kept)
            if (c->usable(EventLoop::current())) return c;
        return nullptr;
    }
    void keep_shared(const std::string &key, std::shared_ptr<H2Client> client) {
        const std::lock_guard lock(mutex);
        auto &kept = shared[{std::this_thread::get_id(), key}];
        if (kept.size() < max_idle) kept.push_back(std::move(client));
    }

    // The newest kept connection to key that the server has not closed or written to.
    std::unique_ptr<Connection> take(const std::string &key) {
        const std::lock_guard lock(mutex);
        auto &kept = idle[key];
        while (!kept.empty()) {
            Idle last = std::move(kept.back());
            kept.pop_back();
            char byte;
            const bool quiet = ::recv(last.connection->fd(), &byte, 1, MSG_PEEK | MSG_DONTWAIT) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
            if (quiet && Clock::now() - last.since < keep) return std::move(last.connection);
        }
        return nullptr;
    }
    void put(const std::string &key, std::unique_ptr<Connection> connection) {
        const std::lock_guard lock(mutex);
        auto &kept = idle[key];
        if (kept.size() < max_idle) kept.push_back({std::move(connection), Clock::now()});
    }
};

} // namespace detail

namespace {
std::atomic<detail::HttpsOpen> g_https{nullptr};

struct PlainConnection : detail::Connection {
    TcpStream stream;
    explicit PlainConnection(TcpStream stream) noexcept : stream(std::move(stream)) {}
    Task<std::size_t> read_some(std::span<std::byte> buffer, Deadline deadline) override { return stream.read_some(buffer, deadline); }
    Task<> write_all(std::span<const std::byte> data, Deadline deadline) override { return stream.write_all(data, deadline); }
    void shutdown_send() noexcept override { stream.shutdown_send(); }
    int fd() const noexcept override { return stream.fd(); }
    void park() noexcept override { stream.park(); }
    void resume(EventLoop &loop) noexcept override { stream.resume(loop); }
};

} // namespace

Task<std::unique_ptr<detail::Connection>> detail::open_connection(const Url &url, const ClientOptions &options, Deadline deadline) {
    if (!url.tls) co_return std::make_unique<PlainConnection>(co_await connect(options.unix_socket.empty() ? url.host : "unix:" + options.unix_socket, url.port, deadline));
    const auto https = g_https.load();
    if (!https) throw std::invalid_argument("itda: https needs the TLS module: link ieum::itda_tls and include ieum/itda/tls.hpp");
    co_return co_await https(url.host, url.port, options, deadline);
}

namespace {

// One request and its response, on a kept connection when there is one.
Task<Response> send_one(std::string method, detail::Url target, const std::string &body, const ClientOptions &options, std::shared_ptr<detail::Pool> pool, Deadline deadline) {
    const std::string request = detail::build_request(method, target, body, options, pool != nullptr);
    std::string key = (target.tls ? "https://" : "http://") + target.host + ':' + std::to_string(target.port);
    if (!options.unix_socket.empty()) key += " unix:" + options.unix_socket;
    const bool repeatable = method == "GET" || method == "HEAD" || method == "PUT" || method == "DELETE" || method == "OPTIONS" || method == "TRACE";
    while (true) {
        std::shared_ptr<detail::H2Client> h2 = options.http2 && pool ? pool->take_shared(key) : nullptr;
        std::unique_ptr<detail::Connection> connection = pool && !h2 ? pool->take(key) : nullptr;
        const bool reused = h2 || connection;
        if (connection) connection->resume(EventLoop::current());
        else if (!h2) {
            connection = co_await detail::open_connection(target, options, deadline);
            if (options.http2 && (!target.tls || connection->negotiated_http2())) {
                h2 = std::make_shared<detail::H2Client>(std::move(connection));
                if (pool) pool->keep_shared(key, h2);
            }
        }
        if (h2) {
            bool repeat = false;
            try { co_return co_await h2->send(method, target, body, options, deadline, repeat); }
            catch (const std::exception &) {
                if (!reused || !repeat || Clock::now() >= deadline) throw;
            }
            continue;
        }
        detail::Received received;
        try {
            co_await connection->write_all(std::as_bytes(std::span(request)), deadline);
            Response response = co_await detail::read_response(*connection, method == "HEAD", deadline, &received, options.max_response_body);
            if (pool && received.reusable) {
                connection->park();
                pool->put(key, std::move(connection));
            }
            co_return response;
        } catch (const std::exception &) { // the server may close a kept connection just as it is used
            if (!reused || received.started || !repeatable || Clock::now() >= deadline) throw;
        }
    }
}

// The URL that a Location header of a response from base means; empty when it is not http or https.
std::string redirected(const detail::Url &base, const std::string &location) {
    if (location.starts_with("http://") || location.starts_with("https://")) return location;
    const std::string scheme = base.tls ? "https:" : "http:";
    if (location.starts_with("//")) return scheme + location;
    if (location.find(':') < location.find_first_of("/?#")) return {};
    const std::string origin = scheme + "//" + base.authority;
    const std::string path = base.target.substr(0, base.target.find('?'));
    if (location.starts_with('/')) return origin + location;
    if (location.starts_with('?')) return origin + path + location;
    return origin + path.substr(0, path.rfind('/') + 1) + location;
}

// Replaces a gzip or deflate body with its content; Content-Encoding and Content-Length then no longer describe it.
void unpack(const detail::Codec &codec, Response &response, std::size_t max_body) {
    const std::string encoding(detail::trim(response.header("content-encoding")));
    if (response.body.empty() || !(detail::iequals(encoding, "gzip") || detail::iequals(encoding, "x-gzip") || detail::iequals(encoding, "deflate"))) return;
    std::string plain;
    const auto result = codec.inflate_body(encoding, response.body, plain, max_body);
    if (result == detail::Inflated::too_large) throw std::runtime_error("itda: response body is larger than max_response_body");
    if (result != detail::Inflated::ok) detail::malformed("bad compressed body");
    response.body = std::move(plain);
    std::erase_if(response.headers, [](const Header &h) { return detail::iequals(h.name, "content-encoding") || detail::iequals(h.name, "content-length"); });
}

Task<Response> request_following(std::string method, std::string url, std::string body, ClientOptions options, std::shared_ptr<detail::Pool> pool) {
    const Deadline deadline = Clock::now() + options.timeout;
    detail::Url target = detail::parse_url(url);
    detail::check_request(method, options);
    // With the compression module, ask for a compressed body and unpack it; a caller who sets Accept-Encoding or Range gets it as sent.
    const detail::Codec *codec = detail::codec();
    if (std::ranges::any_of(options.headers, [](const Header &h) { return detail::iequals(h.name, "accept-encoding") || detail::iequals(h.name, "range"); })) codec = nullptr;
    if (codec) options.headers.push_back({"Accept-Encoding", "gzip, deflate"});
    const auto drop = [&options](std::initializer_list<const char *> names) {
        std::erase_if(options.headers, [&](const Header &h) { return std::ranges::any_of(names, [&](const char *n) { return detail::iequals(h.name, n); }); });
    };
    for (int hops = 0;; ++hops) {
        Response response = co_await send_one(method, target, body, options, pool, deadline);
        if (codec) unpack(*codec, response, options.max_response_body);
        const int status = response.status;
        if (hops >= options.max_redirects || (status != 301 && status != 302 && status != 303 && status != 307 && status != 308)) co_return response;
        const std::string next = redirected(target, response.header("location"));
        if (response.header("location").empty() || next.empty() || (target.tls && !next.starts_with("https://"))) co_return response;
        detail::Url to = detail::parse_url(next);
        if (to.tls != target.tls || to.host != target.host || to.port != target.port) {
            drop({"authorization", "cookie", "proxy-authorization"});
            options.certificate.clear();
            options.private_key.clear();
        }
        if ((status == 303 && method != "HEAD") || ((status == 301 || status == 302) && method == "POST")) {
            method = "GET";
            body.clear();
            drop({"content-type"});
        }
        target = std::move(to);
    }
}

} // namespace

void detail::set_https_open(HttpsOpen open) noexcept { g_https = open; }

Task<Response> fetch(std::string method, std::string url, std::string body, ClientOptions options) {
    return request_following(std::move(method), std::move(url), std::move(body), std::move(options), nullptr);
}

Client::Client(ClientOptions options) : pool_(std::make_shared<detail::Pool>(std::move(options))) {}

Client Client::with(std::string name, std::string value) const {
    Client copy = *this;
    std::erase_if(copy.headers_, [&](const Header &h) { return detail::iequals(h.name, name); });
    copy.headers_.push_back({std::move(name), std::move(value)});
    return copy;
}

Task<Response> Client::fetch(std::string method, std::string url, std::string body) const {
    ClientOptions options = pool_->options;
    for (const Header &added : headers_) {
        std::erase_if(options.headers, [&](const Header &h) { return detail::iequals(h.name, added.name); });
        options.headers.push_back(added);
    }
    return request_following(std::move(method), std::move(url), std::move(body), std::move(options), pool_);
}

} // namespace ieum::itda::http
