#include "ieum/itda/http.hpp"
#include "../src/http_internal.hpp"
#include <arpa/inet.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <netinet/in.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); std::exit(1); } } while (0)

using namespace ieum::itda;
using namespace std::chrono_literals;
using http::Request, http::Response, http::WebSocket;

// What the handlers saw, checked after the server stopped.
struct Seen { int ended = 0, refused = 0, flooded = 0, last_code = 0; };
struct Room { std::vector<WebSocket> members; };

Task<> echo(WebSocket ws, State<Seen> seen) {
    while (auto message = co_await ws.receive()) {
        if (ws.binary()) co_await ws.send_binary(*message);
        else co_await ws.send(*message);
    }
    ++seen->ended;
    seen->last_code = ws.close_code();
    CHECK(!ws.is_open() && !ws.post("late") && !co_await ws.send("late") && !co_await ws.receive());
}

Task<> chat(const Request &request, WebSocket &&ws, State<Room> room) {
    const std::string name = request.param("name");
    room->members.push_back(ws);
    co_await ws.send("joined");
    while (auto message = co_await ws.receive())
        for (auto &member : room->members) member.post(name + ": " + *message);
    std::erase(room->members, ws);
}

Task<> kick(WebSocket ws) {
    co_await ws.receive();
    ws.close(4000, "bye");
    CHECK(!co_await ws.receive() && !ws.post("late"));
}

Task<> greet(Request request, WebSocket ws) { co_await ws.send("hello " + request.header("host")); }

Task<> fail(WebSocket ws) {
    co_await ws.receive();
    throw std::runtime_error("handler failed");
}

// Only sends: it must still learn that the client has gone.
Task<> ticker(WebSocket ws, State<Seen> seen) {
    while (co_await ws.send("tick")) co_await sleep_for(10ms);
    ++seen->ended;
}

Task<> late_reader(WebSocket ws) {
    co_await sleep_for(100ms);
    std::size_t total = 0;
    for (int i = 0; i < 100; ++i) total += (co_await ws.receive()).value_or("").size();
    co_await ws.send(std::to_string(total));
}

