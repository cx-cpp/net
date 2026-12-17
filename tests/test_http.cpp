#include "ieum/itda/http.hpp"
#include "../src/http_internal.hpp"
#include <sys/un.h>
#include <fstream>
#include <arpa/inet.h>
#include <fcntl.h>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <netinet/in.h>
#include <csignal>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <future>
#include <tuple>
#include <unistd.h>

namespace itda = ieum::itda;

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stdout, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); std::exit(1); } } while (0)

using namespace ieum::itda;

#define CHECK_THROWS(expr) do { bool threw = false; try { expr; } catch (const std::exception &) { threw = true; } CHECK(threw); } while (0)

int error_of(const std::string &fields, const std::string &line = "GET / HTTP/1.1") { return http::parse_head(line + "\r\n" + fields + "\r\n").error; }

void test_parser() {
    const auto ok = http::parse_head("POST /a?b=1 HTTP/1.1\r\nHost: x\r\nContent-Length:  5 \r\n\r\n");
    CHECK(ok.error == 0 && ok.request.method == "POST" && ok.request.target == "/a?b=1" && ok.content_length == 5 && ok.keep_alive);
    CHECK(ok.request.header("content-length") == "5");
    CHECK(!http::parse_head("GET / HTTP/1.0\r\n\r\n").keep_alive);
    CHECK(http::parse_head("GET / HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\n").keep_alive);
    CHECK(!http::parse_head("GET / HTTP/1.1\r\nHost: x\r\nConnection: foo, close\r\n\r\n").keep_alive);
    CHECK(error_of("") == 400);
    CHECK(error_of("Host: x\r\nHost: y\r\n") == 400);
    CHECK(error_of("Host : x\r\n") == 400);
    CHECK(error_of("Host: x\r\n folded\r\n") == 400);
    CHECK(error_of("Host: x\nEvil: 1\r\n") == 400);
    CHECK(error_of("Host: x\r\nContent-Length: 1\r\nContent-Length: 1\r\n") == 400);
    CHECK(error_of("Host: x\r\nContent-Length: +1\r\n") == 400);
    CHECK(error_of("Host: x\r\nContent-Length: 1, 1\r\n") == 400);
    CHECK(error_of("Host: x\r\nContent-Length: 99999999999999999999999\r\n") == 413);
    CHECK(error_of("Host: x\r\nContent-Length: 1048577\r\n") == 413);
    const auto chunked = http::parse_head("POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: Chunked\r\n\r\n");
    CHECK(chunked.error == 0 && chunked.chunked && chunked.content_length == 0);
    CHECK(error_of("Host: x\r\nTransfer-Encoding: gzip\r\n") == 501);
    CHECK(error_of("Host: x\r\nTransfer-Encoding: gzip, chunked\r\n") == 501);
    CHECK(error_of("Host: x\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n") == 400);
    CHECK(error_of("Host: x\r\nTransfer-Encoding: chunked\r\nContent-Length: 5\r\n") == 400);
    CHECK(error_of("Host: x\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n") == 400);
    CHECK(error_of("", "POST / HTTP/1.0\r\nTransfer-Encoding: chunked") == 400);
    CHECK(error_of("Host: x\r\n", "GET / HTTP/2.0") == 505);
    CHECK(error_of("Host: x\r\n", "GET /a b HTTP/1.1") == 400);
    CHECK(error_of("Host: x\r\n", "GET HTTP/1.1") == 400);
}

using Status = http::ChunkedDecoder::Status;

std::string encode_chunked(const std::string &body, std::mt19937 &rng, bool extensions, bool trailers) {
    std::string out;
    for (std::size_t at = 0; at < body.size();) {
        const std::size_t n = std::min<std::size_t>(body.size() - at, 1 + rng() % 700);
        char size[32];
        std::snprintf(size, sizeof size, rng() % 2 ? "%zx" : "%zX", n);
        out += size;
        if (extensions && rng() % 2) out += ";name=value; flag";
        out += "\r\n" + body.substr(at, n) + "\r\n";
        at += n;
    }
    out += "0\r\n";
    if (trailers) out += "X-Checksum: abc\r\nX-Other:  v \r\n";
    return out + "\r\n";
}

// Decodes data fed in pieces; returns the status after all pieces, and what was decoded and left over.
Status decode(const std::string &input, std::mt19937 &rng, std::string &body, std::string &rest, int *error = nullptr) {
    http::ChunkedDecoder decoder;
    std::string buffer;
    Status status = Status::need_more;
    std::size_t at = 0;
    while (at < input.size() && status == Status::need_more) {
        const std::size_t n = std::min<std::size_t>(input.size() - at, 1 + rng() % 40);
        buffer.append(input, at, n);
        at += n;
        status = decoder.feed(buffer, body);
    }
    if (error) *error = decoder.error();
    rest = buffer + input.substr(at); // bytes after the end of the body belong to the next request
    return status;
}

void test_chunked_decoder() {
    std::mt19937 rng(7);
    std::string body, rest;
    int error = 0;
    CHECK(decode("5\r\nhello\r\n6;x=1\r\n world\r\n0\r\nT: v\r\n\r\nGET /", rng, body, rest) == Status::done && body == "hello world" && rest == "GET /");
    for (int i = 0; i < 3000; ++i) {
        std::string original(rng() % 3000, '\0');
        for (auto &c : original) c = static_cast<char>(rng());
        const std::string encoded = encode_chunked(original, rng, rng() % 2, rng() % 2);
        body.clear();
        CHECK(decode(encoded + "NEXT", rng, body, rest) == Status::done && body == original && rest == "NEXT");
    }
    const std::pair<std::string, int> bad[] = {{"zz\r\n", 400}, {"\r\n", 400}, {"+5\r\nhello\r\n", 400}, {"5\r\nhelloXX", 400}, {"5\nhello\r\n", 400}, {"5\r\nhel\nlo\r\n", 400},
        {"1\r\na\r\n0\r\nbad header\r\n\r\n", 400}, {"200000\r\n", 413}, {"ffffffffffffffffffff\r\n", 413}, {"5;\x01\r\n", 400},
        {std::string(2000, '1') + "\r\n", 400}, {"0\r\n" + std::string(9000, 'a') + ": b\r\n", 431}};
    for (const auto &[input, expected] : bad) {
        body.clear();
        CHECK(decode(input, rng, body, rest, &error) == Status::error && error == expected);
    }
    body.clear();
    CHECK(decode("5\r\nhel", rng, body, rest) == Status::need_more && body == "hel"); // incomplete input is not an error
}

// Corrupted encodings must never crash, hang or exceed the body limit; run under sanitizers.
// The limits on size lines and trailers do not depend on how the bytes are cut into reads.
void test_chunked_limits_when_split() {
    const auto outcome = [](const std::string &input, std::size_t piece) {
        http::ChunkedDecoder decoder;
        std::string buffer, body;
        auto status = Status::need_more;
        for (std::size_t at = 0; at < input.size() && status == Status::need_more; at += piece) {
            buffer += input.substr(at, piece);
            status = decoder.feed(buffer, body);
        }
        return status == Status::error ? decoder.error() : static_cast<int>(status);
    };
    const auto size_line = [](std::size_t length) { return "0;" + std::string(length - 2, 'e') + "\r\n\r\n"; };
    std::string trailers = "0\r\n";
    while (trailers.size() - 3 + 1024 < http::max_head_size) trailers += "x:" + std::string(1020, 't') + "\r\n";
    trailers += "x:" + std::string(http::max_head_size - (trailers.size() - 3) - 4, 't') + "\r\n\r\n"; // exactly at the limit
    for (const std::size_t piece : {std::size_t{1}, std::size_t{7}, std::size_t{1} << 20}) {
        CHECK(outcome(size_line(1023), piece) == static_cast<int>(Status::done));
        CHECK(outcome(size_line(1024), piece) == 400);
        CHECK(outcome(size_line(3000), piece) == 400);
        CHECK(outcome(trailers, piece) == static_cast<int>(Status::done));
    }
}

void test_chunked_decoder_mutations() {
    std::mt19937 rng(11);
    for (int i = 0; i < 20'000; ++i) {
        std::string original(rng() % 200, 'x');
        std::string input = encode_chunked(original, rng, true, true);
        for (int k = 1 + static_cast<int>(rng() % 4); k > 0 && !input.empty(); --k) {
            const auto at = rng() % input.size();
            if (rng() % 2) input[at] = static_cast<char>(rng()); else input.erase(at, 1 + rng() % 6);
        }
        std::string body, rest;
        (void)decode(input, rng, body, rest);
        CHECK(body.size() <= http::max_body_size);
    }
}

