#include "accept_internal.hpp"
#include "http1_internal.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <atomic>
#include <csignal>
#include <memory>
#include <mutex>
#include <span>
#include <sys/resource.h>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

namespace ieum::itda::http {

namespace {

char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }
bool iequals(std::string_view a, std::string_view b) noexcept { return std::ranges::equal(a, b, {}, lower, lower); }
bool is_alnum(char c) noexcept { return (c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'z'); }
bool is_token(std::string_view s) noexcept { return !s.empty() && std::ranges::all_of(s, [](char c) { return is_alnum(c) || std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos; }); }
bool is_value(std::string_view s) noexcept { return std::ranges::all_of(s, [](unsigned char c) { return c == '\t' || (c >= 0x20 && c != 0x7f); }); }
bool is_target(std::string_view s) noexcept { return !s.empty() && std::ranges::all_of(s, [](unsigned char c) { return c > 0x20 && c < 0x7f; }); }

std::string_view trim(std::string_view s) noexcept {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// True if a comma-separated header value contains the token.
bool has_token(std::string_view list, std::string_view token) noexcept {
    while (true) {
        const auto comma = list.find(',');
        if (iequals(trim(list.substr(0, comma)), token)) return true;
        if (comma == std::string_view::npos) return false;
        list.remove_prefix(comma + 1);
    }
}

Head failed(int status) { Head head; head.error = status; return head; }

std::string_view reason(int status) noexcept {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 413: return "Content Too Large";
    case 426: return "Upgrade Required";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    case 501: return "Not Implemented";
    case 505: return "HTTP Version Not Supported";
    default: return "Unknown";
    }
}

// Rejects values that would allow response splitting or conflicting framing.
bool valid(const Response &r) noexcept {
    return r.status >= 200 && r.status <= 599 && std::ranges::all_of(r.headers, [](const Header &h) {
        return is_token(h.name) && is_value(h.value) && !iequals(h.name, "content-length") && !iequals(h.name, "transfer-encoding") && !iequals(h.name, "connection");
    });
}

std::string serialize_head(const Response &r, bool keep_alive, std::optional<std::uint64_t> length, bool chunked) {
    std::string out = "HTTP/1.1 " + std::to_string(r.status) + ' ';
    out.append(reason(r.status)).append("\r\n");
    for (const auto &h : r.headers) out.append(h.name).append(": ").append(h.value).append("\r\n");
    const bool bodiless = r.status == 204 || r.status == 304;
    if (!bodiless && length) out += "Content-Length: " + std::to_string(*length) + "\r\n";
    if (!bodiless && chunked) out += "Transfer-Encoding: chunked\r\n";
    out += keep_alive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
    return out;
}

std::string serialize(const Response &r, bool keep_alive, bool head_only) {
    std::string out = serialize_head(r, keep_alive, r.body.size(), false);
    if (r.status != 204 && r.status != 304 && !head_only) out += r.body;
    return out;
}

// Timeouts and peer resets just end the connection without logging.
Task<> plain_session(TcpStream stream, std::shared_ptr<detail::Shared> shared) {
    struct Active { detail::Shared &s; ~Active() { --s.active; } } active{*shared}; // the caller already counted this connection
    try { co_await detail::exchange(stream, shared->handler, shared->timeouts, shared->limits); } catch (const std::system_error &) {}
}

} // namespace

