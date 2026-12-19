// What a service needs around its routes: wildcards, cookies, middleware, CORS, uploads, body limits and shutdown.
#include "ieum/net/http.hpp"
#include "../src/multipart_internal.hpp"
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <algorithm>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace ieum::net;
using namespace std::chrono_literals;

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stdout, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); std::exit(1); } } while (0)

namespace {

template <class F> bool throws(F call) {
    try { call(); } catch (const std::exception &) { return true; }
    return false;
}

http::Response text(std::string body) { return http::Response{.body = std::move(body)}; }

std::string ask(const http::Router &router, std::string target, std::vector<http::Header> headers = {}) {
    http::Request request{.method = "GET", .target = std::move(target), .headers = std::move(headers)};
    const auto response = block_on(router(std::move(request)));
    return std::to_string(response.status) + " " + response.body;
}

Async<http::Response> show_path(http::Request request) { co_return text(request.param("path")); }
Async<http::Response> show_both(http::Request request) { co_return text(request.param("user") + "|" + request.param("path")); }
Async<http::Response> fixed() { co_return text("fixed"); }

void test_wildcard() {
    http::Router router;
    router.get("/files/*path", show_path);
    router.get("/files/index", fixed); // added later, still tried first
    router.get("/u/:user/*path", show_both);
    CHECK(ask(router, "/files/a.txt") == "200 a.txt");
    CHECK(ask(router, "/files/css/site.css?x=1") == "200 css/site.css");
    CHECK(ask(router, "/files/dir/") == "200 dir/");
    CHECK(ask(router, "/files/a%20b") == "200 a%20b"); // as sent, like ":name"
    CHECK(ask(router, "/files/") == "200 ");
    CHECK(ask(router, "/files/index") == "200 fixed");
    CHECK(ask(router, "/files").starts_with("404"));
    CHECK(ask(router, "/u/kim/a/b") == "200 kim|a/b");
    CHECK(ask(router, "/files/../secret").starts_with("404") && ask(router, "/files/a/.").starts_with("404"));
    CHECK(throws([&] { router.get("/a/*rest/b", fixed); }));
}

void test_cookies() {
    http::Request request{.headers = {{"Cookie", "a=1; session=\"abc\"; empty="}, {"cookie", "b=2"}}};
    CHECK(request.cookie("a") == "1" && request.cookie("session") == "abc" && request.cookie("b") == "2");
    CHECK(request.has_cookie("empty") && request.cookie("empty") == "" && !request.has_cookie("sess") && request.cookie("x", "no") == "no");
    http::Response response;
    response.set_cookie({.name = "session", .value = "abc"});
    response.set_cookie({.name = "t", .value = "1", .path = "", .domain = "example.com", .max_age = 0s, .secure = true, .http_only = false, .same_site = "None"});
    CHECK(response.headers[0].value == "session=abc; Path=/; HttpOnly; SameSite=Lax");
    CHECK(response.headers[1].value == "t=1; Domain=example.com; Max-Age=0; Secure; SameSite=None");
    CHECK(throws([&] { response.set_cookie({.name = "a b"}); }));
    CHECK(throws([&] { response.set_cookie({.name = "a", .value = "1; Domain=evil"}); }));
    CHECK(throws([&] { response.set_cookie({.name = "a", .value = "x\r\ny"}); }));
    CHECK(throws([&] { response.set_cookie({.name = "a", .path = "/;x"}); }));
    CHECK(throws([&] { response.set_cookie({.name = "a", .same_site = "None"}); })); // needs secure
    CHECK(response.headers.size() == 2);
}

std::string part(const std::string &name, const std::string &data, const std::string &filename = "") {
    return "--XyZ\r\nContent-Disposition: form-data; name=\"" + name + "\"" + (filename.empty() ? "" : "; filename=\"" + filename + "\"\r\nContent-Type: application/x") + "\r\n\r\n" + data + "\r\n";
}
const std::string form_type = "multipart/form-data; boundary=XyZ";
const std::string binary = std::string("\0\r\n--Xy\r\n-", 11) + std::string(5000, 'z'); // looks like a boundary, but is not one
const std::string form = "ignored\r\n" + part("title", "hello") + part("file", binary, "a%22b.bin") + part("none", "") + "--XyZ--\r\nalso ignored";

void test_multipart() {
    http::Request request{.body = form, .headers = {{"Content-Type", form_type}}};
    const auto parts = request.multipart();
    CHECK(parts.size() == 3);
    CHECK(parts[0].name == "title" && parts[0].data == "hello" && parts[0].filename.empty());
    CHECK(parts[1].name == "file" && parts[1].filename == "a\"b.bin" && parts[1].content_type == "application/x" && parts[1].data == binary);
    CHECK(parts[2].name == "none" && parts[2].data.empty());
    const auto bad = [](std::string body, std::string type = form_type) {
        const http::Request r{.body = std::move(body), .headers = {{"Content-Type", std::move(type)}}};
        return throws([&] { r.multipart(); });
    };
    CHECK(bad(form, "text/plain") && bad(form, "multipart/form-data") && bad("") && bad(form.substr(0, form.size() / 2)));
    CHECK(bad("--XyZ\r\n\r\nx\r\n--XyZ--")); // a part without a name
    CHECK(bad("--XyZ\r\nX: " + std::string(10000, 'a') + "\r\n\r\n\r\n--XyZ--"));
    CHECK(!bad("--XyZ--"));
}

// Whether the decoder reaches the end of a body that arrives one byte at a time.
bool decodes_bytewise(const std::string &body) {
    using Event = http::detail::MultipartDecoder::Event;
    http::detail::MultipartDecoder decoder("XyZ");
    http::Part part;
    std::string piece;
    for (std::size_t at = 0;;) {
        const auto event = decoder.next(part, piece);
        if (event == Event::done || event == Event::error) return event == Event::done;
        if (event != Event::need_more) continue;
        if (at == body.size()) return false;
        decoder.feed(std::string_view(body).substr(at++, 1));
    }
}

// Where the body is cut must not change what is too long.
void test_multipart_cut_limits() {
    const std::string name = "Content-Disposition: form-data; name=\"a\"", rest = "\r\n\r\nx\r\n--XyZ--";
    const auto padded = [&](std::size_t spaces) { return "--XyZ" + std::string(spaces, ' ') + "\r\n" + name + rest; };
    CHECK(decodes_bytewise(padded(128)) && !decodes_bytewise(padded(129)));
    // the header lines with the line break before them: 8192 bytes at most
    const auto headed = [&](std::size_t size) { return "--XyZ\r\n" + name + "\r\nX: " + std::string(size - name.size() - 7, 'a') + rest; };
    CHECK(decodes_bytewise(headed(8192)) && !decodes_bytewise(headed(8193)));
}

int status_of(const std::optional<http::Response> &answer) { return answer ? answer->status : 200; }

void test_rate_limit() {
    const auto from = [](std::string address, std::string target = "/") {
        http::Request request{.target = std::move(target)};
        request.remote_address = std::move(address);
        return request;
    };
    const auto limit = http::rate_limit({.requests = 10, .per = 1s, .burst = 3});
    for (int i = 0; i < 3; ++i) CHECK(!limit(from("10.0.0.1")));
    const auto refused = limit(from("10.0.0.1"));
    CHECK(status_of(refused) == 429 && refused->header("retry-after") == "1");
    CHECK(!limit(from("10.0.0.2")));                        // each client has its own count
    CHECK(!limit(from("")) && !limit(from("")));            // nothing to tell them apart by: not limited
    std::this_thread::sleep_for(150ms);
    CHECK(!limit(from("10.0.0.1")) && status_of(limit(from("10.0.0.1"))) == 429); // one more after a tenth of a second

    const auto v6 = http::rate_limit({.requests = 1, .per = 1min});
    CHECK(!v6(from("2001:db8:0:1::5")) && status_of(v6(from("2001:db8:0:1:ffff::9"))) == 429 && !v6(from("2001:db8:0:2::5")));

    const auto login = http::rate_limit({.requests = 1, .per = 1min, .key = [](const http::Request &r) { return r.path() == "/login" ? r.remote_address : ""; }});
    CHECK(!login(from("a", "/")) && !login(from("a", "/")) && !login(from("a", "/login")) && status_of(login(from("a", "/login"))) == 429);
    CHECK(login(from("a", "/login"))->header("retry-after") == "60");

    const auto small = http::rate_limit({.requests = 1, .per = 1min, .max_keys = 16}); // one per part
    CHECK(!small(from("x")));
    for (int i = 0; i < 500; ++i) small(from("k" + std::to_string(i)));
    CHECK(!small(from("x"))); // forgotten for newer ones, so it starts over

    CHECK(throws([] { http::rate_limit({.requests = 0}); }) && throws([] { http::rate_limit({.per = 0ms}); }));

    const auto shared = http::rate_limit({.requests = 1000, .per = 1h});
    std::atomic<int> passed = 0;
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) threads.emplace_back([&] { for (int i = 0; i < 1000; ++i) passed += !shared(from("one")); });
    for (auto &thread : threads) thread.join();
    CHECK(passed == 1000);
}

