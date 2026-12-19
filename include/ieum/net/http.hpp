#pragma once
#include "ieum/net/state.hpp"
#include "ieum/net/attempt.hpp"
#include "ieum/net/json.hpp"
#include "ieum/net/tcp.hpp"
#include "ieum/net/websocket.hpp"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace ieum::net::http {

inline constexpr std::size_t max_head_size = 8 * 1024;
inline constexpr std::size_t max_body_size = 1024 * 1024; // the default of Limits::max_body, and of a client's response

struct Header { std::string name, value; };

// Throw from a handler to answer with this status and {"error": message}; the connection stays open.
class Error : public std::runtime_error {
public:
    Error(int status, const std::string &message) : std::runtime_error(message), status_(status) {}
    int status() const noexcept { return status_; }

private:
    int status_;
};

// Thrown by Request::json(), param_int() and query_int() for bad input; a handler that does not catch it answers 400.
class BadRequest : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

namespace detail {
struct BodyStream {
    std::function<Task<std::optional<std::string>>()> next; // std::nullopt ends the body
    std::optional<std::uint64_t> length{};                  // known size: Content-Length instead of chunked
    int file = -1;                                         // Response::file: what next() reads, so that plain HTTP/1.1 can use sendfile
};
} // namespace detail

// One part of a multipart/form-data body, as an HTML form with enctype="multipart/form-data" sends it.
struct Part {
    std::string name;         // of the form field
    std::string filename{};   // of a file field, as the client gave it: never use it as a path without checking it
    std::string content_type{};
    std::string data{};       // empty from Multipart, which hands the data out piece by piece
};

// A request body received piece by piece: a handler with a parameter of this type is called as soon as the header has arrived.
// It reads from the connection only until the handler returns; one next() at a time.
class Body {
public:
    explicit Body(std::shared_ptr<detail::BodyStream> source) noexcept : source_(std::move(source)) {}
    Body(Body &&) = default;
    Body &operator=(Body &&) = default;
    // The next piece, never empty, or std::nullopt after the last one. Throws when the body cannot be completed:
    // std::system_error when the client leaves or a piece takes longer than Timeouts::body, Error for a bad or too large body,
    // std::logic_error after the handler returned or while another next() is waiting.
    Task<std::optional<std::string>> next() { return source_->next(); }

private:
    std::shared_ptr<detail::BodyStream> source_;
};

struct Request {
    std::string method, target, body;
    int minor_version = 1;
    std::vector<Header> headers;
    std::vector<Header> params{}; // path parameters filled in by Router, values are not percent-decoded
    std::shared_ptr<detail::BodyStream> body_source{}; // set by the server for a handler that takes http::Body; body is empty then
    std::shared_ptr<detail::WsState> upgrade{};        // set by the server for a WebSocket handshake
    int major_version = 1;                             // 2 over HTTP/2, where minor_version is 0
    std::string client_name{};                         // CN of the verified client certificate (TlsContext::require_client_certificate), else empty
    std::string remote_address{};                      // IP address of the peer (a proxy's, behind one), empty on a Unix socket
    Request *probe = nullptr;                          // set by the server: run the middleware of a WebSocket handshake, leave the request there

    // Lookups return copies (fallback when missing), so nothing here can dangle.
    std::string header(std::string_view name, std::string fallback = {}) const; // case-insensitive, first match
    std::string param(std::string_view name, std::string fallback = {}) const;  // a Router path parameter, e.g. "id" for "/users/:id"
    std::string query(std::string_view name, std::string fallback = {}) const;  // first "name=value" in the query string, percent-decoded
    bool has_header(std::string_view name) const noexcept;
    bool has_param(std::string_view name) const noexcept;
    bool has_query(std::string_view name) const;
    // A field of an HTML form (an application/x-www-form-urlencoded body), decoded as query() does; fallback for any other body.
    std::string form(std::string_view name, std::string fallback = {}) const;
    bool has_form(std::string_view name) const;
    std::string cookie(std::string_view name, std::string fallback = {}) const; // of the Cookie header, as sent
    bool has_cookie(std::string_view name) const;
    std::vector<Part> multipart() const; // the parts of a multipart/form-data body; throws BadRequest when it is not one
    std::string path() const { return std::string(path_view()); } // target without the query string
    Json json() const; // throws BadRequest when the body is not valid JSON
    // The body as a struct named in IEUM_JSON (see Json::as); throws BadRequest when it does not fit.
    template <class T> T json() const {
        const Json value = json();
        try { return value.template as<T>(); }
        catch (const std::invalid_argument &e) { throw BadRequest(e.what()); }
    }
    std::int64_t param_int(std::string_view name) const;                             // throws BadRequest unless it is a whole number
    std::int64_t query_int(std::string_view name, std::int64_t fallback = 0) const;  // fallback when missing, BadRequest when not a number