namespace detail {
bool iequals(std::string_view a, std::string_view b) noexcept { return http::iequals(a, b); }
bool is_token(std::string_view s) noexcept { return http::is_token(s); }
bool is_value(std::string_view s) noexcept { return http::is_value(s); }
bool is_target(std::string_view s) noexcept { return http::is_target(s); }
bool valid(const Response &r) noexcept { return http::valid(r); }
std::string serialize(const Response &r, bool keep_alive, bool head_only) { return http::serialize(r, keep_alive, head_only); }
std::string serialize_head(const Response &r, bool keep_alive, std::optional<std::uint64_t> length, bool chunked) { return http::serialize_head(r, keep_alive, length, chunked); }
std::string chunk_frame(std::string_view data) {
    char size[20];
    const auto end = std::to_chars(size, size + sizeof size, data.size(), 16).ptr;
    std::string out(size, end);
    out.append("\r\n").append(data).append("\r\n");
    return out;
}
Head failed(int status) { return http::failed(status); }
const Handler *special_handler(const Handler &handler, const Request &request) {
    if (handler.target<StreamingHandler>() || handler.target<WebSocketHandler>()) return &handler;
    const Router *router = handler.target<Router>();
    return router ? router->special_handler(request) : nullptr;
}
bool origin_allowed(const Request &request, const std::vector<std::string> *allowed) {
    const auto origin = request.header_view("origin");
    if (!origin) return true;
    const auto scheme = origin->find("://");
    const auto host = request.header_view("host");
    if (scheme != std::string_view::npos && host && iequals(origin->substr(scheme + 3), *host)) return true;
    return allowed && std::ranges::any_of(*allowed, [&](const std::string &a) { return a == "*" || iequals(a, *origin); });
}
std::string upgrade_reply(const Head &head) {
    const Request &r = head.request;
    if (r.method != "GET" || r.minor_version != 1 || head.chunked || head.content_length) return {};
    bool upgrade = false, connection = false;
    for (const auto &h : r.headers) {
        upgrade = upgrade || (iequals(h.name, "upgrade") && has_token(h.value, "websocket"));
        connection = connection || (iequals(h.name, "connection") && has_token(h.value, "upgrade"));
    }
    const auto key = r.header_view("sec-websocket-key");
    const auto version = r.header_view("sec-websocket-version");
    // The key is 16 bytes in base64.
    if (!upgrade || !connection || !version || *version != "13" || !key || key->size() != 24 || !key->ends_with("==") ||
        !std::ranges::all_of(key->substr(0, 22), [](char c) { return is_alnum(c) || c == '+' || c == '/'; })) return {};
    return "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + websocket_accept(*key) + "\r\n\r\n";
}
namespace {
Task<Response> holding(Task<Response> work, std::unique_ptr<Body>) { co_return co_await std::move(work); }
} // namespace
Task<Response> StreamingHandler::operator()(Request &&request) const {
    auto source = std::move(request.body_source);
    if (!source) {
        source = std::make_shared<BodyStream>();
        source->next = [rest = std::make_shared<std::string>(request.body)] {
            std::optional<std::string> piece;
            if (!rest->empty()) piece = std::exchange(*rest, {});
            return Task<std::optional<std::string>>::ready(std::move(piece));
        };
    }
    // Not a coroutine up to here: call() must take the request now, while the caller still has it.
    auto body = std::make_unique<Body>(std::move(source));
    Task<Response> work = call(std::move(request), std::move(*body));
    return holding(std::move(work), std::move(body));
}
bool out_of_resources(const std::error_code &e) noexcept { return e == std::errc::too_many_files_open || e == std::errc::too_many_files_open_in_system || e == std::errc::no_buffer_space || e == std::errc::not_enough_memory; }
std::size_t default_max_connections() noexcept {
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) return 100'000;
    return limit.rlim_cur > 64 ? limit.rlim_cur - 32 : 32; // keep a reserve for the listener, files and the loop
}
} // namespace detail

Json Request::json() const {
    try { return Json::parse(body); }
    catch (const std::invalid_argument &e) { throw BadRequest(e.what()); }
}

namespace {
std::int64_t whole_number(std::string_view name, const std::string &text) {
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size()) throw BadRequest("itda: '" + std::string(name) + "' is not a whole number");
    return value;
}
} // namespace

std::int64_t Request::param_int(std::string_view name) const { return whole_number(name, param(name)); }
std::int64_t Request::query_int(std::string_view name, std::int64_t fallback) const { return has_query(name) ? whole_number(name, query(name)) : fallback; }

std::optional<std::string_view> Request::header_view(std::string_view name) const noexcept {
    for (const auto &h : headers) if (iequals(h.name, name)) return h.value;
    return std::nullopt;
}

std::string Request::header(std::string_view name, std::string fallback) const {
    const auto found = header_view(name);
    return found ? std::string(*found) : std::move(fallback);
}
bool Request::has_header(std::string_view name) const noexcept { return header_view(name).has_value(); }

std::string Request::param(std::string_view name, std::string fallback) const {
    for (const auto &p : params) if (p.name == name) return p.value;
    return fallback;
}
bool Request::has_param(std::string_view name) const noexcept {
    return std::ranges::any_of(params, [&](const Header &p) { return p.name == name; });
}

std::string Response::header(std::string_view name, std::string fallback) const {
    for (const auto &h : headers) if (iequals(h.name, name)) return h.value;
    return fallback;
}