// The request a client makes after getting this response's cookie.
http::Request with_cookie_of(const http::Response &response) {
    const std::string set = response.header("set-cookie");
    return http::Request{.headers = {{"Cookie", set.substr(0, set.find(';'))}}};
}

void test_sessions() {
    const http::Sessions sessions;
    http::Response login;
    sessions.start(login, Json{{"user", "kim"}});
    const std::string set = login.header("set-cookie");
    CHECK(set.starts_with("session=") && set.find(';') == 8 + 64 && set.ends_with("; Path=/; Secure; HttpOnly; SameSite=Lax"));
    const auto request = with_cookie_of(login);
    const http::Sessions copy = sessions; // the same store
    CHECK(copy.get(request) && (*copy.get(request)).dump() == "{\"user\":\"kim\"}");
    CHECK(sessions.set(request, Json{{"user", "lee"}}) && sessions.get(request)->dump() == "{\"user\":\"lee\"}");
    CHECK(!sessions.get(http::Request{}) && !sessions.get(http::Request{.headers = {{"Cookie", "session=" + std::string(64, '0')}}}));
    CHECK(!sessions.set(http::Request{}, Json{}));

    http::Response second;
    sessions.start(second, Json{{"user", "kim"}});
    CHECK(second.header("set-cookie") != set && sessions.size() == 2);
    http::Response logout;
    sessions.end(request, logout);
    CHECK(logout.header("set-cookie").starts_with("session=; Path=/; Max-Age=0;"));
    CHECK(!sessions.get(request) && sessions.get(with_cookie_of(second)) && sessions.size() == 1);

    const http::Sessions brief({.idle = 1s, .lifetime = 2s, .secure = false});
    http::Response first;
    brief.start(first, Json{1});
    CHECK(first.header("set-cookie").find("Secure") == std::string::npos);
    const auto kept = with_cookie_of(first);
    std::this_thread::sleep_for(700ms);
    CHECK(brief.get(kept)); // used, so the idle time starts over
    std::this_thread::sleep_for(700ms);
    CHECK(brief.get(kept));
    std::this_thread::sleep_for(700ms);
    CHECK(!brief.get(kept)); // over its lifetime although in use

    const http::Sessions two({.max_sessions = 2});
    http::Response a, b, c;
    two.start(a, Json{1});
    two.start(b, Json{2});
    CHECK(two.get(with_cookie_of(a))); // now b is the one unused for longest
    two.start(c, Json{3});
    CHECK(two.size() == 2 && two.get(with_cookie_of(a)) && !two.get(with_cookie_of(b)) && two.get(with_cookie_of(c)));

    CHECK(throws([] { http::Sessions bad({.cookie = "a b"}); }) && throws([] { http::Sessions bad({.max_sessions = 0}); }));
}