    // Zero-copy forms for hot paths: the views point into this Request and die with it.
    std::optional<std::string_view> header_view(std::string_view name) const noexcept;
    std::string_view path_view() const noexcept { return std::string_view(target).substr(0, target.find('?')); }
};

// Decodes %XX escapes; a malformed escape is kept as is. In query strings '+' also means a space.
std::string url_decode(std::string_view text, bool plus_as_space = false);

// A Set-Cookie header. The defaults suit a session cookie; set secure when the site is on https.
struct Cookie {
    std::string name, value{};
    std::string path = "/", domain{};
    std::optional<std::chrono::seconds> max_age{}; // none: until the browser closes; 0: delete it
    bool secure = false, http_only = true;
    std::string same_site = "Lax";                 // "Strict", "Lax", "None" (needs secure) or empty
};

struct Response {
    int status = 200;
    std::vector<Header> headers{}; // Content-Length, Connection and Transfer-Encoding are set by the server
    std::string body{};
    std::shared_ptr<detail::BodyStream> body_stream{}; // set by stream() and file(); body is not sent then

    std::string header(std::string_view name, std::string fallback = {}) const; // case-insensitive, first match
    // Adds a Set-Cookie header. Throws std::invalid_argument for a name or value that a cookie cannot carry.
    void set_cookie(const Cookie &cookie);

    // Sends the body piece by piece: next() returns std::optional<std::string> or a Task of it, std::nullopt ends it.
    // It is called after the previous piece was written. HTTP/1.1 gets chunked encoding, HTTP/1.0 a closed connection.
    template <class F> static Response stream(std::string type, F next, int status = 200);
    // Streams a regular file with a Content-Type from its extension; 404 if it cannot be opened. The path is used as is,
    // so never build it from request data: use Router::files for that.
    static Response file(const std::string &path);

    static Response text(std::string body, int status = 200) { return make("text/plain; charset=utf-8", std::move(body), status); }
    static Response html(std::string body, int status = 200) { return make("text/html; charset=utf-8", std::move(body), status); }
    static Response json(std::string body, int status = 200) { return make("application/json", std::move(body), status); } // body is sent as is
    static Response json(const char *body, int status = 200) { return make("application/json", body, status); }
    static Response json(const Json &value, int status = 200) { auto body = value.dump(); body += '\n'; return make("application/json", std::move(body), status); } // ends the line, for curl
    template <::ieum::net::detail::JsonConvertible T> static Response json(const T &value, int status = 200) { return json(Json(value), status); }
    static Response redirect(std::string location, int status = 302) { return Response{.status = status, .headers = {{"Location", std::move(location)}}}; }

private:
    static Response make(std::string type, std::string body, int status) { return Response{.status = status, .headers = {{"Content-Type", std::move(type)}}, .body = std::move(body)}; }
};

template <class F> Response Response::stream(std::string type, F next, int status) {
    using Chunk = std::optional<std::string>;
    Response response = make(std::move(type), {}, status);
    response.body_stream = std::make_shared<detail::BodyStream>();
    response.body_stream->next = [source = std::make_shared<F>(std::move(next))]() -> Task<Chunk> {
        if constexpr (std::is_same_v<std::invoke_result_t<F &>, Task<Chunk>>) return (*source)();
        else return Task<Chunk>::ready((*source)());
    };
    return response;
}

struct Head {
    int error = 0; // 0 on success, otherwise the HTTP status to reply with
    Request request;
    std::size_t content_length = 0;
    bool chunked = false; // body uses Transfer-Encoding: chunked, content_length is unused
    bool keep_alive = true;
};

// Parses a request line and headers ending in an empty line; a Content-Length above max_length is an error 413.
Head parse_head(std::string_view head, std::size_t max_length = max_body_size);

// Incremental decoder for a chunked request body. Feed it whatever has been read so far.
class ChunkedDecoder {
public:
    enum class Status { need_more, done, error };
    explicit ChunkedDecoder(std::size_t max_size = max_body_size) noexcept : max_size_(max_size) {}
    // Consumes bytes from the front of buffer and appends decoded data to body; bytes after the body stay in buffer.
    Status feed(std::string &buffer, std::string &body);
    int error() const noexcept { return error_; } // HTTP status to reply with after Status::error

private:
    Status fail(int status) noexcept { error_ = status; return Status::error; }
    enum class State { size, data, data_end, trailer } state_ = State::size;
    std::size_t max_size_, remaining_ = 0, total_ = 0, trailer_bytes_ = 0;
    int error_ = 0;
};

// The server moves each request in, so a handler may take it by value (Request), by const reference or by rvalue reference.
using Handler = std::function<Task<Response>(Request &&)>;

