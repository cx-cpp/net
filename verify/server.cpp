// A server with the features to check switched on; check.py starts it and talks to it with other programs.
// It listens on 127.0.0.1 only. usage: itda_verify_server <port> <certificate dir> <public dir>
// port: HTTP, port+1: HTTPS asking for client certificates, port+2: HTTPS whose certificate is revoked, port+3: HTTPS with kTLS,
// port+4: HTTPS whose certificate is read again by /reload.
#include <ieum/itda.hpp>
#include <ieum/itda/compress.hpp>
#include <ieum/itda/password.hpp>
#include <ieum/itda/tls.hpp>
#include <cstdio>
#include <set>

using namespace ieum::itda;
using http::Request, http::Response;

Response hello() { return Response::text("hello\n"); }
Response whoami(Request request) { return Response::text("client=[" + request.client_name + "]\n"); }

struct Line { std::string item; int count = 0; std::optional<std::string> note; };
ITDA_JSON(Line, item, count, note)
struct Order { std::string customer; std::vector<Line> lines; };
ITDA_JSON(Order, customer, lines)

// Reads an Order from the body and answers it back with the count added up.
Response order(Request request) {
    const Order received = request.json<Order>();
    int total = 0;
    for (const Line &line : received.lines) total += line.count;
    return Response::json(Json{{"order", received}, {"total", total}});
}

Async<> echo(http::WebSocket socket) {
    while (auto message = co_await socket.receive()) co_await socket.send(*message);
}

// Uses the HTTP client on ?url= and reports what it got: ?max= body limit, ?ca= and ?crl= for https, ?http2=1,
// ?send= bytes to POST, ?timeout= in milliseconds.
Async<Response> get(Request request) {
    http::ClientOptions options;
    options.max_response_body = static_cast<std::size_t>(request.query_int("max", 1024 * 1024));
    options.ca_file = request.query("ca");
    options.crl_file = request.query("crl");
    options.http2 = request.query_int("http2") != 0;
    options.require_ocsp = request.query_int("ocsp") != 0;
    options.unix_socket = request.query("unix");
    options.timeout = std::chrono::milliseconds(request.query_int("timeout", 5000));
    options.headers = {{"X-Token", "abc"}};
    const std::string body(static_cast<std::size_t>(request.query_int("send")), 'u');
    try {
        const auto reply = body.empty() ? co_await http::get(request.query("url"), options) : co_await http::post(request.query("url"), body, options);
        co_return Response::text("status=" + std::to_string(reply.status) + " bytes=" + std::to_string(reply.body.size()) + " start=" + reply.body.substr(0, 40));
    } catch (const std::exception &error) { co_return Response::text(std::string("error=") + error.what()); }
}

// A JSON answer large and repetitive enough to be worth compressing.
Response report() {
    Json list = Json::array();
    for (int i = 0; i < 500; ++i) list.push_back(Json{{"id", i}, {"state", "ok"}});
    return Response::json(list);
}

struct Shared { std::optional<http::Client> client; }; // one Client for every /burst

Async<> one(const http::Client &client, std::string url, std::vector<std::string> &answers) {
    try {
        const auto reply = co_await client.get(url);
        answers.push_back(reply.header("x-session") + " " + reply.body);
    } catch (const std::exception &error) { answers.push_back(std::string("error=") + error.what()); }
}

// Sends ?url= once, then ?n= more of it at the same time, all through one HTTP/2 Client, and reports the connections used.
Async<Response> burst(Request request, State<Shared> shared) {
    const http::Client &client = *shared->client;
    const std::string url = request.query("url");
    const auto count = static_cast<std::size_t>(request.query_int("n", 1));
    std::vector<std::string> answers;
    co_await one(client, url, answers);
    const auto start = Clock::now();
    for (std::size_t i = 0; i < count; ++i) EventLoop::current().spawn(one(client, url, answers));
    while (answers.size() < count + 1) co_await sleep_for(std::chrono::milliseconds(5));
    const auto taken = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
    std::set<std::string> different(answers.begin(), answers.end());
    std::string out = "requests=" + std::to_string(answers.size()) + " ms=" + std::to_string(taken) + " answers:";
    for (const auto &answer : different) out += " [" + answer + "]";
    co_return Response::text(std::move(out));
}

