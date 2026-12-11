#include "../src/hpack.hpp"
#include "ieum/itda/http.hpp"
#include <arpa/inet.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); std::exit(1); } } while (0)

using namespace ieum::itda;
using namespace std::chrono_literals;
using http::Request, http::Response;

std::string unhex(std::string_view hex) {
    std::string out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) out += static_cast<char>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16));
    return out;
}

std::vector<std::pair<std::string, std::string>> decode(http::detail::HpackDecoder &decoder, const std::string &block) {
    std::vector<http::Header> fields;
    bool too_large = false;
    CHECK(decoder.decode(block, fields, 65536, too_large) && !too_large);
    std::vector<std::pair<std::string, std::string>> out;
    for (auto &f : fields) out.emplace_back(f.name, f.value);
    return out;
}

// The request examples with Huffman coding of RFC 7541 C.4 share one dynamic table.
void test_hpack() {
    using Fields = std::vector<std::pair<std::string, std::string>>;
    http::detail::HpackDecoder decoder;
    CHECK((decode(decoder, unhex("828684418cf1e3c2e5f23a6ba0ab90f4ff")) == Fields{{":method", "GET"}, {":scheme", "http"}, {":path", "/"}, {":authority", "www.example.com"}}));
    CHECK((decode(decoder, unhex("828684be5886a8eb10649cbf")) == Fields{{":method", "GET"}, {":scheme", "http"}, {":path", "/"}, {":authority", "www.example.com"}, {"cache-control", "no-cache"}}));
    CHECK((decode(decoder, unhex("828785bf408825a849e95ba97d7f8925a849e95bb8e8b4bf")) == Fields{{":method", "GET"}, {":scheme", "https"}, {":path", "/index.html"}, {":authority", "www.example.com"}, {"custom-key", "custom-value"}}));
    CHECK(http::detail::huffman_decode(unhex("9d29ad171863c78f0b97c8e9ae82ae43d3")) == "https://www.example.com");
    CHECK(!http::detail::huffman_decode(unhex("ffffffff")) && !http::detail::huffman_decode(unhex("00"))); // EOS, and padding that is not ones

    std::string block;
    const Fields sent{{":status", "200"}, {":status", "418"}, {"content-type", "text/plain"}, {"x-long", std::string(300, 'v')}};
    for (const auto &[name, value] : sent) http::detail::hpack_encode(block, name, value);
    http::detail::HpackDecoder other;
    CHECK(decode(other, block) == sent);

    std::vector<http::Header> fields;
    bool too_large = false;
    for (const char *bad : {"80", "ff00", "be", "40", "3fe21f", "8220", "0085ffffffffff"}) CHECK(!other.decode(unhex(bad), fields, 65536, too_large));
}