namespace {
int hex_value(char c) noexcept { return c >= '0' && c <= '9' ? c - '0' : lower(c) >= 'a' && lower(c) <= 'f' ? lower(c) - 'a' + 10 : -1; }

// Finds name in the query string; the decoded value goes to *value when it is not null.
bool find_query(std::string_view target, std::string_view name, std::string *value) {
    const auto mark = target.find('?');
    if (mark == std::string_view::npos) return false;
    for (std::string_view rest = target.substr(mark + 1); !rest.empty();) {
        const auto amp = rest.find('&');
        const std::string_view pair = rest.substr(0, amp);
        rest = amp == std::string_view::npos ? std::string_view{} : rest.substr(amp + 1);
        const auto eq = pair.find('=');
        if (url_decode(pair.substr(0, eq), true) != name) continue;
        if (value) *value = eq == std::string_view::npos ? std::string() : url_decode(pair.substr(eq + 1), true);
        return true;
    }
    return false;
}
} // namespace

std::string url_decode(std::string_view text, bool plus_as_space) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && hex_value(text[i + 1]) >= 0 && hex_value(text[i + 2]) >= 0) {
            out += static_cast<char>(hex_value(text[i + 1]) * 16 + hex_value(text[i + 2]));
            i += 2;
        } else out += plus_as_space && text[i] == '+' ? ' ' : text[i];
    }
    return out;
}

std::string Request::query(std::string_view name, std::string fallback) const {
    std::string value;
    return find_query(target, name, &value) ? value : fallback;
}
bool Request::has_query(std::string_view name) const { return find_query(target, name, nullptr); }

namespace {
std::vector<std::string_view> split_path(std::string_view path) {
    std::vector<std::string_view> parts;
    for (std::size_t at = 0;;) {
        const auto slash = path.find('/', at);
        parts.push_back(path.substr(at, slash == std::string_view::npos ? slash : slash - at));
        if (slash == std::string_view::npos) return parts;
        at = slash + 1;
    }
}

bool match(const std::vector<std::string> &pattern, const std::vector<std::string_view> &parts, std::vector<Header> &params) {
    if (pattern.size() != parts.size()) return false;
    params.clear();
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i].starts_with(':')) {
            if (parts[i].empty()) return false;
            params.push_back({pattern[i].substr(1), std::string(parts[i])});
        } else if (pattern[i] != parts[i]) return false;
    }
    return true;
}
} // namespace

Router &Router::add(std::string method, std::string pattern, Handler handler) {
    if (pattern.empty() || pattern.front() != '/') throw std::invalid_argument("route pattern must start with '/'");
    std::vector<std::string> segments;
    for (const auto part : split_path(pattern)) segments.emplace_back(part);
    const bool dynamic = std::ranges::any_of(segments, [](const std::string &s) { return s.starts_with(':'); });
    const Router *nested = handler.target<Router>();
    special_ = special_ || handler.target<detail::StreamingHandler>() || handler.target<detail::WebSocketHandler>() || (nested && nested->special_);
    routes_.push_back({std::move(method), std::move(pattern), std::move(segments), dynamic, std::move(handler)});
    return *this;
}

Router &Router::files(std::string prefix, const std::string &directory) {
    if (prefix.empty() || prefix.front() != '/') throw std::invalid_argument("file prefix must start with '/'");
    if (prefix.back() != '/') prefix += '/';
    std::error_code error;
    const auto root = std::filesystem::canonical(directory, error);
    if (error || !std::filesystem::is_directory(root)) throw std::invalid_argument("not a directory: " + directory);
    mounts_.push_back({std::move(prefix), root.string()});
    return *this;
}

// The first route for the path and method; when only other methods match the path, they are listed in *allowed.
const Router::Route *Router::find(const Request &request, std::vector<Header> &params, std::string *allowed) const {
    const std::string_view path = request.path_view();
    std::vector<std::string_view> parts; // split once, and only when a pattern has parameters
    bool split = false;
    for (const auto &route : routes_) {
        if (route.dynamic) {
            if (!split) { parts = split_path(path); split = true; }
            if (!match(route.segments, parts, params)) continue;
        } else if (route.pattern != path) continue;
        if (route.method == request.method || (route.method == "GET" && request.method == "HEAD")) return &route;
        if (allowed && allowed->find(route.method) == std::string::npos) *allowed += (allowed->empty() ? "" : ", ") + route.method;
    }
    return nullptr;
}

const Handler *Router::special_handler(const Request &request) const {
    if (!special_) return nullptr;
    std::vector<Header> params;
    const Route *route = find(request, params, nullptr);
    return route ? detail::special_handler(route->handler, request) : nullptr;
}