// Random corruption must never crash the parser; run under sanitizers.
void test_serialize() { // the exact bytes of a response
    using http::detail::serialize, http::detail::serialize_head;
    const http::Response ok{.headers = {{"Content-Type", "text/plain"}}, .body = "hello"};
    const std::string head = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n\r\n";
    CHECK(serialize(ok, true, false) == head + "hello");
    CHECK(serialize(ok, true, true) == head);
    CHECK(serialize({.status = 204, .body = "gone"}, false, false) == "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n");
    CHECK(serialize({.status = 599}, false, false) == "HTTP/1.1 599 Unknown\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    CHECK(serialize_head({.status = 200}, true, std::nullopt, true) == "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n");
    CHECK(serialize_head({.status = 416}, false, 18'446'744'073'709'551'615u, false) == "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 18446744073709551615\r\nConnection: close\r\n\r\n");
    // an HTTP/1.0 client has to be told that the connection stays open
    CHECK(serialize(ok, true, true, true) == "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 5\r\nConnection: keep-alive\r\n\r\n");
    const std::string name(300, 'n'), value(5000, 'v'), body(100'000, 'b');
    CHECK(serialize({.headers = {{name, value}, {"A", ""}}, .body = body}, true, false) == "HTTP/1.1 200 OK\r\n" + name + ": " + value + "\r\nA: \r\nContent-Length: 100000\r\n\r\n" + body);
}

void test_parser_mutations() {
    const std::string seed = "POST /x HTTP/1.1\r\nHost: a\r\nContent-Length: 3\r\nConnection: close\r\n\r\n";
    std::mt19937 rng(1);
    for (int i = 0; i < 100'000; ++i) {
        std::string s = seed;
        for (int k = 1 + static_cast<int>(rng() % 4); k > 0; --k) {
            const auto at = rng() % s.size();
            if (rng() % 2) s[at] = static_cast<char>(rng()); else s.erase(at, 1 + rng() % 8);
            if (s.empty()) s = "\r\n";
        }
        (void)http::parse_head(s);
    }
}

Task<http::Response> handle(const http::Request &r) {
    if (r.target == "/throw") throw std::runtime_error("handler failed");
    if (r.target == "/inject") co_return http::Response{.status = 200, .headers = {{"X", "a\r\nEvil: 1"}}};
    co_return http::Response{.body = r.method + " " + r.target + " " + r.body};
}

int open_to(std::uint16_t port);

// Sends the input in pieces of the given size and returns everything the server sends back.
std::string exchange(std::uint16_t port, const std::string &input, std::size_t piece) {
    const int fd = open_to(port);
    for (std::size_t off = 0; off < input.size(); off += piece)
        if (::send(fd, input.data() + off, std::min(piece, input.size() - off), MSG_NOSIGNAL) <= 0) break;
    ::shutdown(fd, SHUT_WR);
    std::string out;
    std::array<char, 4096> buffer;
    for (ssize_t n; (n = ::recv(fd, buffer.data(), buffer.size(), 0)) > 0;) out.append(buffer.data(), static_cast<std::size_t>(n));
    ::close(fd);
    return out;
}

std::size_t count(const std::string &s, const std::string &what) {
    std::size_t n = 0;
    for (auto at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) ++n;
    return n;
}

int open_to(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    CHECK(::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0);
    return fd;
}

// Sends a prefix, then optionally one byte every 20 ms, and returns once the server closes.
void expect_close(std::uint16_t port, const std::string &prefix, bool trickle) {
    const int fd = open_to(port);
    ::send(fd, prefix.data(), prefix.size(), MSG_NOSIGNAL);
    const auto start = Clock::now();
    char byte;
    while (true) {
        const ssize_t n = ::recv(fd, &byte, 1, MSG_DONTWAIT);
        if (n == 0 || (n < 0 && errno != EAGAIN)) break;
        CHECK(Clock::now() - start < std::chrono::seconds(5));
        if (trickle) ::send(fd, "a", 1, MSG_NOSIGNAL);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ::close(fd);
}

void test_timeouts() {
    using namespace std::chrono_literals;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, handle, {.idle = 200ms, .header = 200ms, .body = 200ms, .write = 200ms}));
    std::thread client([&, port = listener.port()] {
        expect_close(port, "", false);
        expect_close(port, "GET / HTTP/1.1\r\nX: ", true);
        expect_close(port, "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 1000\r\n\r\n", true);
        CHECK(exchange(port, "GET /ok HTTP/1.1\r\nHost: x\r\n\r\n", 100).starts_with("HTTP/1.1 200"));
        loop.stop();
    });
    loop.run();
    client.join();
}

// Reads one response with a Content-Length body; returns it, or an empty string on EOF or timeout.
std::string read_response(int fd) {
    timeval tv{.tv_sec = 5, .tv_usec = 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    std::string out;
    char buffer[1024];
    while (true) {
        const auto end = out.find("\r\n\r\n");
        if (end != std::string::npos) {
            const auto at = out.find("Content-Length: ");
            const std::size_t length = at == std::string::npos ? 0 : std::stoul(out.substr(at + 16));
            if (out.size() >= end + 4 + length) return out;
        }
        const ssize_t n = ::recv(fd, buffer, sizeof buffer, 0);
        if (n <= 0) return out;
        out.append(buffer, static_cast<std::size_t>(n));
    }
}

std::string get(int fd) {
    const std::string request = "GET /ok HTTP/1.1\r\nHost: x\r\n\r\n";
    ::send(fd, request.data(), request.size(), MSG_NOSIGNAL);
    return read_response(fd);
}

// Collects what is written to stderr while it lives.
struct CapturedStderr {
    std::FILE *file = std::tmpfile();
    int saved = ::dup(2);
    CapturedStderr() { CHECK(file && saved >= 0 && ::dup2(::fileno(file), 2) == 2); }
    std::string take() {
        std::fflush(stderr);
        ::dup2(saved, 2);
        std::rewind(file);
        std::string out;
        for (int c; (c = std::fgetc(file)) != EOF;) out += static_cast<char>(c);
        std::fclose(file);
        ::close(saved);
        return out;
    }
};

// Takes the request by reference, so it must stay valid after the time limit.
int g_cancelled = 0;

Task<http::Response> slow_handle(const http::Request &r, int &finished) {
    try {
        // A wait for another thread cannot be interrupted, so this one keeps its connection slot until the thread is done.
        if (r.path_view() == "/slow-stubborn")
            co_await ieum::itda::suspend_until([](std::function<void()> done) { std::thread([done] { std::this_thread::sleep_for(std::chrono::milliseconds(400)); done(); }).detach(); });
        else if (r.path_view().starts_with("/slow")) co_await sleep_for(std::chrono::milliseconds(400));
    } catch (const ieum::itda::Cancelled &) {
        ++g_cancelled;
        throw;
    }
    if (r.path_view() == "/quick") co_await sleep_for(std::chrono::milliseconds(10));
    CHECK(r.header("host") == "x");
    if (r.path_view() == "/slow-throw") throw std::runtime_error("too late to matter");
    ++finished;
    co_return http::Response{.body = r.target + " " + r.body};
}

std::string request_for(const std::string &target) { return "GET " + target + " HTTP/1.1\r\nHost: x\r\n\r\n"; }

// Reads until the server closes.
std::string send_and_drain(int fd, const std::string &request) {
    timeval tv{.tv_sec = 5, .tv_usec = 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ::send(fd, request.data(), request.size(), MSG_NOSIGNAL);
    std::string out;
    char buffer[1024];
    for (ssize_t n; (n = ::recv(fd, buffer, sizeof buffer, 0)) > 0;) out.append(buffer, static_cast<std::size_t>(n));
    ::close(fd);
    return out;
}

void test_handler_time_limit() {
    using namespace std::chrono_literals;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    int finished = 0;
    const auto handler = [&finished](const http::Request &r) { return slow_handle(r, finished); };
    loop.spawn(http::serve(loop, listener, handler, {.handler = 100ms}, {.max_connections = 1}));
    CapturedStderr captured;
    std::thread client([&, port = listener.port()] {
        const auto wait_for_slot = [port] { // the slot stays taken while the late handler runs
            for (int i = 0; i < 100; ++i) {
                const auto out = send_and_drain(open_to(port), "GET /quick HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
                if (out.starts_with("HTTP/1.1 200")) return;
                std::this_thread::sleep_for(20ms);
            }
            CHECK(!"the slot was never freed");
        };
        const auto start = Clock::now();
        const auto late = send_and_drain(open_to(port), request_for("/slow-stubborn?q=1"));
        CHECK(late.starts_with("HTTP/1.1 503") && late.find("Connection: close") != std::string::npos);
        CHECK(late.ends_with("\r\n\r\n{\"error\":\"handler timed out\"}\n") && Clock::now() - start < 350ms);
        const auto busy = send_and_drain(open_to(port), "");
        CHECK(busy.starts_with("HTTP/1.1 503") && busy.find("Retry-After") != std::string::npos);
        wait_for_slot();

        const auto chunked = send_and_drain(open_to(port), "POST /slow-chunked HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nab\r\n0\r\n\r\n");
        CHECK(chunked.starts_with("HTTP/1.1 503"));
        wait_for_slot();
        CHECK(send_and_drain(open_to(port), request_for("/slow-throw")).starts_with("HTTP/1.1 503"));
        wait_for_slot();

        const int gone = open_to(port); // leaves before the limit passes
        const std::string request = request_for("/slow-gone");
        ::send(gone, request.data(), request.size(), MSG_NOSIGNAL);
        const linger reset{.l_onoff = 1, .l_linger = 0};
        ::setsockopt(gone, SOL_SOCKET, SO_LINGER, &reset, sizeof reset);
        std::this_thread::sleep_for(20ms);
        ::close(gone);
        wait_for_slot();

        const auto kept = send_and_drain(open_to(port), request_for("/quick") + "POST /b HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\nConnection: close\r\n\r\nhi");
        CHECK(count(kept, "HTTP/1.1 200") == 2 && kept.find("/b hi") != std::string::npos);
        loop.stop();
    });
    loop.run();
    client.join();
    const auto log = captured.take();
    CHECK(log.find("itda: handler timed out: GET /slow-stubborn\n") != std::string::npos);
    CHECK(log.find("itda: handler timed out: POST /slow-chunked\n") != std::string::npos);
    CHECK(count(log, "handler timed out") == 4);
    CHECK(finished >= 5 && g_cancelled == 4); // the quick ones finished, every late one was cancelled
}

// A handler over its limit is cancelled: what it waits on throws, through the tasks it awaits, while a task it spawned goes on.
struct Seen { int cancelled = 0, after = 0, spawned = 0; };

Task<> detached_work(ieum::itda::State<Seen> seen) {
    co_await sleep_for(std::chrono::milliseconds(150));
    ++seen->spawned;
}

Task<> nested_wait(int fd) { co_await EventLoop::current().readable(fd); }

Task<http::Response> cancel_me(http::Request request, ieum::itda::State<Seen> seen, int fd) {
    EventLoop::current().spawn(detached_work(seen));
    const std::string kind = request.query("kind", "");
    try {
        if (kind == "sleep") co_await sleep_for(std::chrono::seconds(30));
        if (kind == "read") co_await nested_wait(fd);
        if (kind == "fetch") co_await http::get(request.query("url", ""));
        if (kind == "spin") while (true) co_await sleep_for(std::chrono::milliseconds(1));
    } catch (const ieum::itda::Cancelled &) { ++seen->cancelled; }
    try { co_await sleep_for(std::chrono::milliseconds(1)); } catch (const ieum::itda::Cancelled &) { ++seen->after; } // every later wait throws too
    co_return http::Response::text("late");
}

void test_cancellation() {
    using namespace std::chrono_literals;
    ieum::itda::State<Seen> seen;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0), silent(loop, "127.0.0.1", 0);
    int quiet[2];
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, quiet) == 0);
    http::Router router;
    router.get("/", cancel_me, seen, quiet[0]);
    loop.spawn(http::serve(loop, listener, router, {.handler = 50ms}));
    CapturedStderr captured;
    std::thread client([&, port = listener.port(), other = silent.port()] {
        for (const std::string &kind : {std::string("sleep"), std::string("read"), "fetch&url=http://127.0.0.1:" + std::to_string(other) + "/", std::string("spin")})
            CHECK(send_and_drain(open_to(port), request_for("/?kind=" + kind)).starts_with("HTTP/1.1 503"));
        std::this_thread::sleep_for(300ms);
        loop.stop();
    });
    loop.run();
    client.join();
    ::close(quiet[0]);
    ::close(quiet[1]);
    CHECK(seen->cancelled == 4 && seen->after == 4 && seen->spawned == 4);
}

// A 500 says why on stderr; other answers and clients that leave do not.
Task<http::Response> read_then_throw(http::Body body) {
    while (co_await body.next()) {}
    throw std::runtime_error("after the body");
}

void test_failure_log() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.use([](const http::Request &r) -> std::optional<http::Response> {
        if (r.path() == "/ws") throw std::runtime_error("no handshake");
        return std::nullopt;
    });
    router.get("/boom", []() -> http::Response { throw std::runtime_error("broken\r\nitda: forged"); });
    router.get("/odd", []() -> http::Response { throw 7; });
    router.get("/header", [] { return http::Response{.headers = {{"X", "a\nb"}}}; });
    router.get("/missing", []() -> http::Response { throw http::Error(404, "expected"); });
    router.post("/upload", read_then_throw);
    router.websocket("/ws", [](http::WebSocket) -> Task<> { co_return; });
    loop.spawn(http::serve(loop, listener, router));
    CapturedStderr captured;
    std::thread client([&, port = listener.port()] {
        const std::string url = "http://127.0.0.1:" + std::to_string(port);
        for (const char *path : {"/boom?key=secret", "/odd", "/header"}) CHECK(send_and_drain(open_to(port), request_for(path)).starts_with("HTTP/1.1 500"));
        CHECK(send_and_drain(open_to(port), "GET /missing HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n").starts_with("HTTP/1.1 404"));
        CHECK(send_and_drain(open_to(port), "POST /upload HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\n\r\nhi").starts_with("HTTP/1.1 500"));
        const int gone = open_to(port); // leaves in the middle of its body: nothing is sent, so nothing is logged
        const std::string half = "POST /upload HTTP/1.1\r\nHost: x\r\nContent-Length: 9\r\n\r\nhi";
        ::send(gone, half.data(), half.size(), MSG_NOSIGNAL);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        ::close(gone);
        CHECK(send_and_drain(open_to(port), "GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                                            "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n").starts_with("HTTP/1.1 500"));
        CHECK(block_on(http::get(url + "/boom", {.http2 = true})).status == 500);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        loop.stop();
    });
    loop.run();
    client.join();
    const auto log = captured.take();
    CHECK(count(log, "itda: 500 GET /boom: broken  itda: forged\n") == 2); // HTTP/1.1 and HTTP/2, without the query
    CHECK(log.find("itda: 500 GET /odd: unknown exception\n") != std::string::npos);
    CHECK(log.find("itda: 500 GET /header: the response has a status or header that cannot be sent\n") != std::string::npos);
    CHECK(log.find("itda: 500 POST /upload: after the body\n") != std::string::npos);
    CHECK(log.find("itda: 500 GET /ws: no handshake\n") != std::string::npos);
    CHECK(count(log, "itda: 500 ") == 6 && log.find("secret") == std::string::npos);
}

// Zero means no limit, and a handler that blocks without suspending is not covered.
void test_handler_without_time_limit() {
    using namespace std::chrono_literals;
    for (const auto limit : {0ms, 50ms}) {
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        int finished = 0;
        http::Router router;
        router.get("/slow", slow_handle, std::ref(finished));
        router.get("/block", [] { std::this_thread::sleep_for(150ms); return http::Response::text("done"); });
        loop.spawn(http::serve(loop, listener, router, {.handler = limit}));
        std::thread client([&, port = listener.port()] {
            const std::string target = limit == 0ms ? "/slow" : "/block";
            const int fd = open_to(port);
            const std::string request = request_for(target);
            ::send(fd, request.data(), request.size(), MSG_NOSIGNAL);
            CHECK(read_response(fd).starts_with("HTTP/1.1 200"));
            ::close(fd);
            loop.stop();
        });
        loop.run();
        client.join();
    }
}

void test_connection_limit() {
    using namespace std::chrono_literals;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, handle, {}, {.max_connections = 2}));
    std::thread client([&, port = listener.port()] {
        const int a = open_to(port), b = open_to(port);
        CHECK(get(a).starts_with("HTTP/1.1 200") && get(b).starts_with("HTTP/1.1 200"));
        for (int i = 0; i < 2; ++i) {
            const int extra = open_to(port);
            const auto busy = read_response(extra);
            CHECK(busy.starts_with("HTTP/1.1 503") && busy.find("Retry-After: 1") != std::string::npos);
            ::close(extra);
        }
        ::close(a); // a slot frees up once the server notices the close
        bool served = false;
        for (int i = 0; i < 50 && !served; ++i) {
            const int again = open_to(port);
            served = get(again).starts_with("HTTP/1.1 200");
            ::close(again);
            if (!served) std::this_thread::sleep_for(50ms);
        }
        CHECK(served);
        ::close(b);
        loop.stop();
    });
    loop.run();
    client.join();
}