// Uses the WebSocket client on ?url=, offering the subprotocol "chat": sends 5000 bytes and waits for them to come back.
Async<Response> ws_client(Request request) {
    http::ClientOptions options;
    options.protocols = {"chat"};
    options.ca_file = request.query("ca");
    options.http2 = request.query_int("http2") != 0;
    try {
        auto socket = co_await http::connect_websocket(request.query("url"), options);
        const std::string message(5000, 'z');
        co_await socket.send(message);
        const auto back = co_await socket.receive();
        co_return Response::text("protocol=" + socket.protocol() + " echoed=" + (back == message ? "yes" : "no"));
    } catch (const std::exception &error) { co_return Response::text(std::string("error=") + error.what()); }
}

// Sends a line to ?port=, closes only its sending side and reads the answer.
Async<Response> half_close(Request request) {
    TcpStream stream = co_await connect("127.0.0.1", static_cast<std::uint16_t>(request.query_int("port")));
    const std::string line = "question\n";
    co_await stream.write_all(std::as_bytes(std::span(line)));
    stream.shutdown_send();
    std::string answer;
    char buffer[256];
    while (const auto n = co_await stream.read_some(std::as_writable_bytes(std::span(buffer)), Clock::now() + std::chrono::seconds(2))) answer.append(buffer, n);
    co_return Response::text("answer=" + answer);
}

// What a service needs: a login cookie, a path behind it, a wildcard route, uploads and shutdown.
std::optional<Response> require_login(Request request) {
    if (request.path().starts_with("/private") && request.cookie("session") != "ok") return Response::text("login first\n", 401);
    return std::nullopt;
}
Response login() {
    Response response = Response::text("ok\n");
    response.set_cookie({.name = "session", .value = "ok", .max_age = std::chrono::hours(1), .secure = true});
    return response;
}
Response mine() { return Response::text("yours\n"); }
Response rest(Request request) { return Response::text("path=[" + request.param("path") + "]\n"); }
Response address(Request request) { return Response::text(request.remote_address); }

// For every part: its field, file name, length and the sum of its bytes.
Async<Response> upload(Request request, http::Body body) {
    http::Multipart form(request, std::move(body));
    std::string out;
    while (const auto part = co_await form.next()) {
        std::size_t length = 0, sum = 0;
        while (const auto piece = co_await form.read()) {
            length += piece->size();
            for (const char c : *piece) sum += static_cast<unsigned char>(c);
        }
        out += part->name + "|" + part->filename + "|" + std::to_string(length) + "|" + std::to_string(sum) + "\n";
    }
    co_return Response::text(out);
}

Async<Response> slowly() {
    co_await sleep_for(std::chrono::milliseconds(500));
    co_return Response::text("finished\n");
}
Async<> finish() {
    const bool all = co_await http::shutdown(std::chrono::seconds(3));
    std::printf("shutdown %s\n", all ? "complete" : "timed out");
    std::fflush(stdout);
    EventLoop::current().stop();
}
Response drain() {
    EventLoop::current().spawn(finish());
    return Response::text("draining\n");
}
struct Certificate { std::optional<std::shared_ptr<TlsContext>> context; };
Response reload(State<Certificate> live) {
    try { (*live->context)->reload(); }
    catch (const std::exception &error) { return Response::text(std::string("error=") + error.what()); }
    return Response::text("reloaded");
}

// Sessions: the password of the only user is hashed when it logs in first, as a signup would have done.
struct Accounts { std::optional<std::string> stored; };
Async<Response> signup(Request request, State<Accounts> accounts) {
    accounts->stored = co_await hash_password(request.body);
    co_return Response::text(*accounts->stored);
}
Async<Response> enter(Request request, State<Accounts> accounts, http::Sessions sessions) {
    if (!co_await verify_password(request.body, accounts->stored.value_or(""))) co_return Response::text("wrong\n", 401);
    Response response = Response::text("welcome\n");
    sessions.start(response, Json{{"user", "kim"}});
    co_return response;
}
Response me(Request request, http::Sessions sessions) {
    const auto session = sessions.get(request);
    return session ? Response::json(*session) : Response::text("who?\n", 401);
}
Response leave(Request request, http::Sessions sessions) {
    Response response = Response::text("bye\n");
    sessions.end(request, response);
    return response;
}
Response limited() { return Response::text("in\n"); }