// Reads the parts as they arrive and reports their sizes.
Async<http::Response> upload(http::Request request, http::Body body) {
    http::Multipart parts(request, std::move(body));
    std::string report;
    while (auto part = co_await parts.next()) {
        std::string data;
        if (part->name != "skipped")
            while (auto piece = co_await parts.read()) data += *piece;
        report += part->name + "=" + std::to_string(data.size()) + (data == binary ? "!" : "") + " ";
    }
    co_return text(report);
}

Async<http::Response> address(http::Request request) { co_return text(request.remote_address); }
Async<http::Response> length(http::Request request) { co_return text(std::to_string(request.body.size())); }
Async<http::Response> greet(http::Request request) { co_return text("hello " + request.header("x-user")); }
Async<http::Response> failing() { throw http::Error(418, "teapot"); }
Async<> echo(http::Request request, http::WebSocket socket) {
    co_await socket.send(request.header("x-user") + " " + request.param("room"));
    while (co_await socket.receive()) {}
}

// Marks the answer on the way out and can change the request on the way in.
Async<http::Response> outer(http::Request request, http::Next next) {
    request.headers.push_back({"x-user", "kim"});
    auto response = co_await next(std::move(request));
    response.headers.push_back({"X-Outer", "1"});
    co_return response;
}
std::optional<http::Response> guard(const http::Request &request) {
    if (request.path().starts_with("/private") && request.header("authorization") != "ok") return http::Response{.status = 401, .body = "no"};
    if (request.path() == "/ws/closed") return text("not today"); // a 200 must not open the WebSocket, on HTTP/2 either
    return std::nullopt;
}