// The server runs out of fds while clients in another process keep connecting; it must back off and recover.
void test_accept_recovers_from_fd_exhaustion() {
    constexpr int clients = 20, early = 6;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    const auto port = listener.port();
    const pid_t child = ::fork();
    CHECK(child >= 0);
    if (child == 0) {
        auto fail = [](const char *what, int index) { std::fprintf(stderr, "child: %s (connection %d)\n", what, index); ::_exit(1); };
        std::vector<int> fds;
        for (int i = 0; i < clients; ++i) fds.push_back(open_to(port));
        for (int i = 0; i < early; ++i) if (!get(fds[i]).starts_with("HTTP/1.1 200")) fail("early request", i);
        for (int i = 0; i < early; ++i) ::close(fds[i]); // frees fds in the server
        for (int i = early; i < clients; ++i) {
            if (!get(fds[i]).starts_with("HTTP/1.1 200")) fail("request after exhaustion", i);
            ::close(fds[i]); // keeps the server within its fd limit so waiting connections can be accepted
        }
        ::_exit(0);
    }
    int status = -1;
    std::thread waiter([&] { ::waitpid(child, &status, 0); loop.stop(); });
    loop.spawn(http::serve(loop, listener, handle, {}, {.max_connections = 1000, .accept_backoff = std::chrono::milliseconds(20)}));
    rlimit original{};
    ::getrlimit(RLIMIT_NOFILE, &original);
    std::size_t open_fds = 0;
    for (const auto &entry : std::filesystem::directory_iterator("/proc/self/fd")) { (void)entry; ++open_fds; }
    rlimit lowered = original;
    lowered.rlim_cur = open_fds + 10;
    CHECK(::setrlimit(RLIMIT_NOFILE, &lowered) == 0);
    loop.run();
    ::setrlimit(RLIMIT_NOFILE, &original);
    waiter.join();
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

// Destroying the loop while sessions wait (with and without deadlines) must not touch freed awaiters.
void test_destroy_loop_with_waiting_sessions() {
    using namespace std::chrono_literals;
    for (const bool with_deadlines : {true, false}) {
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        const http::Timeouts timeouts = with_deadlines ? http::Timeouts{} : http::Timeouts{.idle = 1'000'000h, .header = 1'000'000h, .body = 1'000'000h, .write = 1'000'000h};
        loop.spawn(http::serve(loop, listener, handle, timeouts));
        std::thread client([&, port = listener.port()] {
            const int idle = open_to(port);
            const int half = open_to(port);
            ::send(half, "GET / HTT", 9, MSG_NOSIGNAL);
            std::this_thread::sleep_for(150ms);
            loop.stop();
            std::this_thread::sleep_for(100ms);
            ::close(idle);
            ::close(half);
        });
        loop.run();
        client.join();
    } // the loop is destroyed here with both sessions still waiting
}

void test_chunked_server() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, handle));
    std::thread client([&, port = listener.port()] {
        const std::string head = "POST /c HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n";
        for (const std::size_t piece : {std::size_t{1}, std::size_t{7}, std::size_t{4096}}) {
            const auto out = exchange(port, head + "5;x=y\r\nhello\r\n6\r\n world\r\n0\r\nT: v\r\n\r\n", piece);
            CHECK(out.starts_with("HTTP/1.1 200 OK") && out.ends_with("POST /c hello world"));
        }
        const auto pipelined = exchange(port, head + "3\r\nabc\r\n0\r\n\r\nGET /next HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", 5);
        CHECK(count(pipelined, "HTTP/1.1 200 OK") == 2 && pipelined.find("POST /c abc") != std::string::npos && pipelined.ends_with("GET /next "));
        const std::pair<std::string, const char *> bad[] = {
            {head + "zz\r\nabc\r\n", "HTTP/1.1 400"}, {head + "3\r\nabcXX0\r\n\r\n", "HTTP/1.1 400"}, {head + "200000\r\n", "HTTP/1.1 413"},
            {"POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\nContent-Length: 3\r\n\r\n3\r\nabc\r\n0\r\n\r\n", "HTTP/1.1 400"},
            {"POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: gzip\r\n\r\n", "HTTP/1.1 501"}};
        for (const auto &[input, status] : bad) CHECK(exchange(port, input, 100).starts_with(status));
        CHECK(exchange(port, head + "5\r\nhel", 100).empty()); // truncated body: the connection just closes
        loop.stop();
    });
    loop.run();
    client.join();
}

// Sends one request and returns once reply bytes arrive, then hangs up: for bodies that never end.
std::string first_bytes(std::uint16_t port, const std::string &request) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    CHECK(fd >= 0 && ::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0);
    CHECK(::send(fd, request.data(), request.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(request.size()));
    char buffer[256];
    const auto n = ::recv(fd, buffer, sizeof buffer, 0);
    ::close(fd);
    return n > 0 ? std::string(buffer, static_cast<std::size_t>(n)) : std::string();
}

// As first_bytes, but the FIN goes out before the close, so the server's next send fails with EPIPE, which can raise SIGPIPE.
void hang_up(std::uint16_t port, const std::string &request) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    CHECK(fd >= 0 && ::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0);
    CHECK(::send(fd, request.data(), request.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(request.size()));
    char byte;
    CHECK(::recv(fd, &byte, 1, 0) == 1);
    ::shutdown(fd, SHUT_WR);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ::close(fd);
}

http::Response count_to_three() {
    return http::Response::stream("text/plain", [n = 0]() mutable -> std::optional<std::string> {
        if (n == 3) return std::nullopt;
        return std::to_string(++n);
    });
}

