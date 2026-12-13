#include "../src/hpack.hpp"
#include "ieum/itda/http.hpp"
#include <arpa/inet.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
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
        Frame out = any();
        while (out.type == window_update) out = any();
        return out;
    }
    Frame any() {
        while (true) {
            while (buffer.size() < 9) if (!more()) return {};
            const auto byte = [&](int i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(buffer[static_cast<std::size_t>(i)])); };
            const std::size_t length = byte(0) << 16 | byte(1) << 8 | byte(2);
            while (buffer.size() < 9 + length) if (!more()) return {};
            Frame out{static_cast<int>(byte(3)), static_cast<int>(byte(4)), (byte(5) << 24 | byte(6) << 16 | byte(7) << 8 | byte(8)), buffer.substr(9, length)};
            buffer.erase(0, 9 + length);
            if (out.type != settings) return out;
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

// Sends a request body as fast as the windows allow and returns the first frame that is not a WINDOW_UPDATE.
Frame upload_body(Client &client, std::uint32_t id, const std::string &body, std::int64_t &connection) {
    std::int64_t window = 65535;
    const auto grow = [&](const Frame &f) {
        const auto byte = [&](int i) { return static_cast<std::int64_t>(static_cast<unsigned char>(f.payload[static_cast<std::size_t>(i)])); };
        const std::int64_t n = byte(0) << 24 | byte(1) << 16 | byte(2) << 8 | byte(3);
        if (f.stream == 0) connection += n;
        if (f.stream == id) window += n;
    };
    const auto unwanted = [](const Frame &f) { return f.type == rst && f.payload[3] == 0; }; // of an earlier request
    for (std::size_t at = 0; at < body.size();) {
        const auto n = std::min<std::int64_t>({static_cast<std::int64_t>(body.size() - at), window, connection, 16384});
        if (n <= 0) {
            const Frame f = client.any();
            if (unwanted(f)) continue;
            if (f.type != window_update) return f;
            grow(f);
            continue;
        }
        client.send(frame(data, at + static_cast<std::size_t>(n) == body.size() ? 1 : 0, id, body.substr(at, static_cast<std::size_t>(n))));
        at += static_cast<std::size_t>(n);
        window -= n;
        connection -= n;
    }
    Frame f = client.next();
    while (unwanted(f)) f = client.next();
    return f;
}

struct Uploads { int completed = 0, failed = 0; };

Task<Response> upload(Request request, http::Body body, State<Uploads> seen) {
    std::size_t size = 0, sum = 0;
    try {
        while (auto piece = co_await body.next()) {
            CHECK(!piece->empty());
            size += piece->size();
            for (const char c : *piece) sum = sum * 31 + static_cast<unsigned char>(c);
        }
    } catch (const std::system_error &) { ++seen->failed; throw; }
    ++seen->completed;
    co_return Response::text(request.path() + " " + std::to_string(size) + " " + std::to_string(sum));
}

std::string expected(const std::string &path, const std::string &body) {
    std::size_t sum = 0;
    for (const char c : body) sum = sum * 31 + static_cast<unsigned char>(c);
    return path + " " + std::to_string(body.size()) + " " + std::to_string(sum);
}

Task<Response> reject(Request, http::Body) { co_return Response::text("no", 403); }

Task<> read_aside(http::Body body, State<Uploads> seen) {
    try { co_await body.next(); ++seen->completed; co_await body.next(); }
    catch (const std::logic_error &) { ++seen->completed; }
}
Task<Response> leave_reading(Request, http::Body body, State<Uploads> seen) {
    EventLoop::current().spawn(read_aside(std::move(body), seen));
    co_return Response::text("early");
}

Task<Response> sit_on_it(Request, http::Body) {
    co_await sleep_for(200ms);
    co_return Response::text("read nothing");
}

Response count_to_three() {
    return Response::stream("text/plain", [n = 0]() mutable -> std::optional<std::string> {
        if (n == 3) return std::nullopt;
        return std::to_string(++n);
    });
}
Response endless() { return Response::stream("text/plain", []() -> std::optional<std::string> { return std::string(1000, 'e'); }); }
Response broken() {
    return Response::stream("text/plain", [n = 0]() mutable -> std::optional<std::string> {
        if (n++ == 0) return "part";
        throw std::runtime_error("boom");
    });
}

std::string post(std::uint32_t id, const std::string &path, const std::vector<std::pair<std::string, std::string>> &extra = {}) { return frame(headers, 4, id, head("POST", path, extra)); }

void test_streamed_responses() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("itda-h2-" + std::to_string(::getpid()));
    fs::create_directories(dir);
    const std::string big(300'000, 'f');
    {
        std::FILE *file = std::fopen((dir / "big.bin").c_str(), "wb");
        CHECK(file && std::fwrite(big.data(), 1, big.size(), file) == big.size());
        std::fclose(file);
    }
    http::Router router;
    router.get("/count", count_to_three).get("/endless", endless).get("/broken", broken).get("/", hello).files("/static", dir.string());
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router)));
    std::thread client([&, port = listener.port()] {
        Client c(port, std::string("\0\4", 2) + u32(1'000'000));
        c.send(frame(window_update, 0, 0, u32(10'000'000)));
        c.send(get(1, "/count") + get(3, "/static/big.bin") + frame(headers, 5, 5, head("HEAD", "/static/big.bin")) + get(7, "/broken") + frame(headers, 5, 9, head("HEAD", "/count")));
        auto got = c.replies(5);
        CHECK(got[1].status == "200" && got[1].body == "123" && !got[1].headers.contains("content-length"));
        CHECK(got[3].body == big && got[3].headers["content-length"] == "300000");
        CHECK(got[5].headers["content-length"] == "300000" && got[5].body.empty() && got[9].body.empty());
        CHECK(got[7].body == "part" && got[7].reset == 2); // incomplete: the stream is reset, not ended

        c.send(get(11, "/endless"));
        Frame f = c.next();
        CHECK(f.type == headers);
        f = c.next();
        CHECK(f.type == data);
        c.send(frame(rst, 0, 11, u32(8)) + get(13, "/"));
        while ((f = c.next()).stream == 11) {}
        CHECK(f.stream == 13 && f.type == headers);
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    client.join();
    fs::remove_all(dir);
}

void test_streamed_bodies() {
    State<Uploads> seen;
    http::Router router;
    router.post("/upload", upload, seen).post("/reject", reject).post("/leave", leave_reading, seen).post("/sit", sit_on_it).get("/", hello);
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    constexpr std::size_t limit = 4 * 1024 * 1024;
    loop.spawn(http::serve(loop, listener, std::move(router), {.body = 200ms, .handler = 50ms}, {.max_streamed_body = limit}));
    std::thread client([&, port = listener.port()] {
        Client c(port);
        std::int64_t connection = 65535;
        std::string big(3 * 1024 * 1024, '\0');
        for (std::size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>(i * 7 + i / 251);
        c.send(post(1, "/upload"));
        CHECK(upload_body(c, 1, big, connection).type == headers);
        CHECK(c.next().payload == expected("/upload", big));

        // Pieces that arrive slowly pass the handler time limit; trailers end the body.
        c.send(post(3, "/upload", {{"expect", "100-continue"}}));
        Frame f = c.next();
        std::vector<http::Header> fields;
        bool too_large = false;
        CHECK(f.type == headers && f.flags == 4 && c.decoder.decode(f.payload, fields, 1000, too_large) && fields.at(0).value == "100");
        for (const char *piece : {"a", "b", "c"}) {
            std::this_thread::sleep_for(80ms);
            c.send(frame(data, 0, 3, piece));
        }
        std::string trailer;
        http::detail::hpack_encode(trailer, "x-sum", "1");
        c.send(get(5, "/") + frame(headers, 5, 3, trailer)); // another request goes on meanwhile
        auto both = c.replies(2);
        CHECK(both[5].body == "hello\n" && both[3].body == expected("/upload", "abc"));

        c.send(post(7, "/reject")); // answered without reading
        CHECK(c.replies(1)[7].status == "403");

        c.send(post(9, "/upload", {{"content-length", std::to_string(limit + 1)}}));
        CHECK(c.replies(1)[9].status == "413");
        c.send(post(11, "/upload"));
        const Frame refused = upload_body(c, 11, std::string(limit + 1, 'x'), connection);
        CHECK(refused.type == headers && refused.stream == 11);
        std::string status;
        fields.clear();
        CHECK(c.decoder.decode(refused.payload, fields, 1000, too_large) && fields.at(0).value == "413");
        while (!(c.next().flags & 1)) {}

        // A cancelled or stalled body must not look like its end.
        c.send(post(13, "/upload") + frame(data, 0, 13, "abc") + frame(rst, 0, 13, u32(8)));
        c.send(post(15, "/upload") + frame(data, 0, 15, "abc"));
        f = c.next();
        while (f.type == rst && f.payload[3] == 0) f = c.next();
        CHECK(f.type == rst && f.stream == 15 && f.payload[3] == 8);
        c.send(post(17, "/upload", {{"content-length", "5"}}) + frame(data, 1, 17, "abc"));
        f = c.next();
        CHECK(f.type == rst && f.stream == 17 && f.payload[3] == 1);

        // The response waits for a read that the handler left behind.
        c.send(post(19, "/leave"));
        std::this_thread::sleep_for(30ms);
        c.send(frame(data, 0, 19, "abc"));
        CHECK(c.replies(1)[19].body == "early");

        Client greedy(port); // ignores the window
        greedy.send(post(1, "/sit"));
        for (int i = 0; i < 40; ++i) greedy.send(frame(data, 0, 1, std::string(16384, 'g')));
        f = greedy.next();
        while (!(f.type == rst && f.payload[3] == 3) && f.type != -1) f = greedy.next();
        CHECK(f.type == rst);
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    client.join();
    CHECK(seen->completed >= 4 && seen->failed == 3);
}

void test_streamed_body_rate() {
    State<Uploads> seen;
    http::Router router;
    router.post("/upload", upload, seen);
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router), {.body_rate_window = 300ms}, {.min_body_rate = 100}));
    std::thread client([&, port = listener.port()] {
        Client c(port);
        c.send(post(1, "/upload"));
        for (int i = 0; i < 6; ++i) { // 10 B/s: cancelled, although no piece is late
            std::this_thread::sleep_for(100ms);
            c.send(frame(data, 0, 1, "a"));
        }
        const Frame f = c.next();
        CHECK(f.type == rst && f.stream == 1 && f.payload[3] == 8);
        c.send(post(3, "/upload"));
        for (int i = 0; i < 8; ++i) { // 300 B/s
            std::this_thread::sleep_for(100ms);
            c.send(frame(data, i == 7 ? 1 : 0, 3, std::string(30, 'b')));
        }
        CHECK(c.replies(1)[3].body == expected("/upload", std::string(240, 'b')));
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    client.join();
    CHECK(seen->completed == 1 && seen->failed == 1);
}

Task<Response> wait_long(Request, State<Uploads> seen) {
    try { co_await ieum::itda::sleep_for(std::chrono::seconds(30)); }
    catch (const ieum::itda::Cancelled &) { ++seen->failed; throw; }
    co_return Response::text("done");
}

// A reset stream, and a closed connection, cancel the handler that is still waiting.
void test_cancelled_streams() {
    State<Uploads> seen;
    http::Router router;
    router.get("/wait", wait_long, seen);
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, std::move(router)));
    std::thread client([&, port = listener.port()] {
        {
            Client c(port);
            c.send(get(1, "/wait") + get(3, "/wait"));
            std::this_thread::sleep_for(50ms);
            c.send(frame(rst, 0, 1, u32(8)));
            std::this_thread::sleep_for(50ms);
        }
        std::this_thread::sleep_for(100ms);
        loop.stop();
    });
    loop.run();
    client.join();
    CHECK(seen->failed == 2);
}

template <class F> void with_server(http::Timeouts timeouts, F body) {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, routes(), timeouts));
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

        Client busy(port); // a page may cancel many requests; that is not an attack yet
        std::string cancels;
        for (std::uint32_t id = 1; id < 1801; id += 2) cancels += get(id, "/slow") + frame(rst, 0, id, u32(8));
        busy.send(cancels + frame(ping, 0, 0, "12345678"));
        Frame answer = busy.next();
        while (answer.type != ping && answer.type != goaway && answer.type != -1) answer = busy.next();
        CHECK(answer.type == ping);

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
    loop.spawn(http::serve(loop, listener, routes(), {}));
    std::thread thread([&, port = listener.port()] {
        client = std::make_unique<Client>(port);
        client->send(get(1, "/stuck") + get(3, "/big") + frame(headers, 4, 5, head("POST", "/echo")));
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    thread.join();
}

// WebSockets over HTTP/2: what a well-behaved client does not do.
struct Sockets { int ended = 0, code = 0; };
Task<> ws_wait(http::WebSocket ws, State<Sockets> seen) {
    while (auto message = co_await ws.receive()) co_await ws.send(*message);
    seen->code = ws.close_code();
    ++seen->ended;
}
std::string open_socket(std::uint32_t stream) {
    std::string block;
    for (const auto &[name, value] : std::vector<std::pair<std::string, std::string>>{{":method", "CONNECT"}, {":protocol", "websocket"}, {":scheme", "http"}, {":path", "/ws"}, {":authority", "x"}, {"sec-websocket-version", "13"}})
        http::detail::hpack_encode(block, name, value);
    return frame(headers, 4, stream, block);
}
std::string masked(int first, const std::string &payload) { return std::string{static_cast<char>(first), static_cast<char>(0x80 | payload.size())} + std::string(4, '\0') + payload; }

void test_websocket_streams() {
    State<Sockets> seen;
    http::Router router;
    router.websocket("/ws", ws_wait, seen).get("/", hello);
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Timeouts timeouts;
    timeouts.ping = 100ms;
    loop.spawn(http::serve(loop, listener, std::move(router), timeouts));
    std::thread client([&, port = listener.port()] {
        {
            Client c(port);
            c.send(open_socket(1));
            CHECK(c.next().type == headers);
            c.send(frame(data, 0, 1, masked(0x81, "one")));
            Frame f = c.next();
            CHECK(f.type == data && f.payload == std::string("\x81\x03one"));
            f = c.next(); // nothing sent: the server pings
            CHECK(f.type == data && f.payload == std::string("\x89\x00", 2));
            f = c.next(); // and gives up without an answer
            while (f.type == data) f = c.next();
            CHECK(f.type == rst && f.stream == 1);
            c.send(get(3, "/")); // the connection lives on
            CHECK(c.replies(1)[3].status == "200");
            c.send(open_socket(5));
            CHECK(c.next().type == headers);
            c.send(frame(data, 0, 5, "\x81\x01x")); // not masked: 1002, then END_STREAM
            f = c.next();
            CHECK(f.type == data && f.payload == std::string("\x88\x02\x03\xea", 4));
            const auto sent = Clock::now();
            f = c.next(); // END_STREAM follows at once, without waiting for this side
            CHECK(f.type == data && f.stream == 5 && (f.flags & 1) && f.payload.empty() && Clock::now() - sent < 500ms);
            c.send(open_socket(7));
            f = c.next();
            while (f.stream != 7) f = c.next();
            c.send(frame(data, 1, 7, "")); // ends the stream without a close frame
            c.send(open_socket(9));
            std::this_thread::sleep_for(50ms);
        } // the connection goes while stream 9 waits
        std::this_thread::sleep_for(200ms);
        loop.stop();
    });
    loop.run();
    client.join();
    CHECK(seen->ended == 4);
}

// The loop is destroyed with a tunnel open.
void test_destroy_loop_with_websocket() {
    State<Sockets> seen;
    std::unique_ptr<Client> client;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.websocket("/ws", ws_wait, seen);
    loop.spawn(http::serve(loop, listener, std::move(router)));
    std::thread thread([&, port = listener.port()] {
        client = std::make_unique<Client>(port);
        client->send(open_socket(1));
        std::this_thread::sleep_for(50ms);
        loop.stop();
    });
    loop.run();
    thread.join();
}

// With Limits::http2 off the preface is answered as before.
void test_turned_off() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve(loop, listener, routes(), {}, {.http2 = false}));
    std::thread client([&, port = listener.port()] {
        Client old(port);
        CHECK(old.more() && old.buffer.starts_with("HTTP/1.1 505"));
        loop.stop();
    });
    loop.run();
    client.join();
}