// The parts of a multipart/form-data body as they arrive, for uploads that should not be held in memory:
//     http::Multipart form(request, std::move(body));
//     while (auto part = co_await form.next())
//         while (auto piece = co_await form.read()) ...
// Both throw Error (400) for a body that is not valid, besides what Body::next() throws.
class Multipart {
public:
    Multipart(const Request &request, Body body); // throws Error (400) unless the Content-Type is multipart/form-data
    Multipart(Multipart &&) noexcept;
    ~Multipart();
    Task<std::optional<Part>> next();        // the next part, skipping what is left of the one before; data is empty
    Task<std::optional<std::string>> read(); // the next piece of its data, std::nullopt at its end

private:
    struct State;
    std::unique_ptr<State> state_;
};

// Connections are closed when a limit passes.
struct Timeouts {
    std::chrono::milliseconds idle{60'000};   // waiting for the first byte of a request
    std::chrono::milliseconds header{10'000}; // whole header, from its first byte
    std::chrono::milliseconds body{30'000};   // whole body; each piece for a handler that takes http::Body
    std::chrono::milliseconds body_rate_window{10'000}; // http::Body only: the waiting a body slower than Limits::min_body_rate may use up
    std::chrono::milliseconds write{30'000};  // whole response; each piece of a streamed one
    std::chrono::milliseconds handshake{10'000}; // TLS handshake only, ignored by plain serve
    std::chrono::milliseconds handler{30'000}; // a handler that suspends: 503 and close, but it still runs to its end; 0 means no limit; not applied with http::Body
    std::chrono::milliseconds ping{30'000};      // WebSocket: a ping after this much silence, closed after as much again; 0 means none
};

struct Limits {
    std::size_t max_connections = 0; // 0 means RLIMIT_NOFILE minus a reserve; extra connections get 503 and are closed
    std::chrono::milliseconds accept_backoff{50}; // pause after accept fails for lack of fds or memory
    std::size_t max_body = max_body_size;               // of a body received whole; larger gets 413
    std::size_t max_streamed_body = 100 * 1024 * 1024; // of a body received through http::Body; larger gets 413
    std::size_t min_body_rate = 1024; // bytes per second a body read through http::Body must keep up, see Timeouts::body_rate_window; 0 means none
    std::size_t max_message_size = 1024 * 1024;   // a received WebSocket message; larger closes with 1009
    std::size_t max_send_queue = 4 * 1024 * 1024; // WebSocket messages waiting to be written; more disconnects
    bool http2 = true; // accept HTTP/2: by ALPN over TLS, by its preface on plain connections
    std::size_t min_compress_size = 1024; // with the compression module: smallest text or JSON response body sent gzipped; 0 means none
};

// One response the server sent.
struct LogEntry {
    std::string method = "-", path = "-"; // path without the query; "-" when the request could not be parsed
    std::string remote_address{};         // as Request::remote_address
    int status = 0;                       // 101 (200 over HTTP/2) for an accepted WebSocket
    int major_version = 1;                // 1 or 2
    std::chrono::microseconds duration{}; // from the end of the request header to the response being written
};

// Writes one line per response to fd (1: standard output) from a thread of its own, so a slow disk or pipe never holds up
// a server; lines that cannot keep up are dropped and counted on standard error. What is left is written when the last copy is gone.
//     2026-12-14T03:20:00.123Z 203.0.113.7 GET /users/7 200 0.412ms HTTP/1.1
std::function<void(const LogEntry &)> access_log(int fd = 1);

namespace detail { struct MetricsAccess; }

// Counts of what the servers did, in the Prometheus text format. Copies share the counts and any thread may use them.
//     http::Metrics metrics;  router.get("/metrics", metrics);  http::run({.monitor = {.metrics = metrics}}, router);
class Metrics {
public:
    Metrics();
    Response operator()() const; // as a handler
    std::string text() const;    // ieum_net_requests_total{status}, ieum_net_request_duration_seconds, ieum_net_connections, ieum_net_connections_rejected_total

private:
    friend struct detail::MetricsAccess;
    struct Store;
    std::shared_ptr<Store> store_;
};

// What a server tells about its work; empty costs next to nothing. log runs on the thread of the loop, so it must not block,
// and from several threads at once when there are several.
struct Monitor {
    std::function<void(const LogEntry &)> log{};
    std::optional<Metrics> metrics{};
};

// Lets the servers running on this loop finish: they stop accepting, close idle connections, answer what is being served with
// "Connection: close" (GOAWAY over HTTP/2, a close frame on WebSockets) and wait for the connections to end. False when some are
// left after timeout; they end when the loop is destroyed. run() does this on SIGINT and SIGTERM.
Task<bool> shutdown(std::chrono::milliseconds timeout = std::chrono::seconds(10));

// Accepts connections until the loop stops or shutdown() is called.
Task<> serve(EventLoop &loop, TcpListener &listener, Handler handler, Timeouts timeouts = {}, Limits limits = {}, Monitor monitor = {});

// Client: no redirects, no connection reuse; https:// needs the TLS module (link ieum::net_tls and include ieum/net/tls.hpp). The response body is limited to max_body_size.
// Throws std::invalid_argument for a bad URL, method or header, std::system_error on socket errors or timeout, std::runtime_error for a malformed response.
struct ClientOptions {
    std::chrono::milliseconds timeout{30'000}; // the whole exchange, including connecting
    std::vector<Header> headers{};             // Host, Content-Length, Transfer-Encoding and Connection are set by the client
    std::string ca_file{};                     // https only: PEM file of trusted CAs; empty uses the system store
    std::string certificate{}, private_key{};          // https only: PEM files of a client certificate, for servers that require one
    std::string crl_file{};                            // https only: PEM file of revoked certificates, see TlsContext::add_revocation_list
    bool require_ocsp = false;                         // https only, see TlsContext::require_ocsp_staple
    std::string unix_socket{};                         // connect to this Unix domain socket; the URL still names the host and path
    // Redirects (301, 302, 303, 307, 308) followed before the response is returned; 0 returns the first one. Never from https to http,
    // and Authorization, Cookie and the client certificate are dropped when the scheme, host or port changes.
    int max_redirects = 0;
    std::size_t max_response_body = max_body_size; // a larger response body throws std::runtime_error; it is kept in memory whole
    std::vector<std::string> protocols{};           // connect_websocket only: subprotocols offered, the preferred one first
    // HTTP/2. https: used when the server offers it, else HTTP/1.1. http: spoken from the start, so the server has to speak it.
    // Requests of one Client on one thread then share a connection. connect_websocket uses a connection of its own, and HTTP/1.1
    // when the server does not take WebSockets over HTTP/2 (RFC 8441).
    bool http2 = false;
};
Task<Response> fetch(std::string method, std::string url, std::string body = {}, ClientOptions options = {});
inline Task<Response> get(std::string url, ClientOptions options = {}) { return fetch("GET", std::move(url), {}, std::move(options)); }
inline Task<Response> post(std::string url, std::string body, ClientOptions options = {}) { return fetch("POST", std::move(url), std::move(body), std::move(options)); }

namespace detail {
struct Connection; // one connection of the client, plain or TLS
struct Pool;
using HttpsOpen = Task<std::unique_ptr<Connection>> (*)(std::string host, std::uint16_t port, ClientOptions options, Deadline deadline);
void set_https_open(HttpsOpen open) noexcept; // called by the TLS module
} // namespace detail

// Opens a WebSocket to a ws:// or wss:// URL (wss needs the TLS module); call on a running loop. It takes headers, the TLS files, timeout
// for the handshake, protocols, and max_response_body as the largest message. Throws when the server refuses; redirects are not followed.
// The connection is closed when the last copy of the WebSocket is gone.
Task<WebSocket> connect_websocket(std::string url, ClientOptions options = {});

// A client that keeps connections open and uses them again, up to 8 idle ones per server for 30 seconds. Copies share them,
// and any thread that runs a loop may use it. A GET, HEAD, PUT, DELETE or OPTIONS is sent again when a kept connection turns out to be closed.
class Client {
public:
    explicit Client(ClientOptions options = {});
    Task<Response> get(std::string url) const { return fetch("GET", std::move(url)); }
    Task<Response> post(std::string url, std::string body) const { return fetch("POST", std::move(url), std::move(body)); }
    Task<Response> fetch(std::string method, std::string url, std::string body = {}) const;
    // A copy that also sends this header, over the same connections: client.with("Content-Type", "application/json").post(url, body).
    // It replaces the headers of this name, from ClientOptions or from an earlier with().
    Client with(std::string name, std::string value) const;

private:
    std::shared_ptr<detail::Pool> pool_;
    std::vector<Header> headers_{}; // of with()
};

// One-call server: owns the loop and listener, stops on SIGINT/SIGTERM, then returns.
struct Options {
    std::string host = "127.0.0.1"; // loopback by default; use "0.0.0.0" (IPv4) or "::" (both) to accept from other machines
    std::uint16_t port = 8080;
    std::size_t threads = 1; // above 1: that many loops on their own threads, each with a SO_REUSEPORT listener and its own copy of the handler
    Timeouts timeouts{};
    Limits limits{};
    std::string certificate{}, private_key{}; // PEM files: serve HTTPS. Needs IEUM_NET_TLS and #include <ieum/net/tls.hpp>
    bool ktls = false;                        // with HTTPS: TlsContext::enable_ktls, where OpenSSL and the kernel can
    std::string ocsp_response{};              // with HTTPS: TlsContext::staple_ocsp
    // SIGINT and SIGTERM let requests finish for this long (see shutdown()); a second signal stops at once, and so does 0.
    std::chrono::milliseconds shutdown_timeout{10'000};
    bool reload_certificate_on_sighup = false; // with HTTPS: SIGHUP reads the certificate and key files again (TlsContext::reload)
    Monitor monitor{};                         // access log and metrics: {.log = http::access_log(), .metrics = metrics}
    std::chrono::microseconds busy_poll{0};    // EventLoop::busy_poll of every loop
    std::vector<int> cpus{};                   // thread i stays on cpus[i % size]; empty: wherever the kernel puts it
};

class Router;

namespace detail {
void run_impl(const Options &options, Handler handler);
using MakeTls = std::shared_ptr<void> (*)(const std::string &certificate, const std::string &private_key, bool ktls, const std::string &ocsp_response);
using ServeTls = Task<> (*)(EventLoop &loop, TcpListener &listener, void *context, Handler handler, Timeouts timeouts, Limits limits, Monitor monitor);
using ReloadTls = void (*)(void *context);
void set_tls_server(MakeTls make, ServeTls serve, ReloadTls reload) noexcept; // called by the TLS module

// What a Handler holds for a function that takes http::Body; the server looks for this type before it reads a body.
struct StreamingHandler {
    std::function<Task<Response>(Request &&, Body &&)> call; // the Body object lives until the handler finishes
    Task<Response> operator()(Request &&request) const; // a request that was already received whole gives its body as one piece
};

// What a Handler holds for Router::websocket(). Without a handshake from the server it answers 426.
struct WebSocketHandler {
    std::function<Task<>(Request &&, WebSocket &&)> call;
    std::shared_ptr<const std::vector<std::string>> origins{}; // Router::allow_origin()
    std::shared_ptr<const std::vector<std::string>> protocols{}; // Router::subprotocol()
    Task<Response> operator()(Request &&request) const;
};

template <class...> inline constexpr bool never = false; // for a static_assert that only a chosen branch reaches

// Whether f would be callable after Lead... if it were not const and took the extra Args by plain reference.
template <class F, class... Lead, class... Args> constexpr bool callable_if_changed(std::tuple<Args...> *) {
    return std::disjunction_v<std::is_invocable<F &, Lead..., const Args &...>, std::is_invocable<F &, Lead..., Args &...>>;
}

// f(request, socket, args...) or f(socket, args...), returning Task<>.
template <class F, class... Args> WebSocketHandler websocket(F f, Args... args) {
    if constexpr (std::is_invocable_v<const F &, Request, WebSocket, const Args &...>) {
        if constexpr (std::is_same_v<std::invoke_result_t<const F &, Request, WebSocket, const Args &...>, Task<>>)
            return {[f = std::move(f), ... args = std::move(args)](Request &&request, WebSocket &&socket) { return f(std::move(request), std::move(socket), args...); }};
        else static_assert(never<F>, "net: a WebSocket handler must be a coroutine returning net::Async<>: use co_await in it, or end it with co_return");
    } else if constexpr (std::is_invocable_v<const F &, WebSocket, const Args &...>) {
        if constexpr (std::is_same_v<std::invoke_result_t<const F &, WebSocket, const Args &...>, Task<>>)
            return {[f = std::move(f), ... args = std::move(args)](Request &&, WebSocket &&socket) { return f(std::move(socket), args...); }};
        else static_assert(never<F>, "net: a WebSocket handler must be a coroutine returning net::Async<>: use co_await in it, or end it with co_return");
    } else if constexpr (callable_if_changed<F, Request, WebSocket>(static_cast<std::tuple<Args...> *>(nullptr)) ||
                         callable_if_changed<F, WebSocket>(static_cast<std::tuple<Args...> *>(nullptr))) {
        static_assert(never<F>, "net: a handler is called as const and gets copies: remove mutable, and take extra values by value or const reference; keep what changes in net::State<T>");
    } else {
        static_assert(never<F>, "net: a WebSocket handler must be callable as handler(Request, WebSocket, args...) or handler(WebSocket, args...)");
    }
    return {};
}

template <class R> inline constexpr bool is_reply = std::is_same_v<R, Task<Response>> || std::is_convertible_v<R, Response>;
#define IEUM_NET_REPLY_MESSAGE "net: a handler must return http::Response or net::Async<http::Response>: wrap the value, as in http::Response::text(string) or http::Response::json(value)"

template <class F> Handler streaming(F call) {
    using R = std::invoke_result_t<const F &, Request &&, Body &&>;
    if constexpr (std::is_same_v<R, Task<Response>>) return StreamingHandler{std::move(call)};
    else if constexpr (is_reply<R>)
        return StreamingHandler{[call = std::move(call)](Request &&request, Body &&body) { return Task<Response>::ready(call(std::move(request), std::move(body))); }};
    else {
        static_assert(never<F>, IEUM_NET_REPLY_MESSAGE);
        return {};
    }
}

// Accepts f(), f(request) or f(loop, request), returning Response or Task<Response>; request may be taken by value or const reference.
// With http::Body: f(request, body), f(body) or f(loop, request, body).
template <class F> Handler buffered(F f) {
    auto call = [f = std::move(f)](Request &&request) {
        if constexpr (std::is_invocable_v<const F &, EventLoop &, Request>) return f(EventLoop::current(), std::move(request));
        else if constexpr (std::is_invocable_v<const F &, Request>) return f(std::move(request));
        else return f();
    };
    using R = std::invoke_result_t<decltype(call) &, Request>;
    if constexpr (std::is_same_v<R, Task<Response>>) return call;
    else if constexpr (is_reply<R>) return [call](Request &&request) { return Task<Response>::ready(call(std::move(request))); };
    else {
        static_assert(never<F>, IEUM_NET_REPLY_MESSAGE);
        return {};
    }
}
#undef IEUM_NET_REPLY_MESSAGE

template <class F> Handler adapt(F f) {
    if constexpr (std::is_same_v<F, Router>) return f; // not wrapped, so the server can ask it about each route
    else if constexpr (std::is_invocable_v<const F &, EventLoop &, Request, Body>)
        return streaming([f = std::move(f)](Request &&request, Body &&body) { return f(EventLoop::current(), std::move(request), std::move(body)); });
    else if constexpr (std::is_invocable_v<const F &, Request, Body>)
        return streaming([f = std::move(f)](Request &&request, Body &&body) { return f(std::move(request), std::move(body)); });
    else if constexpr (std::is_invocable_v<const F &, EventLoop &, Request> || std::is_invocable_v<const F &, Request> || std::is_invocable_v<const F &>)
        return buffered(std::move(f));
    else if constexpr (std::is_invocable_v<const F &, Body>)
        return streaming([f = std::move(f)](Request &&, Body &&body) { return f(std::move(body)); });
    else {
        if constexpr (std::disjunction_v<std::is_invocable<F &>, std::is_invocable<F &, Request>, std::is_invocable<F &, Request, Body>, std::is_invocable<F &, Body>>)
            static_assert(never<F>, "net: a handler is called as const: remove mutable, and keep what changes in net::State<T>");
        else if constexpr (std::is_invocable_v<F &, Request &>)
            static_assert(never<F>, "net: a handler takes the request as http::Request or const http::Request &, not Request &");
        else
            static_assert(never<F>, "net: a handler must be callable as handler(), handler(Request), handler(Request, Body) or handler(Body); "
                                    "read a path parameter with request.param(\"id\") or request.param_int(\"id\")");
        return {};
    }
}

// handler(request, args...) or handler(args...) as a handler without the args; with http::Body, handler(request, body, args...) or handler(body, args...). The args are stored once and copied into by-value parameters per request.
template <class F, class... Args> auto bind(F f, Args... args) {
    if constexpr (std::is_member_function_pointer_v<F>) static_assert(never<F>, "net: a member function cannot be a handler: use a lambda that calls it");
    else if constexpr (sizeof...(Args) == 0) return f;
    else if constexpr (std::is_invocable_v<const F &, Request, Body, const Args &...>)
        return [f = std::move(f), ... args = std::move(args)](Request &&request, Body &&body) { return f(std::move(request), std::move(body), args...); };
    else if constexpr (std::is_invocable_v<const F &, Body, const Args &...>)
        return [f = std::move(f), ... args = std::move(args)](Request &&, Body &&body) { return f(std::move(body), args...); };
    else if constexpr (std::is_invocable_v<const F &, Request, const Args &...>)
        return [f = std::move(f), ... args = std::move(args)](Request &&request) { return f(std::move(request), args...); }; // by reference: a coroutine may keep const Request&
    else if constexpr (std::is_invocable_v<const F &, const Args &...>)
        return [f = std::move(f), ... args = std::move(args)](Request &&) { return f(args...); };
    else {
        constexpr auto *values = static_cast<std::tuple<Args...> *>(nullptr);
        if constexpr (callable_if_changed<F>(values) || callable_if_changed<F, Request>(values) || callable_if_changed<F, Request, Body>(values) || callable_if_changed<F, Body>(values))
            static_assert(never<F>, "net: a handler is called as const and gets copies: remove mutable, and take extra values by value or const reference; keep what changes in net::State<T>");
        else
            static_assert(never<F>, "net: the handler must be callable as handler(Request, args...) or handler(args...), with http::Body after Request");
        return [](Request &&) { return Response{}; };
    }
}
} // namespace detail

class Next;
// What Router::use() holds.
using Middleware = std::function<Task<Response>(Request &&, const Next &)>;

// Hands the request on to the rest of the middleware and then to the route: auto response = co_await next(std::move(request));
class Next {
public:
    Task<Response> operator()(Request request) const;

private:
    friend class Router;
    Next(const Router &router, std::size_t at) noexcept : router_(&router), at_(at) {}
    const Router *router_;
    std::size_t at_;
};

// Which pages on other origins may call the server from a browser.
struct CorsOptions {
    std::vector<std::string> origins{};  // such as "https://app.example.com", or "*" for any
    std::vector<std::string> methods{"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"};
    std::vector<std::string> headers{"Content-Type", "Authorization"}; // that a request may carry
    bool credentials = false;            // cookies and Authorization; not with "*"
    std::chrono::seconds max_age{600};   // how long a browser may remember the answer to a preflight
};
Middleware cors(CorsOptions options); // for Router::use(); throws std::invalid_argument for "*" with credentials

// What a middleware that only lets a request through or answers it is: std::nullopt lets it through.
using Gate = std::function<std::optional<Response>(const Request &)>;

// How often one client may ask. On average `requests` per `per`, and up to `burst` at once.
struct RateLimit {
    std::size_t requests = 100;
    std::chrono::milliseconds per{1000};
    std::size_t burst = 0;                              // 0: as many as requests
    std::function<std::string(const Request &)> key{};  // who is asking, "" for no limit; none: remote_address (IPv6: its /64)
    std::size_t max_keys = 100'000;                     // the longest unused are forgotten
};
// For Router::use(): answers 429 with Retry-After. The count is one for all threads. Throws std::invalid_argument for zeros.
Gate rate_limit(RateLimit options = {});

struct SessionOptions {
    std::string cookie = "session";
    std::chrono::seconds idle{30 * 60};             // ends after this long without a request
    std::chrono::seconds lifetime{24 * 60 * 60};    // and after this long whatever happens
    std::size_t max_sessions = 100'000;             // the longest unused end first
    bool secure = true;                             // the cookie goes over https only; false for plain http
    std::string same_site = "Lax", path = "/", domain{};
};

// Who is logged in: data kept in the server's memory under a random id that the client holds in a cookie. Copies share
// the store and any thread may use it. Sessions are gone when the program ends and are not shared between processes.
class Sessions {
public:
    explicit Sessions(SessionOptions options = {}); // throws std::invalid_argument
    void start(Response &response, Json data) const; // a new session, and its cookie on response
    std::optional<Json> get(const Request &request) const; // of the request's cookie
    bool set(const Request &request, Json data) const;     // false without a session
    void end(const Request &request, Response &response) const; // forgets it and deletes the cookie
    std::size_t size() const;

private:
    struct Store;
    std::shared_ptr<Store> store_;
};

// Maps method and path to handlers. Patterns are exact paths or have ":name" segments (one non-empty segment each), and may
// end in "*name", which takes the rest of the path, slashes included, unless it has a "." or ".." segment. Parameters are as sent
// (not percent-decoded). Routes with "*" are tried after all others.
// A path that matches only under another method gets 405 with Allow; no match gets 404. HEAD uses the GET route unless it has its own.
// Handlers take the same shapes as for run(), and a Router can be passed to run() itself.
// Extra arguments are handed to the handler after the request: router.get("/todos", list_todos, app) calls list_todos(request, app).
class Router {
public:
    template <class F, class... Args> Router &get(std::string pattern, F handler, Args... args) { return add("GET", std::move(pattern), detail::adapt(detail::bind(std::move(handler), std::move(args)...))); }
    template <class F, class... Args> Router &post(std::string pattern, F handler, Args... args) { return add("POST", std::move(pattern), detail::adapt(detail::bind(std::move(handler), std::move(args)...))); }
    template <class F, class... Args> Router &put(std::string pattern, F handler, Args... args) { return add("PUT", std::move(pattern), detail::adapt(detail::bind(std::move(handler), std::move(args)...))); }
    template <class F, class... Args> Router &patch(std::string pattern, F handler, Args... args) { return add("PATCH", std::move(pattern), detail::adapt(detail::bind(std::move(handler), std::move(args)...))); }
    template <class F, class... Args> Router &del(std::string pattern, F handler, Args... args) { return add("DELETE", std::move(pattern), detail::adapt(detail::bind(std::move(handler), std::move(args)...))); }
    // Any method, as sent: route("OPTIONS", "/todos", handler). Throws std::invalid_argument unless it is an upper-case token.
    template <class F, class... Args> Router &route(std::string method, std::string pattern, F handler, Args... args) { return add(std::move(method), std::move(pattern), detail::adapt(detail::bind(std::move(handler), std::move(args)...))); }
    // Runs before every request of this router, in the order added, also for 404, files and WebSocket handshakes:
    //     Async<Response> log(Request request, Next next) { auto response = co_await next(std::move(request)); ...; co_return response; }
    // or, to let a request through or answer it instead:
    //     std::optional<Response> auth(Request request);   // std::nullopt lets it through
    template <class F> Router &use(F middleware);
    // The same for the paths at and under prefix only: use("/admin", auth) covers /admin and /admin/users, not /administrator.
    // A path also counts when it leads there once decoded and without "//", "." and "..", as a file path is read.
    // Throws std::invalid_argument unless prefix is such a plain path, without ":name" or "*name".
    template <class F> Router &use(std::string prefix, F middleware);
    template <class F, class Value, class... Values> Router &use(std::string, F, Value, Values...) {
        static_assert(detail::never<F>, "net: use() takes one function and no extra values: capture them in a lambda, as in [app](http::Request r) { return check(r, app); }");
        return *this;
    }
    template <class F, class Value, class... Values> requires(!std::is_convertible_v<F, std::string>) Router &use(F, Value, Values...) {
        static_assert(detail::never<F>, "net: use() takes one function and no extra values: capture them in a lambda, as in [app](http::Request r) { return check(r, app); }");
        return *this;
    }
    // A GET route that upgrades to WebSocket: handler(socket, args...) or handler(request, socket, args...) returning Async<>.
    // The connection is closed when the handler returns.
    template <class F, class... Args> Router &websocket(std::string pattern, F handler, Args... args) {
        auto upgrade = detail::websocket(std::move(handler), std::move(args)...);
        upgrade.origins = origins_;
        upgrade.protocols = protocols_;
        return add("GET", std::move(pattern), std::move(upgrade));
    }
    // A browser page may open a WebSocket only on its own host (Origin matching Host), otherwise 403. Allows one more origin,
    // such as "https://app.example.com", or "*" for any. Clients that send no Origin are not browsers and are not affected.
    Router &allow_origin(std::string origin) { origins_->push_back(std::move(origin)); return *this; }
    // A subprotocol that the WebSocket routes speak. Of those the client offers, the one added first is agreed; see WebSocket::protocol().
    Router &subprotocol(std::string name); // throws std::invalid_argument
    // GET and HEAD under prefix serve files from directory (index.html for a directory). Paths that leave it get 404.
    // cache_control, such as "public, max-age=3600", is sent as Cache-Control with the file and with 304; empty sends none.
    Router &files(std::string prefix, const std::string &directory, std::string cache_control = {});
    Task<Response> operator()(Request &&request) const; // routes and hands the same request to the handler, without copying it
    const Handler *special_handler(Request &request) const; // the matching handler if it takes http::Body or a WebSocket; sets params

private:
    struct Route { std::string method, pattern; std::vector<std::string> segments; bool dynamic; Handler handler; }; // static routes compare whole paths
    Router &add(std::string method, std::string pattern, Handler handler);
    const Route *find(const Request &request, std::vector<Header> &params, std::string *allowed) const;
    static Task<Response> run(const Router *router, std::size_t at, Request request); // the middleware from at on, then the route
    Task<Response> dispatch(Request &&request) const;
    friend class Next;
    struct Step { // one use(): a gate, which needs no coroutine, or a middleware around what follows
        std::function<std::optional<Response>(const Request &)> gate{};
        Middleware around{};
        std::string under{}; // the prefix without a final '/', empty for every path
        bool covers(const Request &request) const;
    };
    static std::string scope(std::string prefix); // checks a prefix of use()
    std::vector<Step> steps_;
    bool special_ = false; // some route takes http::Body or a WebSocket; without one, requests are not matched twice
    struct Mount { std::string prefix, root, cache_control; };
    std::vector<Route> routes_;
    std::vector<Mount> mounts_;
    std::shared_ptr<std::vector<std::string>> origins_ = std::make_shared<std::vector<std::string>>(); // shared with the WebSocket routes
    std::shared_ptr<std::vector<std::string>> protocols_ = std::make_shared<std::vector<std::string>>(); // the same
};

template <class F> Router &Router::use(F middleware) {
    if constexpr (std::is_invocable_r_v<Task<Response>, F &, Request &&, Next> && !std::is_invocable_v<F &, Request>) {
        steps_.push_back({.around = [f = std::make_shared<F>(std::move(middleware))](Request &&request, const Next &next) { return (*f)(std::move(request), next); }});
    } else {
        static_assert(std::is_invocable_r_v<std::optional<Response>, F &, Request>,
                      "net: middleware is Async<Response>(Request, Next) or std::optional<Response>(Request)");
        steps_.push_back({.gate = [f = std::make_shared<F>(std::move(middleware))](const Request &request) -> std::optional<Response> {
            if constexpr (std::is_invocable_v<F &, const Request &>) return (*f)(request);
            else return (*f)(Request(request));
        }});
    }
    return *this;
}

template <class F> Router &Router::use(std::string prefix, F middleware) {
    std::string under = scope(std::move(prefix));
    use(std::move(middleware));
    steps_.back().under = std::move(under);
    return *this;
}

template <class F, class... Args> void run(const Options &options, F handler, Args... args) { detail::run_impl(options, detail::adapt(detail::bind(std::move(handler), std::move(args)...))); }
template <class F, class... Args> void run(std::uint16_t port, F handler, Args... args) { run(Options{.port = port}, std::move(handler), std::move(args)...); }

} // namespace ieum::net::http