Task<> flood(WebSocket ws, State<Seen> seen) {
    const std::string block(100'000, 'f');
    while (ws.post(block)) ++seen->flooded; // the client does not read, so the queue fills up
    CHECK(!co_await ws.receive() && ws.close_code() == 1006);
    ++seen->ended;
}

Task<> second_receive(WebSocket &ws, State<Seen> seen) {
    try { co_await ws.receive(); }
    catch (const std::logic_error &) { ++seen->refused; }
}

Task<> misuse(WebSocket ws, State<Seen> seen) {
    std::thread other([&] {
        try { block_on(ws.receive()); } // only the handler's thread may receive
        catch (const std::logic_error &) { ++seen->refused; }
    });
    other.join();
    EventLoop::current().spawn([](WebSocket ws, State<Seen> seen) -> Task<> {
        co_await sleep_for(10ms);
        co_await second_receive(ws, seen);
    }(ws, seen));
    co_await ws.receive();
    co_await ws.send("done");
}

// Reads one message, then only sends: what the client sends afterwards is never received.
Task<> subscribe(WebSocket ws, State<Seen> seen) {
    co_await ws.receive();
    while (co_await ws.send("news")) co_await sleep_for(100ms);
    ++seen->ended;
    seen->last_code = ws.close_code();
}

Task<> join(Request request, WebSocket ws, http::Group room) {
    const std::string name = request.param("name");
    room.add(ws);
    room.add(ws); // joining twice changes nothing
    co_await ws.send("joined " + std::to_string(room.size()));
    while (auto message = co_await ws.receive()) {
        if (*message == "leave") room.remove(ws);
        else room.post(name + ": " + *message);
    }
}

http::Router websocket_router(State<Seen> seen, State<Room> room) {
    http::Router router;
    router.websocket("/echo", echo, seen).websocket("/chat/:name", chat, room).websocket("/kick", kick).websocket("/greet", greet)
          .websocket("/fail", fail).websocket("/ticker", ticker, seen).websocket("/late", late_reader).websocket("/flood", flood, seen)
          .websocket("/misuse", misuse, seen).websocket("/subscribe", subscribe, seen);
    return router;
}

// A blocking client that writes and reads raw frames.
struct Client {
    int fd = -1;
    std::string buffer;

    explicit Client(std::uint16_t port) {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
        CHECK(::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0);
        const timeval limit{.tv_sec = 5, .tv_usec = 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    }
    ~Client() { drop(); }
    void drop() { if (fd >= 0) ::close(fd); fd = -1; }
    void raw(const std::string &data) {
        for (std::size_t at = 0; at < data.size();) {
            const auto n = ::send(fd, data.data() + at, data.size() - at, MSG_NOSIGNAL);
            if (n <= 0) return;
            at += static_cast<std::size_t>(n);
        }
    }
    bool more() {
        std::array<char, 16384> chunk;
        const auto n = ::recv(fd, chunk.data(), chunk.size(), 0);
        if (n > 0) buffer.append(chunk.data(), static_cast<std::size_t>(n));
        return n > 0;
    }
    std::string head() {
        std::size_t end;
        while ((end = buffer.find("\r\n\r\n")) == std::string::npos) if (!more()) return std::exchange(buffer, {});
        const std::string out = buffer.substr(0, end + 4);
        buffer.erase(0, end + 4);
        return out;
    }
    bool take(std::size_t n, std::string &out) {
        while (buffer.size() < n) if (!more()) return false;
        out = buffer.substr(0, n);
        buffer.erase(0, n);
        return true;
    }
    // True when the server ended TCP cleanly without waiting for this side: a reset or silence is false.
    bool eof() { char byte; return buffer.empty() && ::recv(fd, &byte, 1, 0) == 0; }
    // The next frame from the server as {first byte, payload}; {-1, ""} when the connection ended.
    std::pair<int, std::string> frame() {
        std::string start, extra, payload;
        if (!take(2, start)) return {-1, ""};
        CHECK(!(start[1] & 0x80)); // a server never masks
        std::size_t length = static_cast<unsigned char>(start[1]);
        if (length >= 126) {
            if (!take(length == 126 ? 2 : 8, extra)) return {-1, ""};
            length = 0;
            for (const char c : extra) length = length << 8 | static_cast<unsigned char>(c);
        }
        if (!take(length, payload)) return {-1, ""};
        return {static_cast<unsigned char>(start[0]), payload};
    }
};

std::string frame(int first, const std::string &payload, bool masked = true) {
    std::string out{static_cast<char>(first)};
    const int bit = masked ? 0x80 : 0;
    const std::size_t n = payload.size();
    if (n < 126) out += static_cast<char>(bit | static_cast<int>(n));
    else {
        const int bytes = n <= 0xffff ? 2 : 8;
        out += static_cast<char>(bit | (bytes == 2 ? 126 : 127));
        for (int i = bytes - 1; i >= 0; --i) out += static_cast<char>(n >> (8 * i));
    }
    if (!masked) return out + payload;
    const std::string mask = "\x12\x34\x56\x78";
    out += mask;
    for (std::size_t i = 0; i < n; ++i) out += static_cast<char>(payload[i] ^ mask[i % 4]);
    return out;
}

constexpr int text = 0x81, binary = 0x82, close_frame = 0x88, ping = 0x89, pong = 0x8a;
std::string code_of(int code) { return {static_cast<char>(code >> 8), static_cast<char>(code)}; }

std::string handshake(const std::string &path, const std::string &fields = "Upgrade: websocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Version: 13\r\n") {
    return "GET " + path + " HTTP/1.1\r\nHost: x\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" + fields + "\r\n";
}

std::unique_ptr<Client> open(std::uint16_t port, const std::string &path) {
    auto client = std::make_unique<Client>(port);
    client->raw(handshake(path));
    const auto head = client->head();
    CHECK(head.starts_with("HTTP/1.1 101") && head.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") != std::string::npos);
    return client;
}

// Runs body against a server and stops the loop when it returns.
template <class F> void with_server(State<Seen> seen, http::Timeouts timeouts, F body) {
    State<Room> room;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, websocket_router(seen, room), timeouts));
    std::thread client([&, port = listener.port()] {
        body(port);
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    client.join();
}

void test_messages() {
    State<Seen> seen;
    with_server(seen, {}, [](std::uint16_t port) {
        const auto client = open(port, "/echo");
        for (const std::size_t size : {std::size_t{0}, std::size_t{5}, std::size_t{126}, std::size_t{70'000}, std::size_t{1024 * 1024}}) {
            const std::string message(size, 'm');
            client->raw(frame(text, message));
            CHECK(client->frame() == std::pair(text, message));
        }
        const std::string bytes("\x00\xff\x80", 3);
        client->raw(frame(binary, bytes));
        CHECK(client->frame() == std::pair(binary, bytes));
        // Fragments are joined, and a ping between them is answered at once.
        client->raw(frame(0x01, "frag") + frame(ping, "p") + frame(0x00, "men") + frame(0x80, "ted"));
        CHECK(client->frame() == std::pair(pong, std::string("p")));
        CHECK(client->frame() == std::pair(text, std::string("fragmented")));
        client->raw(frame(pong, "unasked") + frame(text, "\xed\x95\x9c"));
        CHECK(client->frame() == std::pair(text, std::string("\xed\x95\x9c")));
        client->raw(frame(close_frame, code_of(1001) + "gone"));
        CHECK(client->frame() == std::pair(close_frame, code_of(1001)));
        CHECK(client->frame().first == -1);

        Client early(port); // a message sent along with the handshake is not lost
        early.raw(handshake("/echo") + frame(text, "early"));
        CHECK(early.head().starts_with("HTTP/1.1 101"));
        CHECK(early.frame() == std::pair(text, std::string("early")));
        early.raw(frame(close_frame, ""));
        CHECK(early.frame() == std::pair(close_frame, std::string()));
    });
    CHECK(seen->ended == 2 && seen->last_code == 1005);
}

void test_handshake() {
    State<Seen> seen;
    with_server(seen, {}, [](std::uint16_t port) {
        const std::string upgrade = "Upgrade: websocket\r\n", connection = "Connection: Upgrade\r\n", version = "Sec-WebSocket-Version: 13\r\n";
        for (const auto &fields : {connection + version, upgrade + version, upgrade + connection, upgrade + connection + "Sec-WebSocket-Version: 8\r\n",
                                   upgrade + connection + version + "Content-Length: 1\r\n"}) {
            Client client(port);
            client.raw(handshake("/echo", fields + "") + "x");
            const auto head = client.head();
            CHECK(head.starts_with("HTTP/1.1 426") && head.find("Sec-WebSocket-Version: 13\r\n") != std::string::npos);
        }
        Client short_key(port);
        short_key.raw("GET /echo HTTP/1.1\r\nHost: x\r\nSec-WebSocket-Key: abc\r\n" + upgrade + connection + version + "\r\n");
        CHECK(short_key.head().starts_with("HTTP/1.1 426"));
        Client missing(port);
        missing.raw(handshake("/none"));
        CHECK(missing.head().starts_with("HTTP/1.1 404"));
    });
}

void test_violations() {
    State<Seen> seen;
    with_server(seen, {}, [](std::uint16_t port) {
        const std::pair<std::string, int> bad[] = {
            {frame(text, "x", false), 1002}, {frame(0xc1, "x"), 1002}, {frame(0x83, "x"), 1002}, {frame(0x80, "x"), 1002},
            {frame(0x01, "a") + frame(text, "b"), 1002}, {frame(0x09, "x"), 1002}, {frame(ping, std::string(126, 'p')), 1002},
            {frame(close_frame, "x"), 1002}, {frame(close_frame, code_of(1005)), 1002}, {frame(close_frame, code_of(1000) + "\xff"), 1007},
            {frame(text, "\xc0\x80"), 1007}, {frame(text, "\xed\xa0\x80"), 1007}, {frame(text, "\xf4\x90\x80\x80"), 1007}, {frame(text, "\xe2\x82"), 1007},
            {frame(text, std::string(1024 * 1024 + 1, 'x')), 1009}, {frame(0x01, std::string(1024 * 1024, 'x')) + frame(0x80, "x"), 1009},
            {std::string("\x81\xff\xff\xff\xff\xff\xff\xff\xff\xff", 10), 1002}};
        for (const auto &[input, code] : bad) {
            const auto client = open(port, "/echo");
            client->raw(input);
            CHECK(client->frame() == std::pair(close_frame, code_of(code)));
            CHECK(client->eof());
        }

        // What the peer still sends is read, so that no reset takes the close frame with it.
        const auto late = open(port, "/echo");
        late->raw(frame(text, "x", false) + std::string(4 * 1024 * 1024, 'z'));
        late->raw(frame(close_frame, code_of(1002)));
        CHECK(late->frame() == std::pair(close_frame, code_of(1002)));
        CHECK(late->eof());

        // But not for long: a peer that goes on sending is cut off.
        const auto endless = open(port, "/echo");
        endless->raw(frame(text, "x", false));
        CHECK(endless->frame() == std::pair(close_frame, code_of(1002)));
        CHECK(endless->eof());
        const auto start = Clock::now();
        while (::send(endless->fd, "more", 4, MSG_NOSIGNAL) > 0 && Clock::now() - start < 4s) std::this_thread::sleep_for(10ms);
        CHECK(Clock::now() - start < 3s);
    });
    CHECK(seen->ended == 19);
}

// The client does the same when the server is the one that breaks the protocol.
void test_client_violation() {
    const int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    socklen_t size = sizeof address;
    CHECK(::bind(listener, reinterpret_cast<const sockaddr *>(&address), size) == 0 && ::listen(listener, 1) == 0);
    CHECK(::getsockname(listener, reinterpret_cast<sockaddr *>(&address), &size) == 0);
    std::thread server([&] {
        const int fd = ::accept(listener, nullptr, nullptr);
        const timeval limit{.tv_sec = 5, .tv_usec = 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
        std::string in;
        std::array<char, 4096> chunk;
        const auto more = [&] {
            const auto n = ::recv(fd, chunk.data(), chunk.size(), 0);
            if (n > 0) in.append(chunk.data(), static_cast<std::size_t>(n));
            return n;
        };
        while (in.find("\r\n\r\n") == std::string::npos) CHECK(more() > 0);
        const auto at = in.find(": ", in.find("ec-WebSocket-Key")) + 2;
        const std::string key = in.substr(at, in.find('\r', at) - at);
        in.clear();
        const std::string reply = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                                  http::detail::websocket_accept(key) + "\r\n\r\n" + frame(text, "x"); // a server must not mask
        CHECK(::send(fd, reply.data(), reply.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(reply.size()));
        ssize_t n;
        while ((n = more()) > 0) {}
        CHECK(n == 0 && in.size() == 8 && static_cast<unsigned char>(in[0]) == close_frame); // a masked close frame, then the end
        ::close(fd);
    });
    block_on([](std::uint16_t port) -> Task<> {
        WebSocket ws = co_await http::connect_websocket("ws://127.0.0.1:" + std::to_string(port) + "/");
        CHECK(!co_await ws.receive() && ws.close_code() == 1002);
        co_await sleep_for(100ms);
    }(ntohs(address.sin_port)));
    server.join();
    ::close(listener);
}

void test_endings() {
    State<Seen> seen;
    with_server(seen, {}, [](std::uint16_t port) {
        const auto kicked = open(port, "/kick");
        kicked->raw(frame(text, "x"));
        CHECK(kicked->frame() == std::pair(close_frame, code_of(4000) + "bye"));
        kicked->raw(frame(close_frame, code_of(4000)));
        CHECK(kicked->frame().first == -1);

        const auto greeted = open(port, "/greet"); // returning closes normally
        CHECK(greeted->frame() == std::pair(text, std::string("hello x")));
        CHECK(greeted->frame() == std::pair(close_frame, code_of(1000)));
        greeted->raw(frame(close_frame, code_of(1000)));
        CHECK(greeted->frame().first == -1);

        const auto failed = open(port, "/fail");
        failed->raw(frame(text, "x"));
        CHECK(failed->frame() == std::pair(close_frame, code_of(1011)));
        failed->drop();

        open(port, "/echo")->drop();
        const auto ticking = open(port, "/ticker");
        CHECK(ticking->frame() == std::pair(text, std::string("tick")));
        ticking->drop();
        std::this_thread::sleep_for(100ms);
    });
    CHECK(seen->ended == 2 && seen->last_code == 1006);
}

void test_chat() {
    State<Seen> seen;
    with_server(seen, {}, [](std::uint16_t port) {
        const auto amy = open(port, "/chat/amy");
        CHECK(amy->frame().second == "joined");
        const auto bo = open(port, "/chat/bo");
        CHECK(bo->frame().second == "joined");
        amy->raw(frame(text, "hi"));
        CHECK(amy->frame().second == "amy: hi" && bo->frame().second == "amy: hi");
        amy->drop();
        std::this_thread::sleep_for(50ms);
        bo->raw(frame(text, "still here"));
        CHECK(bo->frame().second == "bo: still here");
    });
}

void test_limits_and_misuse() {
    State<Seen> seen;
    with_server(seen, {.write = 200ms}, [](std::uint16_t port) {
        const auto late = open(port, "/late"); // far more than the inbox holds waits in the socket, nothing is lost
        const std::string message = frame(binary, std::string(100'000, 'q'));
        for (int i = 0; i < 100; ++i) late->raw(message);
        CHECK(late->frame().second == "10000000");

        const auto slow = open(port, "/flood");
        std::this_thread::sleep_for(100ms);
        while (slow->frame().first != -1) {}

        const auto misused = open(port, "/misuse");
        std::this_thread::sleep_for(50ms);
        misused->raw(frame(text, "x"));
        CHECK(misused->frame().second == "done");

        const auto silent = open(port, "/greet"); // never answers the close
        CHECK(silent->frame().second == "hello x" && silent->frame().first == close_frame);
        CHECK(silent->frame().first == -1);
    });
    CHECK(seen->flooded > 0 && seen->flooded < 100 && seen->ended == 1 && seen->refused == 2);
}

// A handler that does not read its messages still answers pings and the closing handshake.
void test_unread_messages() {
    State<Seen> seen;
    with_server(seen, {.write = 200ms}, [](std::uint16_t port) {
        const std::string message = frame(binary, std::string(100'000, 'u'));
        const auto sender = open(port, "/ticker"); // never receives: the messages are dropped
        for (int i = 0; i < 30; ++i) sender->raw(message);
        sender->raw(frame(ping, "alive?"));
        std::pair<int, std::string> got;
        while ((got = sender->frame()).first == text) {}
        CHECK(got == std::pair(pong, std::string("alive?")));
        sender->raw(frame(close_frame, code_of(1000)));
        while ((got = sender->frame()).first == text) {}
        CHECK(got == std::pair(close_frame, code_of(1000)));

        const auto stopped = open(port, "/subscribe"); // received once and then stopped: closed, not silently dropped
        for (int i = 0; i < 31; ++i) stopped->raw(message);
        while ((got = stopped->frame()).first == text) {}
        CHECK(got == std::pair(close_frame, code_of(1008) + "messages not read"));
        stopped->raw(frame(close_frame, code_of(1008)));
        while (stopped->frame().first != -1) {}
        std::this_thread::sleep_for(300ms); // the handlers learn of it at their next send, up to 100 ms later
    });
    CHECK(seen->ended == 2);
}

void test_origin() {
    const auto status = [](std::uint16_t port, const std::string &origin) {
        Client client(port);
        client.raw(handshake("/echo", "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nOrigin: " + origin + "\r\n"));
        return client.head().substr(9, 3);
    };
    for (const auto &allowed : {std::string(), std::string("https://app.example"), std::string("*")}) {
        State<Seen> seen;
        http::Router router;
        router.websocket("/echo", echo, seen);
        if (!allowed.empty()) router.allow_origin(allowed);
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        loop.spawn(http::serve(loop, listener, std::move(router)));
        std::thread client([&, port = listener.port()] {
            CHECK(status(port, "http://x") == "101" && status(port, "https://X") == "101"); // the Host of the request
            CHECK(status(port, "https://app.example") == (allowed.empty() ? "403" : "101"));
            for (const char *other : {"https://evil.example", "http://x:81", "http://x.evil.example", "null"})
                CHECK(status(port, other) == (allowed == "*" ? "101" : "403"));
            std::this_thread::sleep_for(50ms);
            loop.stop();
        });
        loop.run();
        client.join();
    }
}

// Two loops on their own threads, as with Options::threads, and a Group that spans them.
void test_threads() {
    http::Group room;
    http::Router router;
    router.websocket("/join/:name", join, room);
    EventLoop first, second;
    TcpListener one(first, "127.0.0.1", 0), two(second, "127.0.0.1", 0);
    first.spawn(http::serve(first, one, router));
    second.spawn(http::serve(second, two, router));
    std::thread a([&] { first.run(); }), b([&] { second.run(); });
    {
        const auto amy = open(one.port(), "/join/amy");
        CHECK(amy->frame().second == "joined 1");
        const auto bo = open(two.port(), "/join/bo");
        CHECK(bo->frame().second == "joined 2");
        for (int i = 0; i < 200; ++i) {
            amy->raw(frame(text, std::to_string(i)));
            CHECK(amy->frame().second == "amy: " + std::to_string(i) && bo->frame().second == "amy: " + std::to_string(i));
        }
        CHECK(room.post("from outside") == 2); // from a thread without a loop
        CHECK(amy->frame().second == "from outside" && bo->frame().second == "from outside");

        std::vector<WebSocket> members = room.members();
        CHECK(members.size() == 2);
        block_on([](std::vector<WebSocket> members) -> Task<> { // send() waits on one loop for a write on another
            for (auto &member : members) CHECK(member.is_open() && co_await member.send("sent across") && member.close_code() == 0);
        }(members));
        CHECK(amy->frame().second == "sent across" && bo->frame().second == "sent across");

        bo->raw(frame(text, "leave"));
        std::this_thread::sleep_for(50ms);
        CHECK(room.post("one left") == 1);
        CHECK(amy->frame().second == "one left");
        members.front().close(4001, "across");
        members.back().close(4001, "across");
        CHECK(amy->frame() == std::pair(close_frame, code_of(4001) + "across"));
        CHECK(bo->frame().first == close_frame);
        std::this_thread::sleep_for(50ms);
        CHECK(room.size() == 0 && !members.front().post("late") && members.front().close_code() == 4001);
        CHECK(!block_on(members.front().send("late")));
    }
    std::this_thread::sleep_for(50ms);
    first.stop();
    second.stop();
    a.join();
    b.join();
}

// Several members on each of two loops: every one gets every message of a Group, in order.
void test_group_across_threads() {
    http::Group room;
    http::Router router;
    router.websocket("/join/:name", join, room);
    EventLoop first, second;
    TcpListener one(first, "127.0.0.1", 0), two(second, "127.0.0.1", 0);
    first.spawn(http::serve(first, one, router));
    second.spawn(http::serve(second, two, router));
    std::thread a([&] { first.run(); }), b([&] { second.run(); });
    {
        std::vector<std::unique_ptr<Client>> clients;
        for (int i = 0; i < 6; ++i) {
            clients.push_back(open(i % 2 ? two.port() : one.port(), "/join/m"));
            CHECK(clients.back()->frame().second == "joined " + std::to_string(i + 1));
        }
        for (int i = 0; i < 100; ++i) CHECK(room.post(std::to_string(i)) == 6);
        CHECK(room.post_binary("bytes") == 6);
        for (auto &client : clients) {
            for (int i = 0; i < 100; ++i) CHECK(client->frame().second == std::to_string(i));
            CHECK(client->frame() == std::pair(binary, std::string("bytes")));
        }
    }
    std::this_thread::sleep_for(50ms);
    CHECK(room.post("nobody") == 0);
    first.stop();
    second.stop();
    a.join();
    b.join();
}

// A loop that does not run must not collect posted messages without bound: its connections are ended at max_send_queue.
void test_post_to_stalled_loop() {
    http::Group room;
    http::Router router;
    router.websocket("/join/:name", join, room);
    EventLoop stalled, running;
    TcpListener one(stalled, "127.0.0.1", 0), two(running, "127.0.0.1", 0);
    const http::Limits small{.max_send_queue = 4096};
    stalled.spawn(http::serve(stalled, one, router, {}, small));
    running.spawn(http::serve(running, two, router, {}, small));
    std::thread a([&] { stalled.run(); }), b([&] { running.run(); });
    {
        const auto amy = open(one.port(), "/join/amy");
        CHECK(amy->frame().second == "joined 1");
        const auto bo = open(two.port(), "/join/bo");
        CHECK(bo->frame().second == "joined 2");
        std::vector<WebSocket> members = room.members();
        std::atomic<bool> blocked{false}, release{false};
        stalled.remote().call([&] {
            blocked = true;
            while (!release) std::this_thread::sleep_for(1ms);
        });
        while (!blocked) std::this_thread::sleep_for(1ms);
        const std::string message(1000, 'm');
        for (int i = 0; i < 3; ++i) CHECK(members.front().post(message));
        CHECK(!members.front().post(message) && !members.front().is_open() && members.front().close_code() == 1006);
        CHECK(room.post(message) == 1); // the other loop goes on
        CHECK(bo->frame().second == message);
        release = true;
        int opcode = 0;
        for (int i = 0; i < 8 && opcode != -1; ++i) opcode = amy->frame().first;
        CHECK(opcode == -1);
        // Messages that arrive are no longer counted.
        for (int i = 0; i < 20; ++i) {
            CHECK(room.post(message) == 1);
            CHECK(bo->frame().second == message);
        }
    }
    std::this_thread::sleep_for(50ms);
    stalled.stop();
    running.stop();
    a.join();
    b.join();
}

void test_keepalive() {
    State<Seen> seen;
    with_server(seen, {.handler = 20ms, .ping = 100ms}, [](std::uint16_t port) {
        const auto alive = open(port, "/echo");
        for (int i = 0; i < 4; ++i) {
            CHECK(alive->frame().first == ping);
            alive->raw(frame(pong, ""));
        }
        CHECK(alive->frame().first == ping); // and now no answer
        CHECK(alive->frame().first == -1);
    });
    CHECK(seen->ended == 1 && seen->last_code == 1006);
}

// Destroying the loop with open connections must not touch freed memory.
void test_destroy_loop_with_open_connections() {
    State<Seen> seen;
    std::vector<std::unique_ptr<Client>> clients;
    State<Room> room;
    {
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        loop.spawn(http::serve(loop, listener, websocket_router(seen, room)));
        std::thread client([&, port = listener.port()] {
            for (const char *path : {"/echo", "/chat/a", "/ticker", "/late"}) clients.push_back(open(port, path));
            std::this_thread::sleep_for(50ms);
            loop.stop();
        });
        loop.run();
        client.join();
    }
}

// http2: everything once more over HTTP/2 (extended CONNECT).
Task<> client_checks(EventLoop &loop, std::uint16_t port, State<Seen> seen, bool http2) {
    const std::string base = "ws://127.0.0.1:" + std::to_string(port);
    {
        http::ClientOptions options{.http2 = http2};
        options.protocols = {"unknown", "v2", "chat"};
        WebSocket ws = co_await http::connect_websocket(base + "/echo", options);
        CHECK(ws.protocol() == "chat" && ws.is_open()); // the server's first choice among those offered
        for (const std::size_t size : {std::size_t{0}, std::size_t{5}, std::size_t{126}, std::size_t{70'000}, std::size_t{1024 * 1024}}) {
            const std::string message(size, 'm');
            CHECK(co_await ws.send(message));
            const auto back = co_await ws.receive();
            CHECK(back && *back == message && !ws.binary());
        }
        CHECK(co_await ws.send_binary(std::string("\x00\xff", 2)));
        CHECK(co_await ws.receive() == std::string("\x00\xff", 2) && ws.binary());
        ws.close(4001, "done");
        CHECK(!co_await ws.receive() && !ws.post("late") && ws.close_code() == 4001);
    }
    {
        WebSocket ws = co_await http::connect_websocket(base + "/echo", {.http2 = http2});
        CHECK(ws.protocol().empty() && ws.post("one"));
        CHECK(co_await ws.receive() == "one");
    } // dropping the last copy closes the connection
    co_await sleep_for(100ms);
    CHECK(seen->ended == 2 && seen->last_code == 1000);
    {
        WebSocket ws = co_await http::connect_websocket(base + "/greet", {.http2 = http2}); // the server closes right after its message
        co_await sleep_for(50ms);
        const auto greeting = co_await ws.receive();
        CHECK(greeting && greeting->starts_with("hello 127.0.0.1:"));
        CHECK(!co_await ws.receive() && ws.close_code() == 1000);
    }
    {
        http::ClientOptions small{.http2 = http2};
        small.max_response_body = 10;
        WebSocket ws = co_await http::connect_websocket(base + "/echo", small);
        CHECK(co_await ws.send(std::string(11, 'x')));
        CHECK(!co_await ws.receive() && ws.close_code() == 1009);
    }
    const auto refused = [&](std::string url, http::ClientOptions options) -> Task<std::string> {
        try { co_await http::connect_websocket(url, options); } catch (const std::exception &e) { co_return e.what(); }
        co_return "";
    };
    CHECK((co_await refused(base + "/nothing", {.http2 = http2})).find("HTTP 404") != std::string::npos);
    CHECK((co_await refused("http://127.0.0.1/", {})).find("ws://") != std::string::npos);
    http::ClientOptions bad;
    bad.headers = {{"Sec-WebSocket-Key", "x"}};
    CHECK(!(co_await refused(base + "/echo", bad)).empty());
    bad = {};
    bad.protocols = {"a b"};
    CHECK(!(co_await refused(base + "/echo", bad)).empty());
    http::ClientOptions origin{.http2 = http2};
    origin.headers = {{"Origin", "http://elsewhere.example"}};
    CHECK((co_await refused(base + "/echo", origin)).find("HTTP 403") != std::string::npos);
    loop.stop();
}

void test_client(bool http2) {
    State<Seen> seen;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.subprotocol("chat").subprotocol("v2");
    router.websocket("/echo", echo, seen);
    router.websocket("/greet", greet);
    CHECK([&] { try { router.subprotocol("a,b"); } catch (const std::invalid_argument &) { return true; } return false; }());
    loop.spawn(http::serve(loop, listener, router));
    loop.spawn(client_checks(loop, listener.port(), seen, http2));
    loop.run();
}

// The same with client sockets over HTTP/2, one of them in the middle of sending to a server that does not read.
Task<> open_and_stay(EventLoop &loop, std::string url, std::vector<WebSocket> &kept) {
    kept.push_back(co_await http::connect_websocket(url + "/echo", {.http2 = true}));
    kept.push_back(co_await http::connect_websocket(url + "/echo", {.http2 = true}));
    for (int i = 0; i < 8; ++i) kept[1].post(std::string(512 * 1024, 'x'));
    co_await sleep_for(10ms);
    loop.stop();
}

void test_destroy_loop_with_http2_client() {
    State<Seen> seen;
    std::vector<WebSocket> kept;
    {
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        http::Router router;
        router.websocket("/echo", echo, seen);
        loop.spawn(http::serve(loop, listener, router));
        loop.spawn(open_and_stay(loop, "ws://127.0.0.1:" + std::to_string(listener.port()), kept));
        loop.run();
    }
    for (auto &ws : kept) CHECK(!ws.post("after the loop"));
}

int main() {
    test_handshake();
    test_messages();
    test_violations();
    test_client_violation();
    test_endings();
    test_chat();
    test_limits_and_misuse();
    test_unread_messages();
    test_origin();
    test_threads();
    test_group_across_threads();
    test_post_to_stalled_loop();
    test_keepalive();
    test_destroy_loop_with_open_connections();
    test_client(false);
    test_client(true);
    test_destroy_loop_with_http2_client();
    std::puts("all websocket tests passed");
}