void test_streaming_and_files() {
    namespace fs = std::filesystem;
    const auto base = fs::temp_directory_path() / ("itda-files-" + std::to_string(::getpid()));
    fs::create_directories(base / "public" / "sub");
    const std::string big(300'000, 'x');
    const auto write = [](const fs::path &path, const std::string &text) {
        std::FILE *file = std::fopen(path.c_str(), "wb");
        CHECK(file && std::fwrite(text.data(), 1, text.size(), file) == text.size());
        std::fclose(file);
    };
    write(base / "secret.txt", "secret");
    write(base / "public" / "big.bin", big);
    write(base / "public" / "sub" / "index.html", "<p>sub</p>");
    write(base / "public" / "empty.txt", "");
    std::string huge(8 * 1024 * 1024 + 7, '\0'); // more than the socket buffers hold, and not a whole number of pieces
    for (std::size_t i = 0; i < huge.size(); ++i) huge[i] = static_cast<char>(i * 2654435761u >> 13);
    write(base / "public" / "huge.bin", huge);
    fs::create_symlink(base / "secret.txt", base / "public" / "link.txt");

    http::Router router;
    router.get("/count", [](http::Request) { return count_to_three(); })
          .get("/later", [](http::Request) {
              return http::Response::stream("text/plain", [done = false]() mutable -> Task<std::optional<std::string>> {
                  if (done) co_return std::nullopt;
                  done = true;
                  co_await ieum::itda::sleep_for(std::chrono::milliseconds(5));
                  co_return "later";
              });
          })
          .get("/endless", [](http::Request) { return http::Response::stream("text/plain", []() -> std::optional<std::string> { return std::string(1024, 'e'); }); })
          .get("/broken", [](http::Request) {
              return http::Response::stream("text/plain", [n = 0]() mutable -> std::optional<std::string> {
                  if (n++ == 0) return "part";
                  throw std::runtime_error("boom");
              });
          })
          .files("/static", (base / "public").string())
          .files("/cached", (base / "public").string(), "max-age=60");
    CHECK_THROWS(router.files("/y", (base / "public").string(), "a\r\nb"));
    CHECK_THROWS(router.files("/x", (base / "missing").string()));

    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router)));
    std::thread client([&, port = listener.port()] {
        const auto ask = [port](const std::string &line) { return exchange(port, line + "\r\nHost: x\r\nConnection: close\r\n\r\n", 100); };
        const auto chunked = ask("GET /count HTTP/1.1");
        CHECK(chunked.find("Transfer-Encoding: chunked\r\n") != std::string::npos && chunked.ends_with("\r\n\r\n1\r\n1\r\n1\r\n2\r\n1\r\n3\r\n0\r\n\r\n"));
        const auto old = exchange(port, "GET /count HTTP/1.0\r\nConnection: keep-alive\r\n\r\n", 100);
        CHECK(old.find("chunked") == std::string::npos && old.find("Connection: close") != std::string::npos && old.ends_with("\r\n\r\n123"));
        CHECK(ask("HEAD /count HTTP/1.1").ends_with("\r\n\r\n"));
        const auto two = exchange(port, "GET /count HTTP/1.1\r\nHost: x\r\n\r\nGET /later HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", 100);
        CHECK(count(two, "HTTP/1.1 200 OK") == 2 && two.ends_with("5\r\nlater\r\n0\r\n\r\n"));
        const auto broken = ask("GET /broken HTTP/1.1");
        CHECK(broken.ends_with("4\r\npart\r\n")); // no last chunk, so the client can tell it is incomplete
        std::thread endless([port] { CHECK(first_bytes(port, "GET /endless HTTP/1.1\r\nHost: x\r\n\r\n").starts_with("HTTP/1.1 200")); });
        CHECK(ask("GET /count HTTP/1.1").starts_with("HTTP/1.1 200")); // the endless body does not hog the loop
        endless.join();

        const auto file = ask("GET /static/big.bin HTTP/1.1");
        CHECK(file.find("Content-Length: 300000\r\n") != std::string::npos && file.find("application/octet-stream") != std::string::npos);
        CHECK(file.substr(file.find("\r\n\r\n") + 4) == big);
        CHECK(ask("HEAD /static/big.bin HTTP/1.1").ends_with("\r\n\r\n"));
        const auto twice = exchange(port, "GET /static/huge.bin HTTP/1.1\r\nHost: x\r\n\r\nGET /static/big.bin HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", 100);
        const auto start = twice.find("\r\n\r\n") + 4;
        CHECK(twice.substr(start, huge.size()) == huge && twice.substr(start + huge.size()).starts_with("HTTP/1.1 200") && twice.ends_with(big));
        for (int i = 0; i < 5; ++i) hang_up(port, "GET /static/huge.bin HTTP/1.1\r\nHost: x\r\n\r\n"); // leaving mid-file raises no SIGPIPE
        CHECK(ask("GET /count HTTP/1.1").starts_with("HTTP/1.1 200"));
        const auto index = ask("GET /static/sub HTTP/1.1");
        CHECK(index.find("text/html") != std::string::npos && index.ends_with("<p>sub</p>"));
        CHECK(ask("GET /static/empty.txt HTTP/1.1").find("Content-Length: 0\r\n") != std::string::npos);

        // Range and the validators.
        const auto field = [](const std::string &reply, const std::string &name) {
            const auto at = reply.find("\r\n" + name + ": ");
            return at == std::string::npos ? std::string() : reply.substr(at + name.size() + 4, reply.find("\r\n", at + 2) - at - name.size() - 4);
        };
        const auto body = [](const std::string &reply) { return reply.substr(reply.find("\r\n\r\n") + 4); };
        const std::string tag = field(file, "ETag"), when = field(file, "Last-Modified");
        CHECK(!tag.empty() && when.ends_with(" GMT") && field(file, "Accept-Ranges") == "bytes");
        for (const auto &header : {"If-None-Match: " + tag, "If-None-Match: \"no\", W/" + tag, std::string("If-None-Match: *"), "If-Modified-Since: " + when}) {
            const auto reply = ask("GET /static/big.bin HTTP/1.1\r\n" + header);
            CHECK(reply.starts_with("HTTP/1.1 304") && body(reply).empty() && reply.find("Content-Length") == std::string::npos && field(reply, "ETag") == tag);
        }
        for (const auto &header : {std::string("If-None-Match: \"no\""), std::string("If-Modified-Since: Sun, 06 Nov 1994 08:49:37 GMT"), std::string("If-Modified-Since: junk")})
            CHECK(ask("GET /static/big.bin HTTP/1.1\r\n" + header).starts_with("HTTP/1.1 200"));
        const auto part = [&](const std::string &range) { return ask("GET /static/huge.bin HTTP/1.1\r\nRange: " + range); };
        const std::size_t n = huge.size();
        const std::string total = std::to_string(n);
        for (const auto &[range, first, size] : {std::tuple<std::string, std::size_t, std::size_t>{"bytes=0-9", 0, 10}, {"bytes=5-5", 5, 1}, {"bytes=100-300000", 100, 299901},
                                                 {"bytes=-7", n - 7, 7}, {"bytes=" + std::to_string(n - 3) + "-", n - 3, 3}, {"bytes=8000000-99999999", 8000000, n - 8000000}}) {
            const auto reply = part(range);
            CHECK(reply.starts_with("HTTP/1.1 206") && body(reply) == huge.substr(first, size));
            CHECK(field(reply, "Content-Range") == "bytes " + std::to_string(first) + "-" + std::to_string(first + size - 1) + "/" + total);
        }
        for (const auto &range : {"bytes=" + total + "-", std::string("bytes=-0")}) {
            const auto reply = part(range);
            CHECK(reply.starts_with("HTTP/1.1 416") && field(reply, "Content-Range") == "bytes */" + total);
        }
        for (const char *range : {"bytes=0-,0-", "bytes=0-1,x", "bytes=0-0,1-1,2-2,3-3,4-4,5-5,6-6,7-7,8-8,9-9,10-10,11-11,12-12,13-13,14-14,15-15,16-16", "bytes=9-1", "bytes=a-", "bytes=", "bytes=-", "items=0-1", "bytes=99999999999999999999999-"})
            CHECK(part(range).starts_with("HTTP/1.1 200"));
        {
            const auto reply = part("bytes=0-2, " + total + "-, 100-100103,-4"); // the second is past the end and dropped
            const std::string type = field(reply, "Content-Type");
            CHECK(reply.starts_with("HTTP/1.1 206") && type.starts_with("multipart/byteranges; boundary="));
            const std::string mark = "--" + type.substr(type.find('=') + 1);
            const auto one = [&](std::size_t first, std::size_t size) {
                return mark + "\r\nContent-Type: application/octet-stream\r\nContent-Range: bytes " + std::to_string(first) + "-" + std::to_string(first + size - 1) + "/" + total + "\r\n\r\n" + huge.substr(first, size) + "\r\n";
            };
            CHECK(body(reply) == one(0, 3) + one(100, 100004) + one(n - 4, 4) + mark + "--\r\n");
            CHECK(field(reply, "Content-Length") == std::to_string(body(reply).size()));
        }
        const auto forget = [&] { // out of the page cache, so that the reads go to another thread
            const int fd = ::open((base / "public" / "huge.bin").c_str(), O_RDONLY);
            CHECK(fd >= 0 && ::fsync(fd) == 0 && ::posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) == 0);
            ::close(fd);
        };
        forget();
        CHECK(body(ask("GET /static/huge.bin HTTP/1.1")) == huge); // sendfile
        forget();
        CHECK(body(part("bytes=100-200099")) == huge.substr(100, 200000));
        forget();
        CHECK(body(part("bytes=0-99999,500000-599999")).find(huge.substr(500000, 100000)) != std::string::npos);
        CHECK(field(file, "Cache-Control").empty());
        const auto cached = ask("GET /cached/big.bin HTTP/1.1");
        CHECK(field(cached, "Cache-Control") == "max-age=60" && field(ask("GET /cached/big.bin HTTP/1.1\r\nIf-None-Match: *"), "Cache-Control") == "max-age=60");
        CHECK(ask("GET /static/big.bin HTTP/1.1\r\nRange: bytes=0-1\r\nIf-Range: " + tag).starts_with("HTTP/1.1 206"));
        CHECK(ask("GET /static/big.bin HTTP/1.1\r\nRange: bytes=0-1\r\nIf-Range: \"old\"").starts_with("HTTP/1.1 200"));
        CHECK(ask("HEAD /static/big.bin HTTP/1.1\r\nRange: bytes=0-1").starts_with("HTTP/1.1 200"));
        for (const char *path : {"/static/none", "/static/../secret.txt", "/static/%2e%2e/secret.txt", "/static/..%2fsecret.txt",
                                 "/static/link.txt", "/static//etc/passwd", "/static/%2fetc%2fpasswd", "/static/sub%00", "/static"}) {
            const auto reply = ask("GET " + std::string(path) + " HTTP/1.1");
            CHECK(reply.starts_with("HTTP/1.1 404") && reply.find("secret\n") == std::string::npos && !reply.ends_with("secret"));
        }
        loop.stop();
    });
    loop.run();
    client.join();
    fs::remove_all(base);
}

void test_server() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, handle));
    std::thread client([&, port = listener.port()] {
        const std::string two = "POST /a HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\n\r\nabcGET /b HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
        for (std::size_t piece : {std::size_t{1}, two.size()}) {
            const auto out = exchange(port, two, piece);
            CHECK(count(out, "HTTP/1.1 200 OK") == 2 && out.find("POST /a abc") != std::string::npos && out.ends_with("GET /b "));
        }
        const auto head = exchange(port, "HEAD /h HTTP/1.1\r\nHost: x\r\n\r\n", 100);
        CHECK(head.find("Content-Length: 8\r\n") != std::string::npos && head.ends_with("\r\n\r\n"));
        CHECK(exchange(port, "bad\r\n\r\n", 100).starts_with("HTTP/1.1 400"));
        CHECK(exchange(port, std::string(http::max_head_size + 1, 'a'), 65536).starts_with("HTTP/1.1 431"));
        CHECK(exchange(port, "GET /throw HTTP/1.1\r\nHost: x\r\n\r\n", 100).starts_with("HTTP/1.1 500"));
        const auto injected = exchange(port, "GET /inject HTTP/1.1\r\nHost: x\r\n\r\n", 100);
        CHECK(injected.starts_with("HTTP/1.1 500") && injected.find("Evil") == std::string::npos);
        CHECK(exchange(port, "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 9\r\n\r\nabc", 100).empty());
        loop.stop();
    });
    loop.run();
    client.join();
}

http::Request make_request(std::string method, std::string target) { return http::Request{.method = std::move(method), .target = std::move(target)}; }

void test_response_helpers() {
    const auto t = http::Response::text("hi", 201);
    CHECK(t.status == 201 && t.body == "hi" && t.headers.size() == 1 && t.headers[0].value == "text/plain; charset=utf-8");
    CHECK(http::Response::json("{}").headers[0].value == "application/json");
    CHECK(http::Response::html("<p>").headers[0].value.starts_with("text/html"));
    const auto js = http::Response::json(Json{{"a", 1}, {"b", Json::array({true})}}, 201);
    CHECK(js.status == 201 && js.body == "{\"a\":1,\"b\":[true]}\n" && js.header("content-type") == "application/json");
    CHECK(http::Response::json("{}").body == "{}" && http::Response::json(std::string("[1]")).body == "[1]" && http::Response::json(Json::object()).body == "{}\n");
    auto with_body = make_request("POST", "/j");
    with_body.body = R"({"name":"amy","n":[1,2]})";
    CHECK(with_body.json()["name"].as_string() == "amy" && with_body.json()["n"].size() == 2);
    with_body.body = "not json";
    CHECK_THROWS(with_body.json());
    const auto r = http::Response::redirect("/x");
    CHECK(r.status == 302 && r.headers[0].name == "Location" && r.headers[0].value == "/x" && r.body.empty());
    CHECK(make_request("GET", "/a/b?x=1").path() == "/a/b");
    const auto q = make_request("GET", "/s?name=a%20b&flag&plus=1+2&empty=&bad=%zz&n=%41");
    CHECK(q.query("name") == "a b" && q.has_query("flag") && q.query("flag") == "" && q.query("plus") == "1 2");
    CHECK(q.query("empty", "x") == "" && q.query("missing", "dflt") == "dflt" && !q.has_query("missing") && q.query("bad") == "%zz" && q.query("n") == "A");
    CHECK(!make_request("GET", "/s").has_query("a") && make_request("GET", "/s?").query("a", "d") == "d");
    CHECK(http::url_decode("a%2Fb+c") == "a/b+c" && http::url_decode("a+b", true) == "a b" && http::url_decode("%4") == "%4" && http::url_decode("%") == "%");
    const auto parsed = http::parse_head("GET / HTTP/1.1\r\nHost: x\r\nX-A: 1\r\n\r\n");
    CHECK(parsed.request.header("x-a") == "1" && parsed.request.header("none", "d") == "d" && parsed.request.has_header("HOST") && !parsed.request.has_header("y"));
}

