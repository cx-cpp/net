// The TLS server side on a socket: real handshakes (SNI, ALPN, client certificates), then HTTP over them, or bytes that are no
// TLS at all. The first three bytes pick the client, the SNI name and how the bytes are damaged.
#include "certs.hpp"
#include "http1_internal.hpp"
#include "ieum/itda/tls.hpp"
#include <algorithm>
#include <array>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <sys/socket.h>

namespace itda = ieum::itda;
namespace http = ieum::itda::http;

namespace {
struct Choice {
    std::uint8_t client, name, damage;
};

itda::Task<> serve(itda::TcpStream tcp, itda::TlsContext &context, const http::Handler &handler, std::string expected, bool checked) {
    const http::Timeouts limits{.write = std::chrono::milliseconds(100), .handler = std::chrono::milliseconds(0)};
    try {
        itda::TlsStream stream(std::move(tcp), context);
        stream.offer_http2();
        co_await stream.handshake(itda::Clock::now() + std::chrono::milliseconds(100));
        if (checked && stream.client_name() != expected) std::abort(); // the CN of the certificate the client proved it has
        http::detail::Shared shared{handler, limits};
        shared.active = 1;
        http::detail::Live live(shared, -1);
        if (stream.negotiated_http2()) co_await http::detail::h2_session(stream, handler, limits, http::Limits{.max_streamed_body = 100'000}, {}, live);
        else co_await http::detail::exchange(stream, handler, limits, {.max_streamed_body = 100'000}, live);
    } catch (const std::system_error &) {}
}

itda::Task<> raw(itda::TcpStream &stream, std::string_view input) {
    co_await stream.write_all(std::as_bytes(std::span(input)), itda::Clock::now() + std::chrono::milliseconds(100));
}

// An OpenSSL client on memory buffers, so that what it sends can be damaged on the way.
itda::Task<> client(itda::EventLoop &loop, itda::TcpStream tcp, SSL_CTX *ctx, Choice choice, std::string_view input) {
    static const std::string names[] = {"", "localhost", "a.example.org", "A.EXAMPLE.ORG", "b.a.example.org", "exact.test", ".", std::string(200, 'x'), "*.example.org"};
    SSL *ssl = SSL_new(ctx);
    BIO *in = BIO_new(BIO_s_mem()), *out = BIO_new(BIO_s_mem());
    SSL_set_bio(ssl, in, out);
    SSL_set_connect_state(ssl);
    if (const auto &name = names[choice.name % std::size(names)]; !name.empty()) SSL_set_tlsext_host_name(ssl, name.c_str());
    const std::string_view offer = choice.name & 0x80 ? std::string_view("\x02h2\x08http/1.1") : choice.name & 0x40 ? std::string_view("\x02xx") : std::string_view();
    if (!offer.empty()) SSL_set_alpn_protos(ssl, reinterpret_cast<const unsigned char *>(offer.data()), static_cast<unsigned>(offer.size()));
    std::size_t sent = 0; // bytes put on the wire, to find the one to damage
    const auto flush = [&]() -> itda::Task<> {
        char *data;
        const long n = BIO_get_mem_data(out, &data);
        std::string wire(data, static_cast<std::size_t>(n));
        (void)BIO_reset(out);
        if (choice.damage && sent <= choice.damage * 8u && choice.damage * 8u < sent + wire.size()) wire[choice.damage * 8u - sent] ^= 0x41;
        sent += wire.size();
        if (!wire.empty()) co_await raw(tcp, wire);
    };
    try {
        std::array<std::byte, 8192> buffer;
        bool written = false;
        for (int round = 0; round < 40; ++round) {
            ERR_clear_error();
            const int done = SSL_do_handshake(ssl);
            if (done == 1 && !std::exchange(written, true) && !input.empty()) {
                SSL_write(ssl, input.data(), static_cast<int>(input.size()));
                co_await flush();
                SSL_shutdown(ssl);
                co_await flush();
                ::shutdown(tcp.fd(), SHUT_WR);
            }
            if (done != 1 && SSL_get_error(ssl, done) != SSL_ERROR_WANT_READ) break;
            co_await flush();
            const std::size_t n = co_await tcp.read_some(buffer, itda::Clock::now() + std::chrono::milliseconds(20));
            if (!n) break;
            if (written) { round = 0; continue; } // only draining now
            BIO_write(in, buffer.data(), static_cast<int>(n));
        }
    } catch (const std::system_error &) {}
    SSL_free(ssl);
    ERR_clear_error();
    tcp.close();
    co_await itda::sleep_for(std::chrono::milliseconds(2));
    loop.stop();
}

struct Setup {
    Certs certs;
    itda::TlsContext open{certs.cert("server"), certs.key("server")}, strict{certs.cert("server"), certs.key("server")};
    SSL_CTX *clients[6]{};
    http::Handler handler;
    Setup() {
        for (itda::TlsContext *context : {&open, &strict}) {
            context->add_certificate("*.example.org", certs.cert("utf8"), certs.key("utf8"));
            context->add_certificate("exact.test", certs.cert("long"), certs.key("long"));
        }
        strict.require_client_certificate(certs.all());
        for (int i = 0; i < 6; ++i) {
            clients[i] = SSL_CTX_new(TLS_client_method());
            if (i < 5 && (!SSL_CTX_use_certificate_chain_file(clients[i], certs.cert(certs.kinds[i].file).c_str()) ||
                          !SSL_CTX_use_PrivateKey_file(clients[i], certs.key(certs.kinds[i].file).c_str(), SSL_FILETYPE_PEM)))
                std::abort();
        } // the sixth has none
        http::Router router;
        router.get("/", [](http::Request r) { return http::Response::text(r.client_name); })
              .post("/", [](http::Request r) { return http::Response::text(r.body + r.client_name); });
        handler = http::Handler(router);
    }
    ~Setup() { for (SSL_CTX *ctx : clients) SSL_CTX_free(ctx); }
};
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
    if (size < 3) return 0;
    static Setup setup;
    const Choice choice{data[0], data[1], data[2]};
    const std::string_view input(reinterpret_cast<const char *>(data) + 3, size - 3);
    const bool strict = choice.client & 0x80, plain = (choice.client & 0x70) == 0x70;
    const int who = (choice.client & 0x0f) % 6;
    int fds[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) != 0) std::abort();
    itda::EventLoop loop;
    const std::string expected = strict && who < 5 ? setup.certs.kinds[who].expected : "";
    loop.spawn(serve(itda::TcpStream(loop, fds[0]), strict ? setup.strict : setup.open, setup.handler, expected, !plain));
    if (plain) { // not TLS
        loop.spawn([](itda::EventLoop &l, itda::TcpStream tcp, std::string_view bytes) -> itda::Task<> {
            try { co_await raw(tcp, bytes); } catch (const std::system_error &) {}
            tcp.close();
            co_await itda::sleep_for(std::chrono::milliseconds(2));
            l.stop();
        }(loop, itda::TcpStream(loop, fds[1]), input));
    } else loop.spawn(client(loop, itda::TcpStream(loop, fds[1]), setup.clients[who], choice, input));
    loop.run();
    return 0;
}
