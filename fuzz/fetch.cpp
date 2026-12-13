// connect(), fetch() (HTTP/1.1 and HTTP/2) and connect_websocket() against a server on the loopback that answers with the input, over HTTP and HTTPS. The first byte
// picks the scheme, the address, how the server cuts its answer and whether it closes; the next lines are method, path,
// a header value and the request body; the rest is the answer. Bit 128 selects HTTP/2; the method "WS" opens a WebSocket, and the
// server then completes the handshake itself so that the rest of the input arrives as frames.
#include "certs.hpp"
#include "ieum/itda/tls.hpp"
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

namespace {
// The 101 response for the key in the request, or nothing without one.
std::string upgrade(std::string_view request) {
    const auto at = request.find("Sec-WebSocket-Key: ");
    if (at == request.npos) return {};
    const std::string key = std::string(request.substr(at + 19, request.find('\r', at) - at - 19)) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::array<unsigned char, SHA_DIGEST_LENGTH> digest;
    SHA1(reinterpret_cast<const unsigned char *>(key.data()), key.size(), digest.data());
    std::array<unsigned char, 32> accept;
    EVP_EncodeBlock(accept.data(), digest.data(), digest.size());
    return "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + std::string(reinterpret_cast<char *>(accept.data())) + "\r\n\r\n";
}

template <class Stream> itda::Task<> answer(Stream &stream, std::string_view reply, std::size_t piece, bool hang, bool websocket) {
    std::array<std::byte, 4096> request;
    const std::size_t got = co_await stream.read_some(request, itda::Clock::now() + std::chrono::milliseconds(100));
    if (websocket) {
        const std::string head = upgrade({reinterpret_cast<const char *>(request.data()), got});
        co_await stream.write_all(std::as_bytes(std::span(head)), itda::Clock::now() + std::chrono::milliseconds(100));
    }
    while (!reply.empty()) {
        const auto part = reply.substr(0, piece);
        co_await stream.write_all(std::as_bytes(std::span(part)), itda::Clock::now() + std::chrono::milliseconds(100));
        reply.remove_prefix(part.size());
        co_await itda::sleep_for(std::chrono::milliseconds(0));
    }
    if (hang) co_await itda::sleep_for(std::chrono::milliseconds(15)); // longer than the client waits
}

itda::Task<> server(itda::TcpListener &listener, itda::TlsContext *tls, std::string_view reply, std::size_t piece, bool hang, bool websocket, bool h2) {
    try {
        itda::TcpStream tcp = co_await listener.accept();
        if (tls) {
            itda::TlsStream stream(std::move(tcp), *tls);
            if (h2) stream.offer_http2();
            co_await stream.handshake(itda::Clock::now() + std::chrono::milliseconds(100));
            co_await answer(stream, reply, piece, hang, websocket);
        } else co_await answer(tcp, reply, piece, hang, websocket);
    } catch (const std::system_error &) {}
}

itda::Task<> client(itda::EventLoop &loop, std::string method, std::string url, std::string body, http::ClientOptions options) {
    try {
        if (method == "WS") {
            url.replace(0, 4, "ws"); // http:// -> ws://, https:// -> wss://
            auto socket = co_await http::connect_websocket(std::move(url), std::move(options));
            while (co_await socket.receive()) {}
        } else co_await http::fetch(std::move(method), std::move(url), std::move(body), std::move(options));
    }
    catch (const std::system_error &) {}
    catch (const std::invalid_argument &) {}
    catch (const std::runtime_error &) {} // what fetch() documents
    loop.stop();
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    if (!size) return 0;
    static const Certs certs;
    static itda::TlsContext context(certs.cert("server"), certs.key("server"));
    const std::uint8_t how = data[0];
    std::string_view input(reinterpret_cast<const char *>(data) + 1, size - 1);
    const auto next = [&input] {
        const auto line = input.substr(0, input.find('\1'));
        input.remove_prefix(std::min(input.size(), line.size() + 1));
        return std::string(line);
    };
    const std::string method = next(), path = next(), value = next(), body = next();
    const bool tls = how & 1, six = how & 2, hang = how & 4;
    itda::EventLoop loop;
    itda::TcpListener listener(loop, six ? "::1" : "127.0.0.1", 0);
    // Only the loopback is ever contacted: the input is the path, never the host.
    const std::string host = six ? "[::1]" : how & 8 ? "localhost" : "127.0.0.1";
    const std::string url = std::string(tls ? "https://" : "http://") + host + ":" + std::to_string(listener.port()) + "/" + path;
    http::ClientOptions options{.timeout = std::chrono::milliseconds(hang ? 5 : 200), .headers = {{"X-Fuzz", value}}};
    if (how & 16) options.ca_file = certs.all();
    if (how & 32) options.certificate = certs.cert("server"), options.private_key = certs.key("server");
    const std::size_t piece = how & 64 ? 3 : 4096;
    options.http2 = how & 128;
    loop.spawn(server(listener, tls ? &context : nullptr, input, piece, hang, method == "WS", options.http2));
    loop.spawn(client(loop, method.empty() ? "GET" : method, url, body, options));
    loop.run();
    return 0;
}