http::Response greet(http::Request request, std::string greeting) { return http::Response::text(greeting + " " + request.param("name")); }
Task<http::Response> bump(http::Request, std::shared_ptr<int> counter, int step) {
    co_await ieum::itda::sleep_for(std::chrono::milliseconds(1));
    co_return http::Response::text(std::to_string(*counter += step));
}
// The request taken by reference must still be there after the handler suspends.
Task<http::Response> echo_later(const http::Request &request, std::string greeting) {
    co_await ieum::itda::sleep_for(std::chrono::milliseconds(1));
    co_return http::Response::text(greeting + " " + request.header("x-name"));
}
Task<> check_bound_arguments() {
    auto counter = std::make_shared<int>(0);
    http::Router router;
    router.get("/greet/:name", greet, std::string("hello")).post("/bump", bump, counter, 2);
    for (int i = 0; i < 2; ++i) { // the stored arguments survive each call
        const auto greeting = co_await router(make_request("GET", "/greet/amy"));
        CHECK(greeting.body == "hello amy");
    }
    co_await router(make_request("POST", "/bump"));
    const auto bumped = co_await router(make_request("POST", "/bump"));
    CHECK(bumped.body == "4" && *counter == 4);
    router.get("/later", echo_later, std::string("hi"));
    auto named = make_request("GET", "/later");
    named.headers.push_back({"X-Name", "a name long enough to be on the heap"});
    CHECK((co_await router(std::move(named))).body == "hi a name long enough to be on the heap");
}

http::Response no_arguments() { return http::Response::text("none"); }
http::Response only_state(std::string state) { return http::Response::text(state); }
http::Response show(http::Request request) {
    if (request.param_int("id") == 7) throw http::Error(404, "no such item");
    return http::Response::text(std::to_string(request.param_int("id") + request.query_int("add", 1)));
}
http::Response parse_body(http::Request request) { return http::Response::json(request.json()); }

struct Counter { int value = 0; };
http::Response count_up(ieum::itda::State<Counter> counter) { return http::Response::text(std::to_string(++counter->value)); }

struct Named {
    Named() = default;
    explicit Named(std::string name, int size = 1) : name(std::move(name)), size(size) {}
    std::string name;
    int size = 0;
};
struct Pair { std::string first; int second = 0; };

void test_state_arguments() {
    using ieum::itda::State;
    State<Named> named("board.db");
    CHECK(named->name == "board.db" && named->size == 1);
    const State<Named> both("a", 2);
    CHECK(both->name == "a" && both->size == 2);
    const State<Pair> aggregate("x", 3);
    CHECK(aggregate->first == "x" && aggregate->second == 3);
    State<Named> copy(named); // a non-const State is still copied, not passed to T
    const State<Named> other(both);
    CHECK(&*copy == &*named && &*other == &*both);
    static_assert(!std::is_convertible_v<const char *, State<Named>>);
    static_assert(!std::is_constructible_v<State<Named>, int>);
}

void test_state() {
    static_assert(std::is_same_v<ieum::itda::Async<>, ieum::itda::Task<>>);
    ieum::itda::State<Counter> counter;
    ieum::itda::State<Counter> copy = std::move(counter); // a moved-from handle stays usable
    CHECK(&*copy == &*counter);

    http::Router router;
    router.get("/count", count_up, counter);
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router)));
    std::thread client([&, port = listener.port()] {
        const std::string request = "GET /count HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
        CHECK(exchange(port, request, 100).ends_with("1"));
        CHECK(exchange(port, request, 100).ends_with("2"));
        loop.stop();
    });
    loop.run();
    client.join();
    CHECK(counter->value == 2); // every request changed the one object
}

void test_form() {
    http::Request request;
    request.headers = {{"Content-Type", "Application/X-WWW-Form-Urlencoded; charset=UTF-8"}};
    request.body = "name=kim+min&pass=a%26b%3Dc%25&empty=&flag&name=second&k%65y=%ED%95%9C&bad=%zz";
    CHECK(request.form("name") == "kim min" && request.form("pass") == "a&b=c%");
    CHECK(request.has_form("empty") && request.form("empty", "x").empty() && request.has_form("flag"));
    CHECK(request.form("key") == "\xed\x95\x9c" && request.form("bad") == "%zz");
    CHECK(!request.has_form("none") && request.form("none", "x") == "x");
    CHECK(!request.has_query("name")); // the body is not the query
    for (const char *type : {"text/plain", "application/x-www-form-urlencoded-not", ""}) {
        request.headers = {{"Content-Type", type}};
        CHECK(!request.has_form("name") && request.form("name", "x") == "x");
    }
    request.headers.clear();
    CHECK(!request.has_form("name"));
}

// use(prefix, f): only there, and no other spelling of a path gets round it.
Task<http::Response> mark(http::Request request, http::Next next) {
    auto response = co_await next(std::move(request));
    response.headers.push_back({"X-Marked", "yes"});
    co_return response;
}

void test_path_middleware() {
    const auto root = std::filesystem::temp_directory_path() / ("itda-prefix-" + std::to_string(::getpid()));
    std::filesystem::create_directories(root / "private");
    std::ofstream(root / "private" / "key.txt") << "secret";
    std::ofstream(root / "open.txt") << "open";
    const auto deny = [](http::Request r) -> std::optional<http::Response> {
        if (r.has_header("x-pass")) return std::nullopt;
        return http::Response::text("denied", 401);
    };
    const auto ok = [](http::Request) { return http::Response::text("ok"); };
    http::Router router;
    router.use("/static/private", deny);
    router.use("/admin/", deny).use("/api", mark).use("/api/secret", deny);
    router.get("/admin", ok).get("/admin/:page", ok).get("/administrator", ok).get("/api/open", ok).get("/api/secret", ok).get("/other", ok);
    router.websocket("/admin/live", [](http::WebSocket) -> Task<> { co_return; });
    router.files("/static", root.string());
    for (const char *bad : {"admin", "", "/a/:id", "/a/*rest", "/a?x", "/a//b", "/a/../b", "/a%20b"}) {
        bool refused = false;
        try { router.use(bad, deny); } catch (const std::invalid_argument &) { refused = true; }
        CHECK(refused);
    }

    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router)));
    std::thread client([&, port = listener.port()] {
        const auto ask = [port](const std::string &target, const std::string &fields = "") {
            return send_and_drain(open_to(port), "GET " + target + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n" + fields + "\r\n");
        };
        for (const char *path : {"/admin", "/admin/", "/admin/users", "/admin/users?x=1", "/admin/..", "/%61dmin", "//admin", "/x/../admin", "/admin%2Fusers",
                                 "/static/private/key.txt", "/static/%70rivate/key.txt", "/static//private/key.txt", "/static/./private/key.txt",
                                 "/static/x/../private/key.txt", "/static/%2e%2e/static/private/key.txt", "/static%2Fprivate/key.txt", "/static/private%2Fkey.txt"}) {
            const auto reply = ask(path);
            CHECK(reply.starts_with("HTTP/1.1 401") && reply.find("secret") == std::string::npos);
        }
        CHECK(ask("/administrator").ends_with("ok") && ask("/other").ends_with("ok") && ask("/static/open.txt").ends_with("open"));
        CHECK(ask("/static/private/key.txt", "X-Pass: 1\r\n").ends_with("secret"));
        // A middleware around the rest, then a gate further in.
        CHECK(ask("/api/open").find("X-Marked: yes") != std::string::npos && ask("/other").find("X-Marked") == std::string::npos);
        const auto inner = ask("/api/secret");
        CHECK(inner.starts_with("HTTP/1.1 401") && inner.find("X-Marked: yes") != std::string::npos);
        CHECK(ask("/api/secret", "X-Pass: 1\r\n").ends_with("ok"));
        CHECK(ask("/admin/live", "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n").starts_with("HTTP/1.1 401"));
        loop.stop();
    });
    loop.run();
    client.join();
    std::filesystem::remove_all(root);
}