// Answers each datagram with the same bytes.
Task<> udp_echo(UdpSocket &socket) {
    while (true) {
        const Datagram in = co_await socket.receive();
        co_await socket.send_to(in.data, in.host, in.port);
    }
}

int main(int argc, char **argv) {
    if (argc != 4) return std::fputs("usage: itda_verify_server <port> <certificate dir> <public dir>\n", stderr), 2;
    const auto port = static_cast<std::uint16_t>(std::stoi(argv[1]));
    const std::string certs = std::string(argv[2]) + "/";

    http::Router router;
    const State<Shared> shared;
    shared->client.emplace(http::ClientOptions{.ca_file = certs + "ca.pem", .http2 = true});
    const State<Certificate> live;
    live->context = std::make_shared<TlsContext>(certs + "live.pem", certs + "live.key");
    router.use(http::cors({.origins = {"https://app.example"}, .credentials = true}));
    router.use(require_login);
    router.use(http::rate_limit({.requests = 3, .per = std::chrono::minutes(1),
                                 .key = [](const Request &r) { return r.path() == "/limited" ? r.remote_address : std::string(); }}));
    const State<Accounts> accounts;
    const http::Sessions sessions({.cookie = "sid", .secure = false});
    router.post("/signup", signup, accounts).post("/enter", enter, accounts, sessions).get("/me", me, sessions).post("/leave", leave, sessions);
    router.get("/limited", limited);
    router.post("/login", login).get("/private/me", mine).get("/files/*path", rest).get("/address", address).post("/upload", upload);
    router.get("/slow", slowly).get("/drain", drain).get("/reload", reload, live);
    router.get("/burst", burst, shared);
    router.get("/hello", hello).get("/whoami", whoami).get("/get", get).get("/ws-client", ws_client).get("/half", half_close).get("/report", report);
    router.post("/orders", order);
    router.subprotocol("chat").websocket("/ws", echo);
    router.files("/static", argv[3], "max-age=60");

    TlsContext asking(certs + "server.pem", certs + "server.key");
    asking.request_client_certificate(certs + "ca.pem");
    asking.add_revocation_list(certs + "ca.crl");
    TlsContext revoked(certs + "revoked.pem", certs + "revoked.key");
    asking.staple_ocsp(certs + "server.ocsp");
    revoked.staple_ocsp(certs + "revoked.ocsp");
    TlsContext kernel(certs + "server.pem", certs + "server.key");
    std::printf("ktls %s\n", kernel.enable_ktls() ? "yes" : "no");

    EventLoop loop;
    TcpListener plain(loop, "127.0.0.1", port), tls(loop, "127.0.0.1", port + 1), bad(loop, "127.0.0.1", port + 2), ktls(loop, "127.0.0.1", port + 3);
    loop.spawn(http::serve(loop, plain, router));
    loop.spawn(http::serve_tls(loop, tls, asking, router));
    loop.spawn(http::serve_tls(loop, bad, revoked, router));
    loop.spawn(http::serve_tls(loop, ktls, kernel, router));
    TcpListener renewed(loop, "127.0.0.1", port + 4);
    loop.spawn(http::serve_tls(loop, renewed, **live->context, router));
    TcpListener local(loop, "unix:" + certs + "itda.sock", 0);
    loop.spawn(http::serve(loop, local, router));
    UdpSocket datagrams(loop, "::", port);
    loop.spawn(udp_echo(datagrams));
    std::printf("listening on 127.0.0.1:%d (http), :%d and :%d (https)\n", port, port + 1, port + 2);
    std::fflush(stdout);
    loop.run();
}