Task<Response> Router::operator()(Request &&request) const {
    std::vector<Header> params;
    std::string allowed;
    if (const Route *route = find(request, params, &allowed)) {
        if (route->dynamic) request.params = std::move(params);
        return route->handler(std::move(request));
    }
    const std::string_view path = request.path_view();
    if (allowed.empty() && (request.method == "GET" || request.method == "HEAD"))
        for (const auto &mount : mounts_)
            if (path.starts_with(mount.prefix)) return Task<Response>::ready(detail::file_under(mount.root, path.substr(mount.prefix.size())));
    if (!allowed.empty()) return Task<Response>::ready(Response{.status = 405, .headers = {{"Allow", std::move(allowed)}}, .body = "method not allowed\n"});
    return Task<Response>::ready(Response{.status = 404, .body = "not found\n"});
}

Head parse_head(std::string_view text, std::size_t max_length) {
    if (!text.ends_with("\r\n\r\n")) return failed(400);
    text.remove_suffix(2);
    auto next_line = [&text] {
        const auto end = text.find("\r\n");
        const auto line = text.substr(0, end);
        text.remove_prefix(end + 2);
        return line;
    };

    Head head;
    const auto line = next_line();
    const auto first = line.find(' ');
    const auto last = line.rfind(' ');
    if (first == std::string_view::npos || first == last) return failed(400);
    const auto method = line.substr(0, first), target = line.substr(first + 1, last - first - 1), version = line.substr(last + 1);
    if (!is_token(method) || !is_target(target)) return failed(400);
    if (version != "HTTP/1.1" && version != "HTTP/1.0") return failed(version.starts_with("HTTP/") ? 505 : 400);
    head.request.method = method;
    head.request.target = target;
    head.request.minor_version = version.back() - '0';

    bool has_length = false, has_encoding = false, close = false, keep = false;
    int hosts = 0;
    while (!text.empty()) {
        const auto field = next_line();
        const auto colon = field.find(':');
        if (colon == std::string_view::npos) return failed(400);
        const auto name = field.substr(0, colon), value = trim(field.substr(colon + 1));
        if (!is_token(name) || !is_value(value)) return failed(400);
        if (iequals(name, "transfer-encoding")) {
            if (has_encoding) return failed(400);
            has_encoding = true;
            if (!iequals(value, "chunked")) return failed(501); // only the chunked coding is understood
            head.chunked = true;
        }
        if (iequals(name, "content-length")) {
            const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), head.content_length);
            if (has_length || value.empty() || ptr != value.data() + value.size()) return failed(400);
            if (ec != std::errc{} || head.content_length > max_length) return failed(413);
            has_length = true;
        }
        if (iequals(name, "host")) ++hosts;
        if (iequals(name, "connection")) { close |= has_token(value, "close"); keep |= has_token(value, "keep-alive"); }
        head.request.headers.push_back({std::string(name), std::string(value)});
    }
    if (hosts > 1 || (head.request.minor_version == 1 && hosts == 0)) return failed(400);
    if (head.chunked && (has_length || head.request.minor_version == 0)) return failed(400); // ambiguous framing
    head.keep_alive = !close && (head.request.minor_version == 1 || keep);
    return head;
}

ChunkedDecoder::Status ChunkedDecoder::feed(std::string &buffer, std::string &body) {
    constexpr std::size_t max_size_line = 1024;
    while (true) {
        switch (state_) {
        case State::size: {
            const auto end = buffer.find("\r\n");
            if (end == std::string::npos) return buffer.size() > max_size_line ? fail(400) : Status::need_more;
            if (buffer.find_first_of("\r\n") < end) return fail(400); // a lone CR or LF
            const std::string_view line = std::string_view(buffer).substr(0, end);
            const auto semicolon = line.find(';');
            const auto digits = trim(line.substr(0, semicolon));
            const auto hex = [](char ch) { return (ch >= '0' && ch <= '9') || (lower(ch) >= 'a' && lower(ch) <= 'f'); };
            if (digits.empty() || !std::ranges::all_of(digits, hex) || (semicolon != std::string_view::npos && !is_value(line.substr(semicolon)))) return fail(400);
            std::size_t size = 0;
            if (std::from_chars(digits.data(), digits.data() + digits.size(), size, 16).ec != std::errc{}) return fail(413);
            buffer.erase(0, end + 2);
            if (size == 0) { state_ = State::trailer; break; }
            if (size > max_size_ - total_) return fail(413);
            total_ += size;
            remaining_ = size;
            state_ = State::data;
            break;
        }
        case State::data: {
            const auto n = std::min(remaining_, buffer.size());
            body.append(buffer, 0, n);
            buffer.erase(0, n);
            remaining_ -= n;
            if (remaining_ > 0) return Status::need_more;
            state_ = State::data_end;
            break;
        }
        case State::data_end:
            if (buffer.size() < 2) return Status::need_more;
            if (buffer[0] != '\r' || buffer[1] != '\n') return fail(400);
            buffer.erase(0, 2);
            state_ = State::size;
            break;
        case State::trailer: {
            const auto end = buffer.find("\r\n");
            if (end == std::string::npos) return trailer_bytes_ + buffer.size() > max_head_size ? fail(431) : Status::need_more;
            if (buffer.find_first_of("\r\n") < end) return fail(400);
            const std::string_view line = std::string_view(buffer).substr(0, end);
            if (line.empty()) { buffer.erase(0, 2); return Status::done; }
            const auto colon = line.find(':');
            if (colon == std::string_view::npos || !is_token(line.substr(0, colon)) || !is_value(line.substr(colon + 1))) return fail(400);
            trailer_bytes_ += end + 2;
            if (trailer_bytes_ > max_head_size) return fail(431);
            buffer.erase(0, end + 2); // trailer fields are validated and dropped
            break;
        }
        }
    }
}