void test_route_method() {
    const auto name = [](const char *text) { return [text](http::Request) { return http::Response{.headers = {{"X-Route", text}}}; }; };
    http::Router router;
    router.get("/a", name("get")).route("OPTIONS", "/a", name("options")).route("PROPFIND", "/a", name("propfind"));
    router.get("/h", name("get")).route("HEAD", "/h", name("head"));
    router.get("/*rest", name("rest")).route("HEAD", "/*rest", name("rest-head"));
    for (const char *bad : {"", "get", "Options", "GE T", "GET\r\n"}) {
        bool refused = false;
        try { router.route(bad, "/x", name("x")); } catch (const std::invalid_argument &) { refused = true; }
        CHECK(refused);
    }

    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router)));
    std::thread client([&, port = listener.port()] {
        const auto ask = [port](const std::string &line) { return send_and_drain(open_to(port), line + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n"); };
        const auto answered = [&](const std::string &line, const std::string &route) { return ask(line).find("X-Route: " + route + "\r\n") != std::string::npos; };
        CHECK(answered("GET /a", "get") && answered("HEAD /a", "get") && answered("OPTIONS /a", "options") && answered("PROPFIND /a", "propfind"));
        CHECK(answered("GET /h", "get") && answered("HEAD /h", "head"));
        CHECK(answered("GET /other", "rest") && answered("HEAD /other", "rest-head"));
        const std::string refused = ask("DELETE /a");
        CHECK(refused.starts_with("HTTP/1.1 405") && refused.find("Allow: GET, OPTIONS, PROPFIND, HEAD\r\n") != std::string::npos);
        loop.stop();
    });
    loop.run();
    client.join();
}

void test_helpers() {
    CHECK(ieum::itda::attempt([] { return 5; }) == 5);
    CHECK(!ieum::itda::attempt([] { return std::stoi("x"); }));
    CHECK(ieum::itda::attempt([] {}) && !ieum::itda::attempt([] { throw std::runtime_error("no"); }));

    http::Router router;
    router.get("/none", no_arguments).get("/state", only_state, std::string("kept")).get("/items/:id", show).post("/json", parse_body);
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router)));
    std::thread client([&, port = listener.port()] {
        const auto ask = [port](const std::string &line) { return exchange(port, line + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", 100); };
        CHECK(ask("GET /none").ends_with("none") && ask("GET /state").ends_with("kept"));
        CHECK(ask("GET /items/41").ends_with("42") && ask("GET /items/41?add=-1").ends_with("40"));
        for (const char *line : {"GET /items/abc", "GET /items/1x", "GET /items/99999999999999999999", "GET /items/1?add=", "GET /items/1?add=z"})
            CHECK(ask(std::string(line)).starts_with("HTTP/1.1 400"));
        const auto missing = ask("GET /items/7");
        CHECK(missing.starts_with("HTTP/1.1 404") && missing.ends_with("{\"error\":\"no such item\"}\n"));
        const auto two = exchange(port, "POST /json HTTP/1.1\r\nHost: x\r\nContent-Length: 4\r\n\r\noopsGET /none HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n", 100);
        CHECK(two.starts_with("HTTP/1.1 400") && two.ends_with("none")); // the connection survives a bad body
        loop.stop();
    });
    loop.run();
    client.join();
}

void test_router() {
    http::Router router;
    router.get("/", [](const http::Request &) { return http::Response::text("root"); })
        .get("/users/:id", [](http::Request r) { return http::Response::text("user " + r.param("id")); })
        .post("/users/:id", [](const http::Request &) { return http::Response::text("posted"); })
        .get("/slow", [](http::Request) -> Task<http::Response> {
            co_await itda::sleep_for(std::chrono::milliseconds(5));
            co_return http::Response::text("slow");
        })
        .get("/a/:x/b/:y", [](const http::Request &r) { return http::Response::text(r.param("x") + "," + r.param("y")); });
    CHECK_THROWS(router.get("nope", [](const http::Request &) { return http::Response{}; }));
    EventLoop loop;
    loop.spawn([](EventLoop &loop, const http::Router &router) -> Task<> {
        auto call = [&](const char *method, const char *target) -> Task<http::Response> { co_return co_await router(make_request(method, target)); };
        CHECK((co_await call("GET", "/")).body == "root");
        CHECK((co_await call("GET", "/?q=1")).body == "root");
        CHECK((co_await call("GET", "/users/42?x=1")).body == "user 42");
        CHECK((co_await call("HEAD", "/users/42")).body == "user 42");
        CHECK((co_await call("POST", "/users/7")).body == "posted");
        CHECK((co_await call("GET", "/a/1/b/2")).body == "1,2");
        CHECK((co_await call("GET", "/slow")).body == "slow");
        const auto wrong = co_await call("DELETE", "/users/1");
        CHECK(wrong.status == 405 && wrong.headers[0].name == "Allow" && wrong.headers[0].value == "GET, POST");
        CHECK((co_await call("GET", "/users/")).status == 404);
        CHECK((co_await call("GET", "/users/1/2")).status == 404);
        CHECK((co_await call("GET", "/nope")).status == 404);
        loop.stop();
    }(loop, router));
    loop.run();
}

// Accepts one connection, reads the request and sends the canned reply (or stays silent when it is empty).
Task<> canned(TcpListener &listener, std::string reply) {
    auto stream = co_await listener.accept();
    std::array<std::byte, 4096> buffer;
    co_await stream.read_some(buffer);
    if (reply.empty()) co_await sleep_for(std::chrono::milliseconds(400));
    else co_await stream.write_all(std::as_bytes(std::span(reply)));
}

template <class Exception> Task<bool> throws(Task<http::Response> task) {
    try { co_await std::move(task); }
    catch (const Exception &) { co_return true; }
    catch (...) {}
    co_return false;
}

Task<> client_checks(EventLoop &loop, std::string base, std::vector<std::string> urls, std::uint16_t refused_port) {
    http::ClientOptions with_header;
    with_header.headers.push_back({"X-Test", "yes"});
    http::ClientOptions quick;
    quick.timeout = std::chrono::milliseconds(100);
    http::ClientOptions host_header;
    host_header.headers.push_back({"Host", "evil"});
    http::ClientOptions injected;
    injected.headers.push_back({"X-A", "1\r\nEvil: 1"});
    const std::string refused = "http://127.0.0.1:" + std::to_string(refused_port) + "/";

    const auto got = co_await http::get(base + "/a/b?x=1", with_header);
    CHECK(got.status == 200 && got.body == "GET /a/b?x=1 []" && got.header("x-seen") == "yes");
    const auto posted = co_await http::post(base + "/p", "hello");
    CHECK(posted.body == "POST /p [hello]");
    const auto query_only = co_await http::get(base + "?q=1");
    CHECK(query_only.body == "GET /?q=1 []");
    const auto head = co_await http::fetch("HEAD", base + "/h");
    CHECK(head.body.empty());
    const auto chunked = co_await http::get(urls[0]);
    CHECK(chunked.body == "abcdefg");
    const auto closed = co_await http::get(urls[1]);
    CHECK(closed.body == "all of it" && closed.header("X-A") == "1");
    const auto skipped = co_await http::get(urls[2]);
    CHECK(skipped.status == 201 && skipped.body == "ok");
    CHECK(co_await throws<std::runtime_error>(http::get(urls[3])));
    CHECK(co_await throws<std::runtime_error>(http::get(urls[4])));
    CHECK(co_await throws<std::system_error>(http::get(urls[5], quick)));
    CHECK(co_await throws<std::system_error>(http::get(refused)));
    CHECK(co_await throws<std::runtime_error>(http::get("http://no-such-host.invalid/")));
    const auto by_name = co_await http::get("http://localhost:" + base.substr(base.rfind(':') + 1) + "/n");
    CHECK(by_name.body == "GET /n []");
    CHECK(co_await throws<std::invalid_argument>(http::get("https://example.com/")));
    CHECK(co_await throws<std::invalid_argument>(http::get("ftp://x/")));
    CHECK(co_await throws<std::invalid_argument>(http::get("http://h:99999/")));
    CHECK(co_await throws<std::invalid_argument>(http::get(base, host_header)));
    CHECK(co_await throws<std::invalid_argument>(http::get(base, injected)));
    CHECK(co_await throws<std::invalid_argument>(http::fetch("GE T", base)));
    loop.stop();
}

// Answers every request on each connection with its number; close_after > 0 closes a connection after that many, without saying so.
Task<> numbered(EventLoop &loop, TcpListener &listener, int close_after) {
    const auto session = [](TcpStream stream, int number, int close_after) -> Task<> {
        std::array<std::byte, 4096> buffer;
        const std::string reply = "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\n" + std::to_string(number);
        try {
            for (int i = 0; close_after == 0 || i < close_after; ++i) {
                if (co_await stream.read_some(buffer) == 0) co_return;
                co_await stream.write_all(std::as_bytes(std::span(reply)));
            }
        } catch (const std::system_error &) {}
    };
    for (int number = 1;; ++number) loop.spawn(session(co_await listener.accept(), number, close_after));
}

std::string fetched(const http::Client &client, const std::string &url, const std::string &method = "GET") {
    return block_on([](http::Client client, std::string method, std::string url) -> Task<std::string> {
        const auto response = co_await client.fetch(method, url);
        co_return response.body;
    }(client, method, url));
}

// Each call below runs on a loop of its own, so a kept connection outlives the loop it was made on.
void test_client_reuse() {
    std::promise<std::pair<std::uint16_t, std::uint16_t>> ports;
    EventLoop loop;
    std::thread server([&] {
        TcpListener keeps(loop, "127.0.0.1", 0), drops(loop, "127.0.0.1", 0);
        loop.spawn(numbered(loop, keeps, 0));
        loop.spawn(numbered(loop, drops, 1));
        ports.set_value({keeps.port(), drops.port()});
        loop.run();
    });
    const auto [keeps, drops] = ports.get_future().get();
    const std::string kept = "http://127.0.0.1:" + std::to_string(keeps) + "/", dropped = "http://127.0.0.1:" + std::to_string(drops) + "/";
    {
        const http::Client client;
        CHECK(fetched(client, kept) == "1" && fetched(client, kept) == "1" && fetched(client, kept, "POST") == "1");
        CHECK(block_on(http::get(kept)).body == "2"); // the one-call functions keep nothing
        CHECK(fetched(client, dropped) == "1");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK(fetched(client, dropped) == "2"); // the closed connection is noticed and replaced
        CHECK(fetched(client, kept) == "1");
    }
    loop.remote().call([&] { loop.stop(); });
    server.join();
}

http::Response redirect_to(http::Request request) {
    return http::Response::redirect(request.query("to"), static_cast<int>(request.query_int("status", 302)));
}

http::Response seen(http::Request request) {
    return http::Response::text(request.method + " " + request.target + " [" + request.body + "] " + request.header("authorization", "-") + " " + request.header("content-type", "-"));
}

Task<> redirect_checks(EventLoop &loop, std::string base, std::string other) {
    http::ClientOptions options;
    options.headers = {{"Authorization", "secret"}, {"Content-Type", "text/plain"}};
    CHECK((co_await http::post(base + "/go?to=/seen", "data", options)).status == 302); // not followed unless asked
    options.max_redirects = 3;
    const http::Client client(options);
    const auto ask = [&](std::string method, std::string url) -> Task<std::string> { co_return (co_await client.fetch(method, url, "data")).body; };
    for (const char *status : {"301", "302", "303"}) CHECK(co_await ask("POST", base + "/go?to=/seen&status=" + status) == "GET /seen [] secret -");
    for (const char *status : {"307", "308"}) CHECK(co_await ask("POST", base + "/go?to=/seen&status=" + status) == "POST /seen [data] secret text/plain");
    CHECK(co_await ask("PUT", base + "/go?to=seen%3Fa%3D1") == "PUT /seen?a=1 [data] secret text/plain"); // relative
    CHECK(co_await ask("GET", base + "/go?to=" + other + "/seen") == "GET /seen [data] - text/plain"); // another port
    CHECK((co_await client.get(base + "/loop")).status == 302);                                         // gives up and returns it
    // with(): a header replaces the one of the client by name and follows the same rules on a redirect.
    const std::string token = "other";
    CHECK((co_await client.with("content-type", "application/json").post(base + "/seen", "data")).body == "POST /seen [data] secret application/json");
    CHECK((co_await client.with("Authorization", "Bearer " + token).with("Content-Type", "a/b").get(base + "/seen")).body == "GET /seen [] Bearer other a/b");
    CHECK((co_await client.with("Authorization", "first").with("authorization", "last").get(base + "/seen")).body == "GET /seen [] last text/plain");
    const http::Client mine = client.with("Authorization", "mine"); // kept and used again
    CHECK((co_await mine.get(base + "/seen")).body == "GET /seen [] mine text/plain");
    CHECK((co_await mine.fetch("PUT", base + "/seen", "x")).body == "PUT /seen [x] mine text/plain");
    CHECK((co_await mine.get(base + "/go?to=" + other + "/seen")).body == "GET /seen [] - text/plain");
    CHECK((co_await client.get(base + "/seen")).body == "GET /seen [] secret text/plain"); // the client itself is unchanged
    Task<http::Response> later = client.with("Authorization", "kept").get(base + "/seen"); // the copy may be gone by then
    CHECK((co_await std::move(later)).body == "GET /seen [] kept text/plain");
    bool refused = false;
    try { co_await client.with("Host", "elsewhere").get(base + "/seen"); }
    catch (const std::invalid_argument &) { refused = true; }
    CHECK(refused);
    CHECK((co_await client.get(base + "/go?to=ftp://x/")).status == 302);
    loop.stop();
}

void test_client_redirects() {
    EventLoop loop;
    TcpListener first(loop, "127.0.0.1", 0), second(loop, "127.0.0.1", 0);
    http::Router router;
    router.get("/go", redirect_to).post("/go", redirect_to).put("/go", redirect_to).get("/seen", seen).post("/seen", seen).put("/seen", seen)
          .get("/loop", [](http::Request) { return http::Response::redirect("/loop"); });
    loop.spawn(http::serve(loop, first, router));
    loop.spawn(http::serve(loop, second, router));
    const auto url = [](const TcpListener &l) { return "http://127.0.0.1:" + std::to_string(l.port()); };
    loop.spawn(redirect_checks(loop, url(first), url(second)));
    loop.run();
}

Task<> large_responses(EventLoop &loop, std::string base, std::vector<std::string> urls) {
    const std::string too_large = "larger than max_response_body";
    const auto refused = [&](std::string url, http::ClientOptions options) -> Task<bool> {
        try { co_await http::get(url, options); } catch (const std::runtime_error &e) { co_return std::string(e.what()).find(too_large) != std::string::npos; }
        co_return false;
    };
    for (const auto &url : urls) { // by length, chunked, until close
        http::ClientOptions options;
        CHECK(co_await refused(url, options));
        options.max_response_body = 3 * 1024 * 1024;
        CHECK((co_await http::get(url, options)).body == std::string(2 * 1024 * 1024, 'r'));
        options.max_response_body = 10;
        CHECK(co_await refused(url, options));
    }
    TcpStream stream = co_await connect("127.0.0.1", static_cast<std::uint16_t>(std::stoi(base)));
    const std::string request = "GET /small HTTP/1.1\r\nHost: x\r\n\r\n";
    co_await stream.write_all(std::as_bytes(std::span(request)));
    stream.shutdown_send(); // the answer still arrives, then the server closes
    std::string reply;
    std::array<std::byte, 4096> buffer;
    while (const auto n = co_await stream.read_some(buffer)) reply.append(reinterpret_cast<const char *>(buffer.data()), n);
    CHECK(reply.starts_with("HTTP/1.1 200") && reply.ends_with("small"));
    loop.stop();
}

Task<> reply_forever(EventLoop &loop, TcpListener &listener, std::string reply) {
    const auto session = [](TcpStream stream, std::string reply) -> Task<> {
        std::array<std::byte, 4096> buffer;
        try {
            co_await stream.read_some(buffer);
            co_await stream.write_all(std::as_bytes(std::span(reply)));
        } catch (const std::system_error &) {}
    };
    while (true) loop.spawn(session(co_await listener.accept(), reply));
}

void test_large_responses() {
    EventLoop loop;
    TcpListener server(loop, "127.0.0.1", 0), chunked(loop, "127.0.0.1", 0), closing(loop, "127.0.0.1", 0);
    const std::string big(2 * 1024 * 1024, 'r');
    http::Router router;
    router.get("/big", [big](http::Request) { return http::Response::text(big); }).get("/small", [](http::Request) { return http::Response::text("small"); });
    loop.spawn(http::serve(loop, server, router));
    loop.spawn(reply_forever(loop, chunked, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n200000\r\n" + big + "\r\n0\r\n\r\n"));
    loop.spawn(reply_forever(loop, closing, "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n" + big));
    const auto url = [](const TcpListener &l, const char *path) { return "http://127.0.0.1:" + std::to_string(l.port()) + path; };
    loop.spawn(large_responses(loop, std::to_string(server.port()), {url(server, "/big"), url(chunked, "/"), url(closing, "/")}));
    loop.run();
}

void test_threads() {
    std::uint16_t port;
    { EventLoop probe; TcpListener listener(probe, "127.0.0.1", 0); port = listener.port(); }
    std::thread client([port] {
        for (int tries = 0; tries < 200; ++tries) { // wait until the server listens
            const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(port);
            ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
            const bool up = ::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0;
            ::close(fd);
            if (up) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::set<std::string> seen;
        for (int i = 0; i < 60; ++i) {
            const auto out = exchange(port, "GET / HTTP/1.1\r\nHost: x\r\n\r\n", 100);
            CHECK(out.starts_with("HTTP/1.1 200"));
            seen.insert(out.substr(out.rfind("\r\n\r\n") + 4));
        }
        CHECK(seen.size() >= 2); // the kernel spread the connections over several threads
        ::kill(::getpid(), SIGINT);
    });
    http::Options options;
    options.port = port;
    options.threads = 4;
    http::run(options, [](http::Request) { return http::Response::text(std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()))); });
    client.join(); // run() returned because of the SIGINT above
}

void test_block_on() {
    CHECK(block_on([]() -> Task<int> { co_await sleep_for(std::chrono::milliseconds(5)); co_return 42; }()) == 42);
    int ran = 0;
    block_on([](int &ran) -> Task<> { co_await sleep_for(std::chrono::milliseconds(1)); ++ran; }(ran));
    CHECK(ran == 1);
    CHECK_THROWS(block_on([]() -> Task<int> { co_await sleep_for(std::chrono::milliseconds(1)); throw std::runtime_error("boom"); }()));
    CHECK_THROWS(EventLoop::current());
}

void test_client() {
    EventLoop loop;
    TcpListener server(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, server, [](http::Request r) -> Task<http::Response> {
        co_return http::Response{.headers = {{"X-Seen", r.header("x-test")}}, .body = r.method + " " + r.target + " [" + r.body + "]"};
    }));
    std::vector<std::unique_ptr<TcpListener>> fakes;
    auto fake = [&](std::string reply) {
        fakes.push_back(std::make_unique<TcpListener>(loop, "127.0.0.1", 0));
        loop.spawn(canned(*fakes.back(), std::move(reply)));
        return "http://127.0.0.1:" + std::to_string(fakes.back()->port()) + "/";
    };
    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    const auto chunked = fake("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n4\r\ndefg\r\n0\r\n\r\n");
    const auto until_close = fake("HTTP/1.1 200 OK\r\nX-A: 1\r\n\r\nall of it");
    const auto interim = fake("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 201 Created\r\nContent-Length: 2\r\n\r\nok");
    const auto bad = fake("garbage\r\n\r\n");
    const auto short_body = fake("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc");
    const auto silent = fake("");
    std::uint16_t refused_port;
    { TcpListener closed(loop, "127.0.0.1", 0); refused_port = closed.port(); }
    std::vector<std::string> urls{chunked, until_close, interim, bad, short_body, silent};
    loop.spawn(client_checks(loop, base, std::move(urls), refused_port));
    loop.run();
}

Task<> ipv6_client_checks(EventLoop &loop, std::string port) {
    const auto response = co_await http::get("http://[::1]:" + port + "/a");
    CHECK(response.status == 200 && response.body == "[::1]:" + port);
    for (const char *bad : {"http://::1/", "http://[::1/", "http://[::1]x/", "http://[]/", "http://[127.0.0.1]/", "http://a]b/"})
        CHECK(co_await throws<std::invalid_argument>(http::get(bad)));
    loop.stop();
}

void test_ipv6_client() {
    EventLoop loop;
    TcpListener listener(loop, "::1", 0);
    loop.spawn(http::serve(loop, listener, [](http::Request r) { return Task<http::Response>::ready(http::Response::text(r.header("host"))); }));
    loop.spawn(ipv6_client_checks(loop, std::to_string(listener.port())));
    loop.run();
}

// Streaming request bodies: what the handlers saw, for the checks after the server stopped.
struct Uploads { int completed = 0, failed = 0, resumed = 0; };

Task<http::Response> upload(http::Request request, http::Body body, ieum::itda::State<Uploads> seen) {
    std::size_t size = 0, sum = 0;
    try {
        while (auto piece = co_await body.next()) {
            CHECK(!piece->empty());
            size += piece->size();
            for (const char c : *piece) sum = sum * 31 + static_cast<unsigned char>(c);
        }
    } catch (...) { ++seen->failed; throw; }
    CHECK(!co_await body.next()); // the end stays the end
    ++seen->completed;
    co_return http::Response::text(request.path() + " " + std::to_string(size) + " " + std::to_string(sum) + "\n");
}

Task<http::Response> upload_only(http::Body body) {
    std::string all;
    while (auto piece = co_await body.next()) all += *piece;
    co_return http::Response::text("[" + all + "]");
}

Task<http::Response> reject(http::Request, http::Body) { co_return http::Response::text("no", 403); }

Task<http::Response> read_one(http::Request, http::Body body) {
    co_await body.next();
    co_return http::Response::text("one");
}

Task<http::Response> swallow(http::Request, http::Body body) {
    try { while (co_await body.next()) {} } catch (const std::exception &) {}
    co_return http::Response::text("ignored");
}

// Takes the request by reference and stays suspended past the handler time limit.
Task<http::Response> upload_slowly(const http::Request &request, http::Body body, std::string tag) {
    std::string all;
    while (auto piece = co_await body.next()) all += *piece;
    co_await ieum::itda::sleep_for(std::chrono::milliseconds(150));
    co_return http::Response::text(tag + " " + request.header("host") + " " + all);
}

std::string expected_upload(const std::string &path, const std::string &body) {
    std::size_t sum = 0;
    for (const char c : body) sum = sum * 31 + static_cast<unsigned char>(c);
    return path + " " + std::to_string(body.size()) + " " + std::to_string(sum) + "\n";
}

std::string post_head(const std::string &path, const std::string &fields) { return "POST " + path + " HTTP/1.1\r\nHost: x\r\n" + fields + "\r\n"; }
std::string with_length(const std::string &path, const std::string &body) { return post_head(path, "Content-Length: " + std::to_string(body.size()) + "\r\n") + body; }
std::string in_chunks(const std::string &path, const std::string &body) {
    std::mt19937 rng(3);
    return post_head(path, "Transfer-Encoding: chunked\r\n") + encode_chunked(body, rng, true, true);
}

http::Router upload_router(ieum::itda::State<Uploads> seen) {
    http::Router router;
    router.post("/upload", upload, seen).post("/only", upload_only).post("/reject", reject).post("/one", read_one)
          .post("/swallow", swallow).post("/slowly", upload_slowly, std::string("tag"));
    router.get("/next", no_arguments).post("/whole", parse_body);
    return router;
}

void test_streaming_body() {
    ieum::itda::State<Uploads> seen;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0), alone(loop, "127.0.0.1", 0), wrapped(loop, "127.0.0.1", 0);
    constexpr std::size_t limit = 4 * 1024 * 1024;
    loop.spawn(http::serve(loop, listener, upload_router(seen), {}, {.max_streamed_body = limit}));
    loop.spawn(http::serve(loop, alone, http::detail::adapt(upload_only))); // as run(port, upload_only) does
    const http::Router inner = upload_router(seen);
    loop.spawn(http::serve(loop, wrapped, [&inner](http::Request r) { return inner(std::move(r)); })); // received whole first
    std::thread client([&, port = listener.port(), alone_port = alone.port(), wrapped_port = wrapped.port()] {
        std::string big(3 * 1024 * 1024, '\0');
        std::mt19937 rng(5);
        for (auto &c : big) c = static_cast<char>(rng());
        for (const auto &request : {with_length("/upload", big), in_chunks("/upload", big)}) {
            const auto out = exchange(port, request, 65536);
            CHECK(out.starts_with("HTTP/1.1 200") && out.ends_with(expected_upload("/upload", big)));
        }
        // A body read to its end leaves the connection usable, whatever the pieces it arrives in.
        const std::string next = "GET /next HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
        for (const auto &request : {with_length("/upload", "hello"), in_chunks("/upload", "hello"), with_length("/upload", "")}) {
            for (const std::size_t piece : {std::size_t{1}, std::size_t{4096}}) {
                const auto out = exchange(port, request + next, piece);
                CHECK(count(out, "HTTP/1.1 200") == 2 && out.ends_with("none"));
            }
        }
        CHECK(exchange(port, with_length("/only", "abc"), 100).ends_with("[abc]"));
        CHECK(exchange(alone_port, in_chunks("/any", "abc"), 100).ends_with("[abc]"));
        CHECK(exchange(wrapped_port, with_length("/only", "abc"), 100).ends_with("[abc]"));
        CHECK(exchange(wrapped_port, with_length("/only", big), 65536).starts_with("HTTP/1.1 413"));

        // A body left unread is never taken for the next request, and the response still arrives.
        const std::string smuggled = next + big;
        for (const char *path : {"/reject", "/one"}) {
            for (const auto &request : {with_length(path, smuggled), in_chunks(path, smuggled)}) {
                const auto out = exchange(port, request, 65536);
                CHECK(count(out, "HTTP/1.1 ") == 1 && out.find("Connection: close") != std::string::npos && !out.ends_with("none"));
                CHECK(out.ends_with(path == std::string("/one") ? "one" : "no"));
            }
        }

        const std::string over(limit + 1, 'x');
        for (const char *path : {"/upload", "/swallow"})
            for (const auto &request : {with_length(path, over), in_chunks(path, over)})
                CHECK(exchange(port, request, 65536).starts_with("HTTP/1.1 413"));
        CHECK(exchange(port, with_length("/upload", std::string(limit, 'x')), 65536).starts_with("HTTP/1.1 200"));
        CHECK(exchange(port, with_length("/whole", std::string(http::max_body_size + 1, '1')), 65536).starts_with("HTTP/1.1 413"));
        for (const char *path : {"/upload", "/swallow"})
            CHECK(exchange(port, post_head(path, "Transfer-Encoding: chunked\r\n") + "zz\r\n", 100).starts_with("HTTP/1.1 400"));

        // A client that leaves early must not look like the end of the body.
        for (const char *path : {"/upload", "/swallow"}) {
            CHECK(exchange(port, post_head(path, "Content-Length: 10\r\n") + "abc", 100).empty());
            CHECK(exchange(port, post_head(path, "Transfer-Encoding: chunked\r\n") + "3\r\nabc\r\n", 100).empty());
        }

        // 100 Continue is sent only once the handler asks for the body.
        const std::string expect = "Expect: 100-continue\r\nContent-Length: 2\r\n";
        const int fd = open_to(port);
        const std::string head = post_head("/only", expect);
        ::send(fd, head.data(), head.size(), MSG_NOSIGNAL);
        CHECK(read_response(fd).starts_with("HTTP/1.1 100 Continue"));
        ::send(fd, "ok", 2, MSG_NOSIGNAL);
        CHECK(read_response(fd).ends_with("[ok]"));
        ::close(fd);
        const int refused = open_to(port);
        const std::string unwanted = post_head("/reject", expect);
        ::send(refused, unwanted.data(), unwanted.size(), MSG_NOSIGNAL);
        CHECK(read_response(refused).starts_with("HTTP/1.1 403"));
        ::close(refused);
        loop.stop();
    });
    loop.run();
    client.join();
    CHECK(seen->completed == 9 && seen->failed == 4);
}

