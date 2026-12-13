// What a service needs around its routes: wildcards, cookies, middleware, CORS, uploads, body limits and shutdown.
#include "ieum/itda/http.hpp"
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>

using namespace ieum::itda;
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

} // namespace

int main() {
    test_wildcard();
    test_cookies();
    test_multipart();
    test_rate_limit();
    test_sessions();
    test_service();
    test_shutdown();
    test_run_signal();
    std::puts("all service tests passed");
}