http::Router service() {
    http::Router router;
    router.use(http::cors({.origins = {"https://app.example"}, .credentials = true}));
    router.use(outer);
    router.use(guard);
    router.get("/address", address);
    router.post("/length", length);
    router.post("/upload", upload);
    router.get("/private/hello", greet);
    router.get("/teapot", failing);
    router.websocket("/ws/:room", echo);
    router.websocket("/private/:room", echo);
    return router;
}

Task<> expect_refused(std::string url, http::ClientOptions options = {}) {
    bool refused = false;
    try { co_await http::connect_websocket(url, options); } catch (const std::exception &) { refused = true; }
    CHECK(refused);
}

Task<> service_checks(EventLoop &loop, std::uint16_t port, bool http2) {
    http::ClientOptions plain;
    plain.http2 = http2;
    const auto with = [&](std::vector<http::Header> headers) {
        http::ClientOptions options = plain;
        options.headers = std::move(headers);
        return options;
    };
    const http::ClientOptions from_app = with({{"origin", "https://app.example"}}), let_in = with({{"authorization", "ok"}});
    const http::ClientOptions entering = with({{"authorization", "ok"}, {"origin", "https://app.example"}}), from_evil = with({{"origin", "https://evil.example"}});
    const http::ClientOptions asking = with({{"origin", "https://app.example"}, {"access-control-request-method", "DELETE"}});
    const http::Client client(plain);
    const std::string base = "http://127.0.0.1:" + std::to_string(port), socket = "ws://127.0.0.1:" + std::to_string(port);
    const auto address_of = co_await client.get(base + "/address");
    CHECK(address_of.body == "127.0.0.1" && address_of.header("x-outer") == "1");

    CHECK((co_await client.post(base + "/length", std::string(3000, 'a'))).body == "3000");
    CHECK((co_await client.post(base + "/length", std::string(3001, 'a'))).status == 413);

    const http::ClientOptions options = with({{"Content-Type", form_type}});
    const auto sent = co_await http::post(base + "/upload", form, options);
    CHECK(sent.status == 200 && sent.body == "title=5 file=" + std::to_string(binary.size()) + "! none=0 ");
    const auto skipping = co_await http::post(base + "/upload", part("skipped", binary) + part("title", "ab") + "--XyZ--\r\n", options);
    CHECK(skipping.body == "skipped=0 title=2 ");
    CHECK((co_await http::post(base + "/upload", part("title", "ab"), options)).status == 400);
    CHECK((co_await client.post(base + "/upload", "x")).status == 400);

    CHECK((co_await client.get(base + "/private/hello")).status == 401);
    const auto allowed = co_await http::get(base + "/private/hello", entering);
    CHECK(allowed.body == "hello kim" && allowed.header("access-control-allow-origin") == "https://app.example");
    CHECK(allowed.header("access-control-allow-credentials") == "true" && allowed.header("vary") == "Origin");
    const auto stranger = co_await http::get(base + "/address", from_evil);
    CHECK(stranger.status == 200 && stranger.header("access-control-allow-origin").empty() && stranger.header("vary") == "Origin");
    const auto preflight = co_await http::fetch("OPTIONS", base + "/private/hello", "", asking);
    CHECK(preflight.status == 204 && preflight.header("access-control-allow-methods").find("DELETE") != std::string::npos && preflight.header("access-control-max-age") == "600");
    const auto failed = co_await http::get(base + "/teapot", from_app);
    CHECK(failed.status == 418 && failed.header("access-control-allow-origin") == "https://app.example");

    // The middleware runs before the handshake of a WebSocket is answered, and its changes reach the handler.
    auto room = co_await http::connect_websocket(socket + "/ws/lobby", plain);
    CHECK(co_await room.receive() == "kim lobby");
    room.close();
    co_await expect_refused(socket + "/private/lobby", plain);
    co_await expect_refused(socket + "/ws/closed", plain);
    auto inside = co_await http::connect_websocket(socket + "/private/den", let_in);
    CHECK(co_await inside.receive() == "kim den");
    inside.close();
    loop.stop();
}

