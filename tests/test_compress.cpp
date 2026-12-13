#include "ieum/itda/compress.hpp"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <zlib.h>

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); std::exit(1); } } while (0)

using namespace ieum::itda;
using namespace std::chrono_literals;
using http::WebSocket;

// gzip (31), zlib (15) or raw deflate (-15)
std::string pack(const std::string &data, int window_bits) {
    z_stream z{};
    CHECK(deflateInit2(&z, 6, Z_DEFLATED, window_bits, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    std::string out(deflateBound(&z, data.size()) + 32, '\0');
    z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data()));
    z.avail_in = static_cast<uInt>(data.size());
    z.next_out = reinterpret_cast<Bytef *>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    CHECK(deflate(&z, Z_FINISH) == Z_STREAM_END);
    out.resize(out.size() - z.avail_out);
    deflateEnd(&z);
    return out;
}

const std::string text(100'000, 'a');

std::string noise(std::size_t size) {
    std::mt19937 random(7);
    std::string out(size, '\0');
    for (auto &c : out) c = static_cast<char>(random());
    return out;
}

Task<> echo(WebSocket ws) {
    while (auto message = co_await ws.receive()) {
        if (ws.binary()) co_await ws.send_binary(*message);
        else co_await ws.send(*message);
    }
}

http::Response encoded(std::string body, std::string encoding) {
    return {.headers = {{"Content-Encoding", std::move(encoding)}}, .body = std::move(body)};
}

// Sends one frame-level exchange by hand and returns what the server answers until a whole frame is in.
Task<std::string> raw(std::uint16_t port, std::string extensions, std::string frame, std::size_t at_least) {
    TcpStream stream = co_await connect("127.0.0.1", port);
    const std::string request = "GET /echo HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Extensions: " + extensions + "\r\n\r\n" + frame;
    co_await stream.write_all(std::as_bytes(std::span(request)));
    std::string reply;
    std::array<std::byte, 4096> buffer;
    std::size_t head;
    while ((head = reply.find("\r\n\r\n")) == std::string::npos || reply.size() < head + 4 + at_least) {
        const auto n = co_await stream.read_some(buffer, Clock::now() + 2s);
        if (!n) break;
        reply.append(reinterpret_cast<const char *>(buffer.data()), n);
    }
    co_return reply;
}

// A masked client frame with a zero mask.
std::string masked(int first, const std::string &payload) {
    std::string out{static_cast<char>(first)};
    if (payload.size() < 126) out += static_cast<char>(0x80 | payload.size());
    else out += {static_cast<char>(0x80 | 126), static_cast<char>(payload.size() >> 8), static_cast<char>(payload.size())};
    return out + std::string(4, '\0') + payload;
}

// permessage-deflate payload: raw deflate, flushed, without the trailing 00 00 ff ff
std::string message_of(const std::string &data) {
    z_stream z{};
    CHECK(deflateInit2(&z, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    std::string out(deflateBound(&z, data.size()) + 32, '\0');
    z.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data()));
    z.avail_in = static_cast<uInt>(data.size());
    z.next_out = reinterpret_cast<Bytef *>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    CHECK(deflate(&z, Z_SYNC_FLUSH) == Z_OK);
    out.resize(out.size() - z.avail_out - 4);
    deflateEnd(&z);
    return out;
}

Task<> websocket_checks(std::uint16_t port) {
    WebSocket ws = co_await http::connect_websocket("ws://127.0.0.1:" + std::to_string(port) + "/echo");
    for (int round = 0; round < 2; ++round) // nothing is carried from one message to the next
        for (const std::string &message : {std::string(), std::string("short"), text, noise(1024 * 1024), std::string(1024 * 1024, 'z')}) {
            CHECK(co_await ws.send_binary(message));
            CHECK(co_await ws.receive() == message);
        }
    ws.close();

    const std::string hello = std::string(100, 'h');
    auto reply = co_await raw(port, "x-unknown, permessage-deflate; client_max_window_bits", masked(0xc1, message_of(hello)), 2);
    CHECK(reply.find("Sec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover; client_no_context_takeover\r\n") != std::string::npos);
    CHECK(static_cast<unsigned char>(reply[reply.find("\r\n\r\n") + 4]) == 0xc1 && reply.size() < reply.find("\r\n\r\n") + 40); // came back compressed
    reply = co_await raw(port, "permessage-deflate; server_max_window_bits=8, permessage-deflate; server_max_window_bits=\"10\"", "", 0);
    CHECK(reply.find("server_max_window_bits=10\r\n") != std::string::npos);
    reply = co_await raw(port, "permessage-deflate; nonsense", masked(0xc1, "x"), 2);
    CHECK(reply.find("Sec-WebSocket-Extensions") == std::string::npos && reply.find("\x88\x02\x03\xea") != std::string::npos); // 1002: RSV1 was not agreed
    reply = co_await raw(port, "permessage-deflate", masked(0xc1, message_of(std::string(2 * 1024 * 1024, 'b'))), 4);
    CHECK(reply.find("\x88\x02\x03\xf1") != std::string::npos); // 1009: too large once unpacked
    reply = co_await raw(port, "permessage-deflate", masked(0xc1, "\xff\xff\xff\xff"), 4);
    CHECK(reply.find("\x88\x02\x03\xef") != std::string::npos); // 1007: not deflate
}

Task<> body_checks(std::string base) {
    const auto failure = [&](std::string path, http::ClientOptions options) -> Task<std::string> {
        try { co_await http::get(base + path, options); } catch (const std::runtime_error &e) { co_return e.what(); }
        co_return "";
    };
    for (const char *path : {"/gzip", "/zlib", "/raw", "/members"}) {
        const auto got = co_await http::get(base + path);
        CHECK(got.body == text && got.header("content-encoding").empty() && got.header("content-length").empty());
    }
    CHECK((co_await http::get(base + "/asked")).body == "gzip, deflate");
    CHECK((co_await http::get(base + "/br")).body == "as sent");
    http::ClientOptions own;
    own.headers = {{"Accept-Encoding", "gzip"}};
    CHECK((co_await http::get(base + "/gzip", own)).body == pack(text, 31)); // asked for by hand, so left packed
    for (const char *path : {"/cut", "/broken"}) CHECK((co_await failure(path, {})).find("bad compressed body") != std::string::npos);
    http::ClientOptions small;
    small.max_response_body = 50'000;
    CHECK((co_await failure("/gzip", small)).find("larger than max_response_body") != std::string::npos);
    const http::Client client;
    CHECK((co_await client.get(base + "/gzip")).body == text);
    CHECK((co_await client.get(base + "/gzip")).body == text);
}

Task<> checks(EventLoop &loop, std::uint16_t port) {
    co_await websocket_checks(port);
    co_await body_checks("http://127.0.0.1:" + std::to_string(port));
    loop.stop();
}

int main() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.websocket("/echo", echo);
    router.get("/gzip", [] { return encoded(pack(text, 31), "gzip"); });
    router.get("/zlib", [] { return encoded(pack(text, 15), "deflate"); });
    router.get("/raw", [] { return encoded(pack(text, -15), "deflate"); });
    router.get("/members", [] { return encoded(pack(text.substr(0, 10), 31) + pack(text.substr(10), 31), "x-gzip"); });
    router.get("/br", [] { return encoded("as sent", "br"); });
    router.get("/cut", [] { return encoded(pack(text, 31).substr(0, 50), "gzip"); });
    router.get("/broken", [] { return encoded("not gzip at all", "gzip"); });
    router.get("/asked", [](http::Request r) { return http::Response::text(r.header("accept-encoding")); });
    loop.spawn(http::serve(loop, listener, router));
    loop.spawn(checks(loop, listener.port()));
    loop.run();
    std::puts("all compression tests passed");
}