Task<> serve(EventLoop &loop, TcpListener &listener, Handler handler, Timeouts timeouts, Limits limits) { return detail::accept_loop(loop, listener, std::move(handler), timeouts, limits, true, plain_session); }

namespace {
std::atomic<const std::vector<EventLoop *> *> g_loops{nullptr};
void on_signal(int) { if (const auto *loops = g_loops.load()) for (EventLoop *loop : *loops) loop->stop(); } // stop() is signal-safe
} // namespace

namespace {
detail::MakeTls g_make_tls = nullptr;
detail::ServeTls g_serve_tls = nullptr;
} // namespace
void detail::set_tls_server(MakeTls make, ServeTls serve) noexcept { g_make_tls = make; g_serve_tls = serve; }

void detail::run_impl(const Options &options, Handler handler) {
    std::shared_ptr<void> tls; // one context for all threads
    if (!options.certificate.empty() || !options.private_key.empty()) {
        if (!g_make_tls) throw std::logic_error("itda: HTTPS needs the TLS module: link ieum::itda_tls and include <ieum/itda/tls.hpp>");
        tls = g_make_tls(options.certificate, options.private_key);
    }
    const std::size_t count = std::max<std::size_t>(options.threads, 1);
    Limits limits = options.limits;
    if (count > 1) limits.max_connections = ((limits.max_connections ? limits.max_connections : default_max_connections()) + count - 1) / count; // the total is split evenly
    std::vector<std::unique_ptr<EventLoop>> loops;
    std::vector<std::unique_ptr<TcpListener>> listeners;
    std::uint16_t port = options.port;
    for (std::size_t i = 0; i < count; ++i) {
        loops.push_back(std::make_unique<EventLoop>());
        listeners.push_back(std::make_unique<TcpListener>(*loops.back(), options.host, port, 1024, count > 1));
        port = listeners.front()->port(); // with port 0 the first listener picks it and the rest join it
    }
    std::vector<EventLoop *> all;
    for (const auto &loop : loops) all.push_back(loop.get());
    for (std::size_t i = 0; i < count; ++i) // each loop gets a copy of the handler
        loops[i]->spawn(tls ? g_serve_tls(*loops[i], *listeners[i], tls.get(), handler, options.timeouts, limits) : serve(*loops[i], *listeners[i], handler, options.timeouts, limits));

    struct sigaction action{}, old_int{}, old_term{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    g_loops = &all;
    sigaction(SIGINT, &action, &old_int);
    sigaction(SIGTERM, &action, &old_term);

    std::mutex mutex;
    std::exception_ptr error;
    const auto run_loop = [&](EventLoop &loop) {
        try { loop.run(); }
        catch (...) {
            { const std::lock_guard lock(mutex); if (!error) error = std::current_exception(); }
            for (EventLoop *other : all) other->stop();
        }
    };
    std::vector<std::thread> workers;
    for (std::size_t i = 1; i < count; ++i) workers.emplace_back(run_loop, std::ref(*loops[i]));
    run_loop(*loops[0]);
    for (EventLoop *loop : all) loop->stop(); // the main loop is done, so stop the others
    for (auto &worker : workers) worker.join();

    sigaction(SIGINT, &old_int, nullptr);
    sigaction(SIGTERM, &old_term, nullptr);
    g_loops = nullptr;
    if (error) std::rethrow_exception(error);
}

} // namespace ieum::itda::http