void test_service() {
    for (const bool http2 : {false, true}) {
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        loop.spawn(http::serve(loop, listener, service(), {}, {.max_body = 3000}));
        loop.spawn(service_checks(loop, listener.port(), http2));
        loop.run();
    }
}

int g_answered = 0;
Async<http::Response> slowly() {
    co_await sleep_for(300ms);
    co_return text("done");
}
Task<> slow_request(http::Client client, std::string url) {
    const auto response = co_await client.get(url);
    CHECK(response.status == 200 && response.body == "done");
    ++g_answered;
}
Task<> wait_for_close(http::WebSocket socket, int &code) {
    while (co_await socket.receive()) {}
    code = socket.close_code();
}

Task<> shutdown_checks(EventLoop &loop, std::uint16_t port, bool http2) {
    http::ClientOptions plain;
    plain.http2 = http2;
    const http::Client client(plain);
    const std::string base = "http://127.0.0.1:" + std::to_string(port);
    CHECK((co_await client.get(base + "/quick")).body == "fixed"); // leaves an idle connection
    auto socket = co_await http::connect_websocket("ws://127.0.0.1:" + std::to_string(port) + "/ws/a", plain);
    CHECK(co_await socket.receive() == " a");
    int code = 0;
    loop.spawn(wait_for_close(socket, code));
    loop.spawn(slow_request(http::Client(plain), base + "/slow"));
    loop.spawn(slow_request(http::Client(plain), base + "/slow"));
    co_await sleep_for(50ms);
    const auto started = Clock::now();
    const bool finished = co_await http::shutdown(3s);
    CHECK(finished && Clock::now() - started < 2s); // it waits for the requests, not for the limit
    co_await sleep_for(50ms);
    CHECK(g_answered == 2 && code == 1001);
    bool refused = false;
    try { co_await http::get(base + "/quick"); } catch (const std::exception &) { refused = true; }
    CHECK(refused);
    loop.stop();
}

void test_shutdown() {
    for (const bool http2 : {false, true}) {
        g_answered = 0;
        http::Router router;
        router.get("/quick", fixed);
        router.get("/slow", slowly);
        router.websocket("/ws/:room", echo);
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        loop.spawn(http::serve(loop, listener, std::move(router)));
        loop.spawn(shutdown_checks(loop, listener.port(), http2));
        loop.run();
    }
}

// SIGTERM during a request: run() answers it, then returns.
void test_run_signal() {
    std::uint16_t port;
    { EventLoop loop; TcpListener probe(loop, "127.0.0.1", 0); port = probe.port(); }
    for (const std::size_t threads : {std::size_t{1}, std::size_t{3}}) {
        std::string body;
        std::thread client([&] {
            for (int attempt = 0; attempt < 100; ++attempt) { // until run() is listening
                try { block_on([](std::uint16_t port) -> Task<> { co_await http::get("http://127.0.0.1:" + std::to_string(port) + "/quick"); }(port)); break; }
                catch (const std::exception &) { std::this_thread::sleep_for(10ms); }
            }
            std::thread later([] { std::this_thread::sleep_for(100ms); ::kill(::getpid(), SIGTERM); });
            block_on([](std::uint16_t port, std::string &body) -> Task<> { body = (co_await http::get("http://127.0.0.1:" + std::to_string(port) + "/slow")).body; }(port, body));
            later.join();
        });
        http::Router router;
        router.get("/quick", fixed);
        router.get("/slow", slowly);
        const auto started = Clock::now();
        http::run({.port = port, .threads = threads}, std::move(router));
        CHECK(Clock::now() - started < 5s);
        client.join();
        CHECK(body == "done");
    }
}