// Timeouts::body is for each piece and the handler time limit does not apply.
void test_streaming_body_timeouts() {
    using namespace std::chrono_literals;
    ieum::itda::State<Uploads> seen;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, upload_router(seen), {.body = 200ms, .handler = 50ms}));
    std::thread client([&, port = listener.port()] {
        const int fd = open_to(port);
        const std::string head = post_head("/slowly", "Content-Length: 5\r\n");
        ::send(fd, head.data(), head.size(), MSG_NOSIGNAL);
        for (const char c : std::string("abcde")) { std::this_thread::sleep_for(80ms); ::send(fd, &c, 1, MSG_NOSIGNAL); }
        CHECK(read_response(fd).ends_with("tag x abcde"));
        ::close(fd);
        for (const char *path : {"/upload", "/swallow"}) // a stalled body closes the connection without a response
            CHECK(send_and_drain(open_to(port), post_head(path, "Content-Length: 10\r\n") + "abc").empty());
        loop.stop();
    });
    loop.run();
    client.join();
    CHECK(seen->completed == 0 && seen->failed == 1);
}

// A streamed body has to keep up Limits::min_body_rate, however short the wait for each piece is.
void test_streaming_body_rate() {
    using namespace std::chrono_literals;
    ieum::itda::State<Uploads> seen;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0), unlimited(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, upload_router(seen), {.body_rate_window = 300ms}, {.min_body_rate = 100}));
    loop.spawn(http::serve(loop, unlimited, upload_router(seen), {.body_rate_window = 300ms}, {.min_body_rate = 0}));
    std::thread client([&, port = listener.port(), free_port = unlimited.port()] {
        const auto trickle = [](std::uint16_t to, std::size_t step, int steps) { // step bytes every 100 ms
            const int fd = open_to(to);
            const std::string head = post_head("/slowly", "Content-Length: " + std::to_string(step * static_cast<std::size_t>(steps)) + "\r\n");
            ::send(fd, head.data(), head.size(), MSG_NOSIGNAL);
            const std::string piece(step, 'x');
            for (int i = 0; i < steps; ++i) {
                std::this_thread::sleep_for(100ms);
                ::send(fd, piece.data(), piece.size(), MSG_NOSIGNAL);
            }
            const auto out = read_response(fd);
            ::close(fd);
            return out;
        };
        CHECK(trickle(port, 1, 12).empty());                                  // 10 B/s
        CHECK(trickle(port, 30, 10).ends_with("tag x " + std::string(300, 'x'))); // 300 B/s, for longer than the window
        CHECK(trickle(free_port, 1, 8).ends_with("tag x xxxxxxxx"));
        loop.stop();
    });
    loop.run();
    client.join();
}