// The client against this server, over plain HTTP/2.
Task<> one_of_many(const http::Client &client, std::string url, int &answered) {
    const auto reply = co_await client.get(url);
    CHECK(reply.status == 200 && reply.body == "slow\n");
    ++answered;
}

Task<Response> who(Request request) { co_return Response::text(std::to_string(request.major_version) + " " + request.header("x-a", "-")); }
Task<Response> larger() { co_return Response::text(std::string(3 * 1024 * 1024, 'L')); }
Task<Response> count(Request request) { co_return Response::text(std::to_string(request.body.size())); }
Task<Response> give_up(Request request) { // the time limit cancels the request it makes
    co_await http::get(request.query("url"), {.http2 = true});
    co_return Response::text("late");
}

Task<> client_checks(EventLoop &loop, std::string base, std::string unlimited, State<Uploads> seen) {
    http::ClientOptions options{.headers = {{"X-A", "b"}, {"Keep-Alive", "1"}}, .max_response_body = 4 * 1024 * 1024, .http2 = true};
    const http::Client client(options);
    for (int i = 0; i < 3; ++i) CHECK((co_await client.get(base + "/who")).body == "2 b");
    CHECK((co_await client.get(base + "/larger")).body == std::string(3 * 1024 * 1024, 'L'));
    CHECK((co_await client.post(base + "/count", std::string(900'000, 'p'))).body == "900000");
    CHECK((co_await client.fetch("HEAD", base + "/who")).status == 200);
    int answered = 0;
    const auto start = Clock::now();
    for (int i = 0; i < 150; ++i) EventLoop::current().spawn(one_of_many(client, base + "/slow", answered)); // more than one connection takes
    while (answered < 150) co_await sleep_for(5ms);
    CHECK(Clock::now() - start < 2s);
    CHECK((co_await http::get(base + "/who", {.http2 = true})).body == "2 -");
    CHECK((co_await http::get(base + "/who")).body == "1 -"); // off unless asked for
    bool refused = false;
    try { co_await http::get(base + "/larger", {.http2 = true}); } catch (const std::runtime_error &) { refused = true; }
    CHECK(refused);
    const auto late = co_await http::get(base + "/give-up?url=" + unlimited + "/forever");
    CHECK(late.status == 503);
    for (int i = 0; i < 200 && !seen->failed; ++i) co_await sleep_for(5ms);
    CHECK(seen->failed == 1); // the server was told, and cancelled its handler too
    loop.stop();
}

void test_client() {
    State<Uploads> seen;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.get("/who", who).get("/slow", slow).get("/larger", larger).post("/count", count).get("/give-up", give_up);
    http::Router endless;
    endless.get("/forever", wait_long, seen); // no time limit, so only the reset can cancel it
    TcpListener other(loop, "127.0.0.1", 0);
    http::Timeouts none;
    none.handler = 0ms;
    loop.spawn(http::serve(loop, other, endless, none));
    http::Timeouts timeouts;
    timeouts.handler = 300ms;
    loop.spawn(http::serve(loop, listener, router, timeouts));
    loop.spawn(client_checks(loop, "http://127.0.0.1:" + std::to_string(listener.port()), "http://127.0.0.1:" + std::to_string(other.port()), seen));
    loop.run();
}

// A kept connection that the server has closed meanwhile: a POST, which may not be sent twice, still has to work.
Task<> after_idle(EventLoop &loop, std::string base) {
    const http::Client client(http::ClientOptions{.http2 = true});
    CHECK((co_await client.post(base + "/count", "abc")).body == "3");
    co_await sleep_for(400ms);
    CHECK((co_await client.post(base + "/count", "abcd")).body == "4");
    loop.stop();
}

void test_client_after_idle() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.post("/count", count);
    http::Timeouts timeouts;
    timeouts.idle = 100ms;
    loop.spawn(http::serve(loop, listener, router, timeouts));
    loop.spawn(after_idle(loop, "http://127.0.0.1:" + std::to_string(listener.port())));
    loop.run();
}

// The same with a server that just closes, without GOAWAY, as after a restart.
Task<> after_close(EventLoop &loop, std::string url) {
    const http::Client client(http::ClientOptions{.http2 = true});
    CHECK((co_await client.post(url, "abc")).body == "ok");
    co_await sleep_for(200ms);
    try { CHECK((co_await client.post(url, "abc")).body == "ok"); }
    catch (const std::exception &e) { std::fprintf(stderr, "second POST: %s\n", e.what()); std::exit(1); }
    loop.stop();
}

void test_client_after_close() {
    const int listening = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    socklen_t size = sizeof address;
    CHECK(::bind(listening, reinterpret_cast<const sockaddr *>(&address), size) == 0 && ::listen(listening, 4) == 0);
    CHECK(::getsockname(listening, reinterpret_cast<sockaddr *>(&address), &size) == 0);
    std::thread server([listening] {
        for (int i = 0; i < 2; ++i) { // one request on each connection
            const int fd = ::accept(listening, nullptr, nullptr);
            std::string block;
            http::detail::hpack_encode(block, ":status", "200");
            const std::string hello = frame(settings, 0, 0, "");
            CHECK(::send(fd, hello.data(), hello.size(), MSG_NOSIGNAL) > 0);
            std::string got;
            std::array<char, 4096> chunk;
            while (got.find("abc") == std::string::npos) {
                const auto n = ::recv(fd, chunk.data(), chunk.size(), 0);
                CHECK(n > 0);
                got.append(chunk.data(), static_cast<std::size_t>(n));
            }
            const std::string reply = frame(headers, 4, 1, block) + frame(data, 1, 1, "ok");
            CHECK(::send(fd, reply.data(), reply.size(), MSG_NOSIGNAL) > 0);
            std::this_thread::sleep_for(50ms);
            while (::recv(fd, chunk.data(), chunk.size(), MSG_DONTWAIT) > 0) {}
            ::close(fd);
        }
    });
    EventLoop loop;
    loop.spawn(after_close(loop, "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port)) + "/"));
    loop.run();
    server.join();
    ::close(listening);
}

int main() {
    test_hpack();
    test_requests();
    test_limits();
    test_flow_control();
    test_connection_errors();
    test_destroy_loop();
    test_streamed_responses();
    test_streamed_bodies();
    test_streamed_body_rate();
    test_cancelled_streams();
    test_turned_off();
    test_client();
    test_client_after_idle();
    test_client_after_close();
    test_websocket_streams();
    test_destroy_loop_with_websocket();
    std::puts("all http2 tests passed");
}