using Entries = std::shared_ptr<std::vector<http::LogEntry>>;

Async<http::Response> crash() {
    throw std::runtime_error("broken");
    co_return http::Response{};
}
Async<http::Response> take(http::Body body) {
    std::size_t n = 0;
    while (const auto piece = co_await body.next()) n += piece->size();
    co_return text(std::to_string(n));
}
std::optional<http::Response> closed_door(const http::Request &request) {
    if (request.path() == "/ws/closed") return http::Response{.status = 403};
    return std::nullopt;
}

Task<std::string> raw(std::uint16_t port, std::string send) {
    TcpStream stream = co_await connect("127.0.0.1", port);
    co_await stream.write_all(std::as_bytes(std::span(send)));
    std::string reply;
    char chunk[4096];
    while (const auto n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)), Clock::now() + 5s)) reply.append(chunk, n);
    co_return reply;
}

// The entry for a response follows it by a moment at most.
Task<http::LogEntry> entry(Entries entries, std::size_t at) {
    for (int i = 0; i < 200 && entries->size() <= at; ++i) co_await sleep_for(5ms);
    CHECK(entries->size() == at + 1);
    co_return (*entries)[at];
}

Task<> monitor_checks(EventLoop &loop, std::uint16_t port, bool http2, Entries entries, http::Metrics metrics) {
    http::ClientOptions plain;
    plain.http2 = http2;
    const http::Client client(plain);
    const std::string base = "http://127.0.0.1:" + std::to_string(port);
    std::size_t at = 0;
    const auto expect = [&](std::string method, std::string path, int status) -> Task<> {
        const http::LogEntry got = co_await entry(entries, at++);
        if (got.method != method || got.path != path || got.status != status) std::fprintf(stdout, "got %s %s %d\n", got.method.c_str(), got.path.c_str(), got.status);
        CHECK(got.method == method && got.path == path && got.status == status);
        CHECK(got.remote_address == "127.0.0.1" && got.duration >= 0us && got.duration < 5s);
    };
    co_await client.get(base + "/quick?token=secret");
    co_await expect("GET", "/quick", 200);
    CHECK((*entries)[0].major_version == (http2 ? 2 : 1));
    co_await client.fetch("HEAD", base + "/quick");
    co_await expect("HEAD", "/quick", 200);
    co_await client.get(base + "/missing");
    co_await expect("GET", "/missing", 404);
    co_await client.get(base + "/crash");
    co_await expect("GET", "/crash", 500);
    co_await client.post(base + "/length", std::string(3001, 'a'));
    co_await expect("POST", "/length", 413);
    CHECK((co_await client.post(base + "/take", std::string(70000, 'a'))).body == "70000");
    co_await expect("POST", "/take", 200);
    co_await client.get(base + "/slow");
    co_await expect("GET", "/slow", 200);
    CHECK((*entries)[at - 1].duration >= 300ms);
    CHECK((co_await client.get(base + "/stuck")).status == 503);
    co_await expect("GET", "/stuck", 503);
    {
        const std::string socket = "ws://127.0.0.1:" + std::to_string(port);
        auto room = co_await http::connect_websocket(socket + "/ws/lobby", plain);
        co_await expect("GET", "/ws/lobby", http2 ? 200 : 101); // at the handshake, not when it closes
        room.close();
        co_await expect_refused(socket + "/ws/closed", plain);
        co_await expect("GET", "/ws/closed", 403);
    }
    if (!http2) {
        CHECK((co_await raw(port, "nonsense\r\n\r\n")).starts_with("HTTP/1.1 400"));
        co_await expect("-", "-", 400);
        co_await raw(port, "GET / HTTP/1.1\r\nHost: x\r\nX: " + std::string(9000, 'a') + "\r\n\r\n");
        co_await expect("-", "-", 431);
        co_await raw(port, "POST /length HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n");
        co_await expect("POST", "/length", 400);
    }
    const std::string text = (co_await client.get(base + "/metrics")).body;
    co_await expect("GET", "/metrics", 200);
    const auto has = [&](const std::string &line) { return text.find(line + "\n") != std::string::npos; };
    CHECK(has("ieum_net_requests_total{status=\"404\"} 1") && has("ieum_net_requests_total{status=\"503\"} 1") && has("ieum_net_requests_total{status=\"500\"} 1"));
    CHECK(has("ieum_net_request_duration_seconds_count " + std::to_string(at - 1))); // without the scrape itself
    CHECK(has("ieum_net_request_duration_seconds_bucket{le=\"+Inf\"} " + std::to_string(at - 1)));
    CHECK(text.find("\nieum_net_connections ") != std::string::npos && !has("ieum_net_connections 0") && has("ieum_net_connections_rejected_total 0"));
    co_await sleep_for(400ms); // for the handler behind /stuck to end
    loop.stop();
}