// Misuse of Body from other tasks: refused with std::logic_error, never a touch of a connection that has moved on.
struct Strays { int pieces = 0, refused = 0, failed = 0; };

Task<> read_aside(http::Body body, ieum::itda::State<Strays> seen) {
    try { while (co_await body.next()) ++seen->pieces; }
    catch (const std::logic_error &) { ++seen->refused; }
    catch (const std::system_error &) { ++seen->failed; }
}

Task<http::Response> leave_reading(http::Request, http::Body body, ieum::itda::State<Strays> seen) {
    EventLoop::current().spawn(read_aside(std::move(body), seen));
    co_return http::Response::text("early");
}

Task<> await_later(Task<std::optional<std::string>> pending, ieum::itda::State<Strays> seen) {
    co_await ieum::itda::sleep_for(std::chrono::milliseconds(20));
    try { co_await std::move(pending); }
    catch (const std::logic_error &) { ++seen->refused; }
}

Task<http::Response> leave_unstarted(http::Request, http::Body body, ieum::itda::State<Strays> seen) {
    EventLoop::current().spawn(await_later(body.next(), seen));
    co_return http::Response::text("early");
}

Task<> take_first(http::Body &body, int &pieces) {
    if (co_await body.next()) ++pieces;
}

Task<http::Response> read_twice(http::Request, http::Body body, ieum::itda::State<Strays> seen) {
    EventLoop::current().spawn(take_first(body, seen->pieces));
    try { co_await body.next(); }
    catch (const std::logic_error &) { ++seen->refused; }
    co_await ieum::itda::sleep_for(std::chrono::milliseconds(100));
    co_return http::Response::text("twice");
}

Task<http::Response> by_rvalue(http::Request, http::Body &&body) {
    co_await ieum::itda::sleep_for(std::chrono::milliseconds(1));
    std::string all;
    while (auto piece = co_await body.next()) all += *piece;
    co_return http::Response::text("[" + all + "]");
}

Task<http::Response> by_rvalue_bound(http::Body &&body, std::string tag) {
    co_await ieum::itda::sleep_for(std::chrono::milliseconds(1));
    std::string all;
    while (auto piece = co_await body.next()) all += *piece;
    co_return http::Response::text(tag + all);
}

void test_streaming_body_misuse() {
    using namespace std::chrono_literals;
    ieum::itda::State<Strays> seen;
    http::Router router;
    router.post("/leave", leave_reading, seen).post("/unstarted", leave_unstarted, seen).post("/twice", read_twice, seen)
          .post("/rvalue", by_rvalue).post("/bound", by_rvalue_bound, std::string("tag:"));
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router), {.body = 200ms}));
    std::thread client([&, port = listener.port()] {
        CHECK(exchange(port, with_length("/rvalue", "abc"), 100).ends_with("[abc]"));
        CHECK(exchange(port, with_length("/bound", "abc"), 100).ends_with("tag:abc"));

        // The response waits for the read that is under way, then the connection closes.
        const auto start = [port](const std::string &path) {
            const int fd = open_to(port);
            const std::string head = post_head(path, "Content-Length: 10\r\n");
            ::send(fd, head.data(), head.size(), MSG_NOSIGNAL);
            std::this_thread::sleep_for(50ms);
            return fd;
        };
        const int fd = start("/leave");
        ::send(fd, "abc", 3, MSG_NOSIGNAL);
        const auto early = read_response(fd);
        CHECK(early.find("Connection: close") != std::string::npos && early.ends_with("early"));
        ::close(fd);
        CHECK(send_and_drain(start("/leave"), "").empty()); // that read times out: close, as for any stalled body
        CHECK(exchange(port, with_length("/unstarted", "abc"), 100).ends_with("early"));
        const int twice = start("/twice");
        ::send(twice, "0123456789", 10, MSG_NOSIGNAL);
        CHECK(read_response(twice).ends_with("twice"));
        ::close(twice);
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    client.join();
    CHECK(seen->pieces == 2 && seen->refused == 3 && seen->failed == 1);
}

Task<> use_unix_socket(EventLoop &loop, std::string path) {
    const http::ClientOptions options{.unix_socket = path};
    CHECK((co_await http::get("http://localhost/hello", options)).body == "hello");
    CHECK((co_await http::post("http://localhost/echo", std::string(1 << 19, 'u'), options)).body.size() == 1 << 19);
    const http::Client client(options);
    for (int i = 0; i < 3; ++i) CHECK((co_await client.get("http://localhost/hello")).body == "hello");
    TcpStream raw = co_await connect("unix:" + path, 0);
    loop.stop();
}

Task<> ask_many(EventLoop &loop, std::string path) {
    co_await sleep_for(std::chrono::milliseconds(50)); // until the signal handlers are in place
    for (int i = 0; i < 20; ++i) CHECK((co_await http::get("http://localhost/hello", http::ClientOptions{.unix_socket = path})).body == "hello");
    loop.stop();
}

// A server and clients on a Unix domain socket, what happens to its file, and http::run with several threads on one.
void test_unix_socket() {
    const std::string path = "/tmp/itda-test-" + std::to_string(::getpid()) + ".sock";
    ::unlink(path.c_str());
    http::Router router;
    router.get("/hello", [] { return http::Response::text("hello"); }).post("/echo", [](http::Request r) { return http::Response::text(r.body); });
    {
        EventLoop loop;
        TcpListener listener(loop, "unix:" + path, 0);
        CHECK(listener.port() == 0 && ::access(path.c_str(), F_OK) == 0);
        bool refused = false;
        try { TcpListener again(loop, "unix:" + path, 0); } catch (const std::system_error &e) { refused = e.code() == std::errc::address_in_use; }
        CHECK(refused && ::access(path.c_str(), F_OK) == 0); // a socket in use is left alone
        loop.spawn(http::serve(loop, listener, router));
        loop.spawn(use_unix_socket(loop, path));
        loop.run();
    }
    CHECK(::access(path.c_str(), F_OK) != 0);

    const int left = ::socket(AF_UNIX, SOCK_STREAM, 0); // bound and closed: the file stays, as after a crash
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    path.copy(address.sun_path, path.size());
    CHECK(::bind(left, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0);
    ::close(left);
    { EventLoop loop; TcpListener replaced(loop, "unix:" + path, 0); }
    CHECK(::access(path.c_str(), F_OK) != 0);

    std::ofstream(path) << "not a socket";
    bool kept = false;
    { EventLoop loop; try { TcpListener over(loop, "unix:" + path, 0); } catch (const std::system_error &) { kept = true; } }
    CHECK(kept && ::unlink(path.c_str()) == 0);

    std::thread server([&] { http::run({.host = "unix:" + path, .threads = 4}, router); });
    for (int i = 0; ::access(path.c_str(), F_OK) != 0 && i < 500; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    {
        EventLoop loop;
        loop.spawn(ask_many(loop, path));
        loop.run();
    }
    ::kill(::getpid(), SIGTERM);
    server.join();
    CHECK(::access(path.c_str(), F_OK) != 0);

    bool too_long = false;
    { EventLoop loop; try { TcpListener l(loop, "unix:/tmp/" + std::string(120, 'x'), 0); } catch (const std::invalid_argument &) { too_long = true; } }
    CHECK(too_long);
}

int main() {
    test_parser();
    test_serialize();
    test_response_helpers();
    test_router();
    test_form();
    test_path_middleware();
    test_route_method();
    test_helpers();
    test_state_arguments();
    test_state();
    ieum::itda::block_on(check_bound_arguments());
    test_block_on();
    test_threads();
    test_client();
    test_ipv6_client();
    test_client_reuse();
    test_client_redirects();
    test_large_responses();
    test_parser_mutations();
    test_chunked_decoder();
    test_chunked_decoder_mutations();
    test_chunked_limits_when_split();
    test_server();
    test_chunked_server();
    test_streaming_and_files();
    test_streaming_body();
    test_streaming_body_timeouts();
    test_streaming_body_rate();
    test_streaming_body_misuse();
    test_timeouts();
    test_handler_time_limit();
    test_cancellation();
    test_failure_log();
    test_handler_without_time_limit();
    test_destroy_loop_with_waiting_sessions();
    test_connection_limit();
    test_unix_socket();
    test_accept_recovers_from_fd_exhaustion();
    std::puts("all http tests passed");
}