Response hello() { return Response::text("hello\n"); }
Response echo(Request request) {
    return Response{.headers = {{"X-Version", std::to_string(request.major_version)}}, .body = request.method + " " + request.target + " " + request.header("host") + " " + request.header("cookie") + " " + request.body};
}
Task<Response> slow() { co_await sleep_for(100ms); co_return Response::text("slow\n"); }
Task<Response> stuck() { co_await sleep_for(300ms); co_return Response::text("never seen\n"); }
Response big() { return Response::text(std::string(200'000, 'b')); }
Response boom() { throw std::runtime_error("boom"); }

http::Router routes() {
    http::Router router;
    router.get("/", hello).post("/echo", echo).get("/echo", echo).get("/slow", slow).get("/stuck", stuck).get("/big", big).get("/boom", boom);
    return router;
}

struct Frame { int type = -1, flags = 0; std::uint32_t stream = 0; std::string payload; };
enum { data = 0, headers = 1, rst = 3, settings = 4, ping = 6, goaway = 7, window_update = 8, continuation = 9 };

std::string u32(std::uint32_t v) { return {static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)}; }
std::string frame(int type, int flags, std::uint32_t stream, const std::string &payload) {
    const auto n = static_cast<std::uint32_t>(payload.size());
    return u32(n).substr(1) + static_cast<char>(type) + static_cast<char>(flags) + u32(stream) + payload;
}
std::string head(const std::string &method, const std::string &path, const std::vector<std::pair<std::string, std::string>> &extra = {}) {
    std::string block;
    for (const auto &[name, value] : std::vector<std::pair<std::string, std::string>>{{":method", method}, {":scheme", "http"}, {":path", path}, {":authority", "x"}}) http::detail::hpack_encode(block, name, value);
    for (const auto &[name, value] : extra) http::detail::hpack_encode(block, name, value);
    return block;
}
std::string get(std::uint32_t stream, const std::string &path) { return frame(headers, 5, stream, head("GET", path)); }

struct Client {
    int fd;
    std::string buffer;
    http::detail::HpackDecoder decoder;

    explicit Client(std::uint16_t port, const std::string &first_settings = {}) {
        fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
        CHECK(::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0);
        const timeval limit{.tv_sec = 5, .tv_usec = 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
        send("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n" + frame(settings, 0, 0, first_settings));
    }
    ~Client() { ::close(fd); }
    void send(const std::string &bytes) { CHECK(::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(bytes.size())); }
    bool more() {
        std::array<char, 16384> chunk;
        const auto n = ::recv(fd, chunk.data(), chunk.size(), 0);
        if (n > 0) buffer.append(chunk.data(), static_cast<std::size_t>(n));
        return n > 0;
    }
    // The next frame, skipping SETTINGS and WINDOW_UPDATE; type -1 when the connection ended.
    Frame next() {
        while (true) {
            while (buffer.size() < 9) if (!more()) return {};
            const auto byte = [&](int i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(buffer[static_cast<std::size_t>(i)])); };
            const std::size_t length = byte(0) << 16 | byte(1) << 8 | byte(2);
            while (buffer.size() < 9 + length) if (!more()) return {};
            Frame out{static_cast<int>(byte(3)), static_cast<int>(byte(4)), (byte(5) << 24 | byte(6) << 16 | byte(7) << 8 | byte(8)), buffer.substr(9, length)};
            buffer.erase(0, 9 + length);
            if (out.type != settings && out.type != window_update) return out;
        }
    }
    struct Reply { std::string status, body; std::map<std::string, std::string> headers; int reset = -1; };
    // Collects frames until count streams have ended; fills the order they ended in.
    std::map<std::uint32_t, Reply> replies(std::size_t count, std::vector<std::uint32_t> *order = nullptr) {
        std::map<std::uint32_t, Reply> out;
        std::size_t ended = 0;
        while (ended < count) {
            const Frame f = next();
            CHECK(f.type != -1 && f.type != goaway);
            Reply &reply = out[f.stream];
            if (f.type == headers) {
                std::vector<http::Header> fields;
                bool too_large = false;
                CHECK((f.flags & 4) && decoder.decode(f.payload, fields, 65536, too_large));
                for (auto &h : fields) { if (h.name == ":status") reply.status = h.value; else reply.headers[h.name] = h.value; }
            }
            if (f.type == data) reply.body += f.payload;
            if (f.type == rst && f.payload[3] == 0) continue; // the rest of the request is not wanted
            if (f.type == rst) reply.reset = static_cast<unsigned char>(f.payload[3]);
            if (f.type == rst || ((f.type == headers || f.type == data) && (f.flags & 1))) {
                ++ended;
                if (order) order->push_back(f.stream);
            }
        }
        return out;
    }
};

template <class F> void with_server(http::Timeouts timeouts, F body) {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, routes(), timeouts, {.http2 = true}));
    std::thread client([&, port = listener.port()] {
        body(port);
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    client.join();
}

void test_requests() {
    with_server({}, [](std::uint16_t port) {
        Client client(port);
        client.send(get(1, "/"));
        auto one = client.replies(1);
        CHECK(one[1].status == "200" && one[1].body == "hello\n" && one[1].headers["content-length"] == "6" && one[1].headers["content-type"] == "text/plain; charset=utf-8");

        // A body in pieces, a header split over CONTINUATION, and two cookie fields.
        const std::string block = head("POST", "/echo?q=1", {{"cookie", "a=1"}, {"cookie", "b=2"}, {"content-length", "5"}});
        client.send(frame(headers, 0, 3, block.substr(0, 7)) + frame(continuation, 4, 3, block.substr(7)) + frame(data, 0, 3, "he") + frame(data, 1, 3, "llo"));
        auto two = client.replies(1);
        CHECK(two[3].body == "POST /echo?q=1 x a=1; b=2 hello" && two[3].headers["x-version"] == "2");

        std::vector<std::uint32_t> order; // streams run side by side
        client.send(get(5, "/slow") + get(7, "/") + get(9, "/none") + get(11, "/boom") + frame(headers, 5, 13, head("HEAD", "/")));
        auto many = client.replies(5, &order);
        CHECK(order.back() == 5 && many[5].body == "slow\n" && many[7].body == "hello\n" && many[9].status == "404" && many[11].status == "500");
        CHECK(many[13].status == "200" && many[13].body.empty() && many[13].headers["content-length"] == "6");

        client.send(frame(ping, 0, 0, "12345678"));
        const Frame pong = client.next();
        CHECK(pong.type == ping && pong.flags == 1 && pong.payload == "12345678");
    });
}

void test_limits() {
    with_server({.handler = 100ms}, [](std::uint16_t port) {
        Client client(port);
        client.send(get(1, "/stuck") + get(3, "/"));
        auto both = client.replies(2);
        CHECK(both[1].status == "503" && both[3].status == "200"); // only the slow request fails

        client.send(frame(headers, 4, 5, head("POST", "/echo")));
        for (int i = 0; i < 70; ++i) client.send(frame(data, 0, 5, std::string(16000, 'x')));
        auto over = client.replies(1);
        CHECK(over[5].status == "413");

        client.send(frame(headers, 5, 7, head("GET", "/", {{"x-big", std::string(9000, 'h')}})));
        CHECK(client.replies(1)[7].status == "431");
        client.send(frame(headers, 5, 9, head("GET", "/", {{"connection", "close"}}))); // not allowed in HTTP/2
        CHECK(client.replies(1)[9].reset == 1);
        client.send(frame(headers, 4, 11, head("POST", "/echo", {{"content-length", "3"}})) + frame(data, 1, 11, "four"));
        CHECK(client.replies(1)[11].reset == 1);
        client.send(get(13, "/"));
        CHECK(client.replies(1)[13].status == "200"); // the connection survived all of it
    });
}

void test_flow_control() {
    with_server({.write = 200ms}, [](std::uint16_t port) {
        Client client(port);
        client.send(get(1, "/big"));
        std::string body;
        for (Frame f = client.next();; f = client.next()) {
            CHECK(f.type == headers || f.type == data);
            if (f.type != data) continue;
            body += f.payload;
            CHECK(f.payload.size() <= 16384);
            if (f.flags & 1) break;
            if (body.size() == 65535) client.send(frame(window_update, 0, 0, u32(200'000)) + frame(window_update, 0, 1, u32(200'000)));
        }
        CHECK(body == std::string(200'000, 'b'));

        Client stingy(port, std::string("\0\4", 2) + u32(10)); // INITIAL_WINDOW_SIZE 10, never updated
        stingy.send(get(1, "/big"));
        CHECK(stingy.next().type == headers);
        CHECK(stingy.next().payload.size() == 10);
        const Frame stalled = stingy.next();
        CHECK(stalled.type == rst && stalled.stream == 1);
    });
}

void test_connection_errors() {
    with_server({.idle = 200ms}, [](std::uint16_t port) {
        const std::pair<std::string, int> bad[] = {{frame(data, 0, 1, "x"), 1}, {get(2, "/"), 1}, {frame(headers, 5, 1, "\xff\x7f"), 9},
            {frame(ping, 0, 0, "short"), 6}, {frame(data, 0, 0, std::string(16385, 'x')), 6}, {frame(continuation, 4, 1, ""), 1},
            {frame(window_update, 0, 0, u32(0)), 1}, {frame(window_update, 0, 0, u32(0x7fffffff)), 3}, {frame(headers, 1, 1, std::string()) + frame(ping, 0, 0, "12345678"), 1}};
        for (const auto &[input, code] : bad) {
            Client client(port);
            client.send(input);
            Frame f = client.next();
            while (f.type != goaway && f.type != -1) f = client.next();
            CHECK(f.type == goaway && static_cast<unsigned char>(f.payload[7]) == code);
            CHECK(client.next().type == -1);
        }
        Client quiet(port);
        const Frame bye = quiet.next(); // idle for too long
        CHECK(bye.type == goaway && bye.payload[7] == 0 && quiet.next().type == -1);

        Client rapid(port); // requests opened and cancelled at once, over and over
        std::string flood;
        for (std::uint32_t id = 1; id < 3001; id += 2) flood += get(id, "/slow") + frame(rst, 0, id, u32(8));
        ::send(rapid.fd, flood.data(), flood.size(), MSG_NOSIGNAL);
        Frame f = rapid.next();
        while (f.type != goaway && f.type != -1) f = rapid.next();
        CHECK(f.type == goaway && f.payload[7] == 11);
    });
}

// Destroying the loop with requests in flight must not touch freed memory.
void test_destroy_loop() {
    std::unique_ptr<Client> client;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, routes(), {}, {.http2 = true}));
    std::thread thread([&, port = listener.port()] {
        client = std::make_unique<Client>(port);
        client->send(get(1, "/stuck") + get(3, "/big") + frame(headers, 4, 5, head("POST", "/echo")));
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    thread.join();
}

// Without Limits::http2 the preface is answered as before.
void test_off_by_default() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, routes()));
    std::thread client([&, port = listener.port()] {
        Client old(port);
        CHECK(old.more() && old.buffer.starts_with("HTTP/1.1 505"));
        loop.stop();
    });
    loop.run();
    client.join();
}

int main() {
    test_hpack();
    test_requests();
    test_limits();
    test_flow_control();
    test_connection_errors();
    test_destroy_loop();
    test_off_by_default();
    std::puts("all http2 tests passed");
}