Task<> rejected_checks(EventLoop &loop, std::uint16_t port, http::Metrics metrics) {
    TcpStream held = co_await connect("127.0.0.1", port);
    co_await sleep_for(20ms);
    CHECK((co_await raw(port, "")).starts_with("HTTP/1.1 503"));
    CHECK(metrics.text().find("ieum_net_connections_rejected_total 1\n") != std::string::npos);
    CHECK(metrics.text().find("ieum_net_connections 1\n") != std::string::npos);
    held.close();
    co_await sleep_for(50ms);
    CHECK(metrics.text().find("ieum_net_connections 0\n") != std::string::npos);
    loop.stop();
}

Async<http::Response> stuck() {
    co_await sleep_for(600ms);
    co_return text("late");
}

void test_monitor() {
    for (const bool http2 : {false, true}) {
        const auto entries = std::make_shared<std::vector<http::LogEntry>>();
        const http::Metrics metrics;
        http::Router router;
        router.use(closed_door);
        router.get("/quick", fixed).get("/slow", slowly).get("/stuck", stuck).get("/crash", crash).get("/metrics", metrics);
        router.post("/length", length).post("/take", take);
        router.websocket("/ws/:room", echo);
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        http::Monitor monitor{.log = [entries](const http::LogEntry &e) { entries->push_back(e); }, .metrics = metrics};
        http::Timeouts timeouts;
        timeouts.handler = 350ms; // /slow takes 300
        loop.spawn(http::serve(loop, listener, std::move(router), timeouts, {.max_body = 3000}, monitor));
        loop.spawn(monitor_checks(loop, listener.port(), http2, entries, metrics));
        loop.run();
    }
    const http::Metrics metrics;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, [](http::Request) { return fixed(); }, {}, {.max_connections = 1}, {.metrics = metrics}));
    loop.spawn(rejected_checks(loop, listener.port(), metrics));
    loop.run();
}

void test_access_log() {
    int ends[2];
    CHECK(::pipe(ends) == 0);
    {
        const auto log = http::access_log(ends[1]);
        log({.method = "GET", .path = "/a b\nc", .remote_address = "10.0.0.1", .status = 200, .major_version = 2, .duration = 1500us});
        log({.status = 400});
    } // the last copy writes what is left
    ::close(ends[1]);
    std::string out;
    char chunk[1024];
    for (ssize_t n; (n = ::read(ends[0], chunk, sizeof chunk)) > 0;) out.append(chunk, static_cast<std::size_t>(n));
    ::close(ends[0]);
    CHECK(out.find("Z 10.0.0.1 GET /a?b?c 200 1.500ms HTTP/2\n") != std::string::npos);
    CHECK(out.find("Z - - - 400 0.000ms HTTP/1.1\n") != std::string::npos);
    CHECK(std::count(out.begin(), out.end(), '\n') == 2);

    // A reader that is gone, or one that does not read, neither ends nor hangs the program.
    CHECK(::pipe(ends) == 0);
    ::close(ends[0]);
    http::access_log(ends[1])({.status = 200});
    ::close(ends[1]);
    CHECK(::pipe(ends) == 0);
    const auto started = Clock::now();
    {
        const auto log = http::access_log(ends[1]);
        for (int i = 0; i < 20000; ++i) log({.path = std::string(200, 'x'), .status = 200});
    }
    CHECK(Clock::now() - started < 5s);
    ::close(ends[0]);
    ::close(ends[1]);
}

} // namespace

int main() {
    test_wildcard();
    test_cookies();
    test_multipart();
    test_multipart_cut_limits();
    test_rate_limit();
    test_sessions();
    test_service();
    test_shutdown();
    test_run_signal();
    test_monitor();
    test_access_log();
    std::puts("all service tests passed");
}
