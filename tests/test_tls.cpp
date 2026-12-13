#include "ieum/itda/password.hpp"
#include "ieum/itda/tls.hpp"
#include <arpa/inet.h>
#include <array>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <openssl/ocsp.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <vector>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); std::exit(1); } } while (0)

using namespace ieum::itda;
using namespace std::chrono_literals;

// Writes a throwaway self-signed certificate and key into dir.
void make_certificate(const std::filesystem::path &dir, const char *common_name = "localhost", const std::string &prefix = "") {
    EVP_PKEY *key = EVP_EC_gen("P-256");
    X509 *cert = X509_new();
    CHECK(key && cert);
    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
    X509_gmtime_adj(X509_getm_notBefore(cert), 0);
    X509_gmtime_adj(X509_getm_notAfter(cert), 3600);
    X509_set_pubkey(cert, key);
    X509_NAME *name = X509_get_subject_name(cert);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>(common_name), -1, -1, 0);
    X509_set_issuer_name(cert, name);
    CHECK(X509_sign(cert, key, EVP_sha256()) > 0);
    FILE *c = std::fopen((dir / (prefix + "cert.pem")).c_str(), "w"), *k = std::fopen((dir / (prefix + "key.pem")).c_str(), "w");
    CHECK(c && k && PEM_write_X509(c, cert) == 1 && PEM_write_PrivateKey(k, key, nullptr, nullptr, 0, nullptr, nullptr) == 1);
    std::fclose(c);
    std::fclose(k);
    X509_free(cert);
    EVP_PKEY_free(key);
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

// Blocking TLS client without certificate checks; sends input in pieces and returns everything until the server closes.
std::string https(std::uint16_t port, const std::string &input, std::size_t piece = 1 << 20) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    SSL *ssl = SSL_new(ctx);
    const int fd = open_to(port);
    SSL_set_fd(ssl, fd);
    CHECK(SSL_connect(ssl) == 1);
    for (std::size_t off = 0; off < input.size(); off += piece) CHECK(SSL_write(ssl, input.data() + off, static_cast<int>(std::min(piece, input.size() - off))) > 0);
    std::string out;
    std::array<char, 4096> buffer;
    for (int n; (n = SSL_read(ssl, buffer.data(), buffer.size())) > 0;) out.append(buffer.data(), static_cast<std::size_t>(n));
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    ::close(fd);
    return out;
}

std::size_t count(const std::string &s, const std::string &what) {
    std::size_t n = 0;
    for (auto at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) ++n;
    return n;
}

int late_finished = 0, uploads_failed = 0;

Task<http::Response> upload(http::Request, http::Body body) {
    std::size_t size = 0;
    try { while (auto piece = co_await body.next()) size += piece->size(); }
    catch (...) { ++uploads_failed; throw; }
    co_return http::Response::text("got " + std::to_string(size));
}

Task<http::Response> handle(const http::Request &r) {
    if (r.target == "/slow") {
        try { co_await sleep_for(400ms); }
        catch (const ieum::itda::Cancelled &) { late_finished += r.header("host") == "x"; throw; } // the request is still there
    }
    co_return http::Response{.body = r.method + " " + r.target + " " + std::to_string(r.body.size())};
}

// Runs the client body against a TLS server and stops the loop when it returns.
template <class F> void with_server(TlsContext &context, http::Timeouts timeouts, F client_body) {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve_tls(loop, listener, context, handle, timeouts));
    std::thread client([&, port = listener.port()] { client_body(port); loop.stop(); });
    loop.run();
    client.join();
}

// True when the task throws an exception whose message contains text.
Task<bool> fails_with(Task<http::Response> task, std::string text) {
    try { co_await std::move(task); }
    catch (const std::exception &error) { co_return std::string(error.what()).find(text) != std::string::npos; }
    co_return false;
}

Task<> https_checks(EventLoop &loop, std::uint16_t tls_port, std::uint16_t plain_port, std::uint16_t other_port, std::string ca, std::string other_ca) {
    http::ClientOptions trusted;
    trusted.ca_file = ca;
    http::ClientOptions missing_ca;
    missing_ca.ca_file = "/nonexistent/ca.pem";
    const std::string base = "https://localhost:" + std::to_string(tls_port);

    const auto got = co_await http::get(base + "/x?y=1", trusted);
    CHECK(got.status == 200 && got.body == "GET /x?y=1 0");
    const auto posted = co_await http::post(base + "/p", "hello", trusted);
    CHECK(posted.body == "POST /p 5");
    const auto head = co_await http::fetch("HEAD", base + "/h", "", trusted);
    CHECK(head.status == 200 && head.body.empty());
    const http::Client client(trusted); // the second request goes over the kept TLS connection
    CHECK((co_await client.get(base + "/1")).body == "GET /1 0");
    CHECK((co_await client.post(base + "/2", "abc")).body == "POST /2 3");
    CHECK(co_await fails_with(http::get(base + "/"), "verification failed")); // the self-signed certificate is not in the system store
    CHECK(co_await fails_with(http::get("https://127.0.0.1:" + std::to_string(tls_port) + "/", trusted), "verification failed")); // the certificate names localhost, not the address
    CHECK(co_await fails_with(http::get(base + "/", missing_ca), "trusted certificates"));
    http::ClientOptions trusts_other;
    trusts_other.ca_file = other_ca;
    CHECK(co_await fails_with(http::get("https://localhost:" + std::to_string(other_port) + "/", trusts_other), "verification failed")); // trusted, but issued for another name
    CHECK(co_await fails_with(http::get("https://localhost:" + std::to_string(plain_port) + "/", trusted), "")); // a plain HTTP server is not TLS
    loop.stop();
}

void test_https_client(TlsContext &context, const std::filesystem::path &dir) {
    EventLoop loop;
    make_certificate(dir, "other.example", "other-");
    TlsContext other((dir / "other-cert.pem").string(), (dir / "other-key.pem").string());
    TcpListener tls_listener(loop, "127.0.0.1", 0), plain_listener(loop, "127.0.0.1", 0), other_listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve_tls(loop, tls_listener, context, handle));
    loop.spawn(http::serve_tls(loop, other_listener, other, handle));
    loop.spawn(http::serve(loop, plain_listener, handle));
    loop.spawn(https_checks(loop, tls_listener.port(), plain_listener.port(), other_listener.port(), (dir / "cert.pem").string(), (dir / "other-cert.pem").string()));
    loop.run();
}

Task<> echo(http::WebSocket ws) {
    while (auto message = co_await ws.receive()) co_await ws.send(*message);
}

// One WebSocket over TLS: a message larger than a TLS record each way, then the closing handshake.
void test_websocket(TlsContext &context) {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.websocket("/echo", echo);
    loop.spawn(http::serve_tls(loop, listener, context, router));
    std::thread client([&, port = listener.port()] {
        const std::string size{"\x00\x01\x11\x70", 4}; // 70000
        const std::string message(70'000, 'w'), mask(4, '\0');
        const std::string request = "GET /echo HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                                    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
        const std::string frames = std::string("\x81\xff\0\0\0\0", 6) + size + mask + message + std::string("\x88\x80", 2) + mask;
        const auto out = https(port, request + frames);
        CHECK(out.starts_with("HTTP/1.1 101"));
        CHECK(out.substr(out.find("\r\n\r\n") + 4) == std::string("\x88\0", 2)); // the close came along, so there is no echo
        const auto head_end = [](const std::string &s) { return s.find("\r\n\r\n") + 4; };
        SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
        SSL *ssl = SSL_new(ctx);
        const int fd = open_to(port);
        SSL_set_fd(ssl, fd);
        const std::string sent = request + frames.substr(0, frames.size() - 6);
        CHECK(SSL_connect(ssl) == 1 && SSL_write(ssl, sent.data(), static_cast<int>(sent.size())) > 0);
        std::string in;
        std::array<char, 4096> buffer;
        for (int n; (in.find("\r\n\r\n") == std::string::npos || in.size() < head_end(in) + 10 + message.size()) && (n = SSL_read(ssl, buffer.data(), buffer.size())) > 0;) in.append(buffer.data(), static_cast<std::size_t>(n));
        CHECK(in.substr(head_end(in)) == std::string("\x81\x7f\0\0\0\0", 6) + size + message);
        const std::string bye = std::string("\x88\x80", 2) + mask;
        CHECK(SSL_write(ssl, bye.data(), static_cast<int>(bye.size())) > 0);
        CHECK(SSL_read(ssl, buffer.data(), buffer.size()) == 2);
        CHECK(SSL_read(ssl, buffer.data(), buffer.size()) <= 0);
        SSL_free(ssl);
        ::close(fd);
        // After a violation the server sends a close frame and close_notify without waiting for the client.
        ssl = SSL_new(ctx);
        const int bad = open_to(port);
        const timeval limit{.tv_sec = 5, .tv_usec = 0};
        ::setsockopt(bad, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
        SSL_set_fd(ssl, bad);
        const std::string unmasked = request + "\x81\x01x";
        CHECK(SSL_connect(ssl) == 1 && SSL_write(ssl, unmasked.data(), static_cast<int>(unmasked.size())) > 0);
        in.clear();
        int n;
        while ((n = SSL_read(ssl, buffer.data(), buffer.size())) > 0) in.append(buffer.data(), static_cast<std::size_t>(n));
        CHECK(SSL_get_error(ssl, n) == SSL_ERROR_ZERO_RETURN && in.substr(head_end(in)) == std::string("\x88\x02\x03\xea", 4));
        SSL_free(ssl);
        ::close(bad);
        SSL_CTX_free(ctx);
        loop.stop();
    });
    loop.run();
    client.join();
}

// Connects offering these ALPN protocols and returns the one chosen, plus the first bytes the server sends after input.
std::pair<std::string, std::string> negotiate(std::uint16_t port, const std::string &offer, const std::string &input) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    SSL *ssl = SSL_new(ctx);
    const int fd = open_to(port);
    SSL_set_fd(ssl, fd);
    SSL_set_alpn_protos(ssl, reinterpret_cast<const unsigned char *>(offer.data()), static_cast<unsigned int>(offer.size()));
    CHECK(SSL_connect(ssl) == 1);
    const unsigned char *name = nullptr;
    unsigned int length = 0;
    SSL_get0_alpn_selected(ssl, &name, &length);
    const std::string chosen(reinterpret_cast<const char *>(name), length);
    CHECK(SSL_write(ssl, input.data(), static_cast<int>(input.size())) > 0);
    std::array<char, 4096> buffer;
    const int n = SSL_read(ssl, buffer.data(), buffer.size());
    CHECK(n > 0);
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    ::close(fd);
    return {chosen, std::string(buffer.data(), static_cast<std::size_t>(n))};
}

http::Response plain_hello() { return http::Response::text("hi"); }

// http::run with a certificate serves HTTPS, and HTTP/2 when asked to.
void test_run_with_certificate(const std::filesystem::path &dir) {
    const std::string offer = "\x02h2\x08http/1.1";
    const std::string preface = std::string("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n") + std::string("\0\0\0\4\0\0\0\0\0", 9);
    const std::string get = "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    for (const bool http2 : {true, false}) {
        std::uint16_t port;
        { EventLoop loop; TcpListener probe(loop, "127.0.0.1", 0); port = probe.port(); }
        std::thread client([&] {
            for (int i = 0; i < 100; ++i) { // until run() is listening
                const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
                sockaddr_in address{};
                address.sin_family = AF_INET;
                address.sin_port = htons(port);
                ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
                const bool up = ::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0;
                ::close(fd);
                if (up) break;
                std::this_thread::sleep_for(10ms);
            }
            if (http2) {
                const auto [chosen, reply] = negotiate(port, offer, preface);
                CHECK(chosen == "h2" && reply.size() >= 9 && reply[3] == 4); // the server's SETTINGS
            }
            const auto [chosen, reply] = negotiate(port, http2 ? "\x08http/1.1" : offer, get);
            CHECK(chosen == (http2 ? "http/1.1" : "") && reply.starts_with("HTTP/1.1 200"));
            std::this_thread::sleep_for(50ms);
            ::kill(::getpid(), SIGINT);
        });
        http::Options options{.port = port, .limits = {.http2 = http2}, .certificate = (dir / "cert.pem").string(), .private_key = (dir / "key.pem").string()};
        http::run(options, plain_hello);
        client.join();
    }
}

void test_streaming_body(TlsContext &context) {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.post("/upload", upload);
    loop.spawn(http::serve_tls(loop, listener, context, router, {.body = 200ms}, {.max_streamed_body = 3 * 1024 * 1024}));
    std::thread client([&, port = listener.port()] {
        const std::string head = "POST /upload HTTP/1.1\r\nHost: x\r\nConnection: close\r\n";
        const std::string size = "200000", data(0x200000, 'x'); // 2 MiB, over the limit for buffered bodies
        const std::string chunk = size + "\r\n" + data + "\r\n";
        CHECK(https(port, head + "Content-Length: " + std::to_string(data.size()) + "\r\n\r\n" + data).ends_with("got 2097152"));
        CHECK(https(port, head + "Transfer-Encoding: chunked\r\n\r\n" + chunk + "0\r\n\r\n").ends_with("got 2097152"));
        CHECK(https(port, head + "Transfer-Encoding: chunked\r\n\r\n" + chunk + chunk + "0\r\n\r\n").starts_with("HTTP/1.1 413"));
        CHECK(https(port, head + "Content-Length: 10\r\n\r\nabc").empty()); // the body stalls
        const int fd = open_to(port); // leaves in the middle of the body
        SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
        SSL *ssl = SSL_new(ctx);
        SSL_set_fd(ssl, fd);
        const std::string partial = head + "Content-Length: 10\r\n\r\nabc";
        CHECK(SSL_connect(ssl) == 1 && SSL_write(ssl, partial.data(), static_cast<int>(partial.size())) > 0);
        SSL_free(ssl);
        SSL_CTX_free(ctx);
        ::close(fd);
        std::this_thread::sleep_for(100ms);
        loop.stop();
    });
    loop.run();
    client.join();
}

// The common name of the certificate the server shows to this SNI name ("" sends none), and the protocol ALPN chose.
std::pair<std::string, std::string> shown(std::uint16_t port, const std::string &server_name) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    SSL *ssl = SSL_new(ctx);
    const int fd = open_to(port);
    SSL_set_fd(ssl, fd);
    if (!server_name.empty()) SSL_set_tlsext_host_name(ssl, server_name.c_str());
    const std::string offer = "\x02h2";
    SSL_set_alpn_protos(ssl, reinterpret_cast<const unsigned char *>(offer.data()), static_cast<unsigned int>(offer.size()));
    CHECK(SSL_connect(ssl) == 1);
    X509 *cert = SSL_get1_peer_certificate(ssl);
    char common_name[256]{};
    CHECK(cert && X509_NAME_get_text_by_NID(X509_get_subject_name(cert), NID_commonName, common_name, sizeof common_name) > 0);
    const unsigned char *protocol = nullptr;
    unsigned int length = 0;
    SSL_get0_alpn_selected(ssl, &protocol, &length);
    const std::string chosen(reinterpret_cast<const char *>(protocol), length);
    X509_free(cert);
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    ::close(fd);
    return {common_name, chosen};
}

// One request over a connection of the given client context; whether it took up an earlier session.
Task<bool> resumed_request(EventLoop &loop, std::uint16_t port, TlsContext &client, std::string key) {
    TlsStream stream(co_await connect(loop, "127.0.0.1", port), client, "localhost");
    stream.reuse_session(key);
    co_await stream.handshake(Clock::now() + 5s);
    const std::string request = "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    co_await stream.write_all(std::as_bytes(std::span(request)), Clock::now() + 5s);
    std::array<std::byte, 1024> buffer; // the ticket of TLS 1.3 arrives with the answer
    while (co_await stream.read_some(buffer, Clock::now() + 5s)) {}
    co_return stream.resumed();
}

// The second connection resumes; reload() swaps in new files for later connections and keeps the old on failure.
void test_reload_and_resumption(const std::filesystem::path &dir) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    make_certificate(dir, "before", "live-");
    make_certificate(dir, "named-before", "named-");
    TlsContext context(path("live-cert.pem"), path("live-key.pem"));
    context.add_certificate("named.test", path("named-cert.pem"), path("named-key.pem"));
    with_server(context, {}, [&](std::uint16_t port) {
        CHECK(shown(port, "").first == "before" && shown(port, "named.test").first == "named-before");
        make_certificate(dir, "after", "live-");
        make_certificate(dir, "named-after", "named-");
        CHECK(shown(port, "").first == "before"); // not read yet
        context.reload();
        CHECK(shown(port, "").first == "after" && shown(port, "named.test").first == "named-after");
        std::ofstream(path("live-cert.pem")) << "half written";
        bool refused = false;
        try { context.reload(); } catch (const std::runtime_error &) { refused = true; }
        CHECK(refused && shown(port, "").first == "after" && shown(port, "named.test").first == "named-after");
    });

    TlsContext steady(path("cert.pem"), path("key.pem")); // for localhost, which the client checks
    with_server(steady, {}, [&](std::uint16_t port) {
        TlsContext client(TlsContext::client, path("cert.pem"));
        const auto resumed = [&](const std::string &key) {
            EventLoop loop;
            bool result = false;
            loop.spawn([](EventLoop &loop, std::uint16_t port, TlsContext &client, std::string key, bool &result) -> Task<> {
                result = co_await resumed_request(loop, port, client, key);
                loop.stop();
            }(loop, port, client, key, result));
            loop.run();
            return result;
        };
        CHECK(!resumed("one") && resumed("one") && resumed("one"));
        CHECK(!resumed("two")); // another key starts afresh
    });

    make_certificate(dir, "peer", "peer-"); // a resumed session with a client certificate works too
    TlsContext asking(path("cert.pem"), path("key.pem"));
    asking.require_client_certificate(path("peer-cert.pem"));
    with_server(asking, {}, [&](std::uint16_t port) {
        TlsContext client(TlsContext::client, path("cert.pem"), path("peer-cert.pem"), path("peer-key.pem"));
        const auto resumed = [&] {
            EventLoop loop;
            bool result = false;
            loop.spawn([](EventLoop &loop, std::uint16_t port, TlsContext &client, bool &result) -> Task<> {
                result = co_await resumed_request(loop, port, client, "mutual");
                loop.stop();
            }(loop, port, client, result));
            loop.run();
            return result;
        };
        CHECK(!resumed() && resumed());
    });
}

// http::run reads the certificate again on SIGHUP when asked to.
void test_reload_on_sighup(const std::filesystem::path &dir) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    make_certificate(dir, "old", "hup-");
    std::uint16_t port;
    { EventLoop loop; TcpListener probe(loop, "127.0.0.1", 0); port = probe.port(); }
    std::thread client([&] {
        for (int i = 0; i < 100; ++i) { // until run() is listening
            const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_port = htons(port);
            ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
            const bool up = ::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0;
            ::close(fd);
            if (up) break;
            std::this_thread::sleep_for(10ms);
        }
        CHECK(shown(port, "").first == "old");
        make_certificate(dir, "new", "hup-");
        ::kill(::getpid(), SIGHUP);
        std::this_thread::sleep_for(200ms);
        CHECK(shown(port, "").first == "new");
        ::kill(::getpid(), SIGINT);
    });
    http::Options options{.port = port, .threads = 2, .certificate = path("hup-cert.pem"), .private_key = path("hup-key.pem"), .reload_certificate_on_sighup = true};
    http::run(options, plain_hello);
    client.join();
}

Task<> password_checks(EventLoop &loop) {
    const std::string stored = co_await hash_password("correct horse");
    CHECK(stored.starts_with("$scrypt$ln=14,r=8,p=5$") && stored.size() == 22 + 22 + 1 + 43);
    CHECK(co_await verify_password("correct horse", stored));
    CHECK(!co_await verify_password("correct horsf", stored));
    CHECK(!co_await verify_password("", stored));
    CHECK(co_await hash_password("correct horse") != stored); // a new salt
    // A line made elsewhere (Python's hashlib.scrypt: password "pleaseletmein", salt "0123456789abcdef", n=16, r=1, p=1).
    CHECK(co_await verify_password("pleaseletmein", "$scrypt$ln=4,r=1,p=1$MDEyMzQ1Njc4OWFiY2RlZg$ABvWpMhIeWXSymcZMrkOqkRiflnDWviKG+urhSohXcs"));
    std::string flipped = stored;
    flipped[flipped.size() - 2] = flipped[flipped.size() - 2] == 'A' ? 'B' : 'A';
    for (const std::string &bad : {std::string(), flipped, stored.substr(0, stored.size() - 1), std::string("plain"), std::string("$scrypt$ln=40,r=8,p=1$MDEyMzQ1Njc4OWFiY2RlZg$") + std::string(43, 'A'),
                                   std::string("$scrypt$ln=14,r=999,p=1$x$y")})
        CHECK(!co_await verify_password("correct horse", bad));
    CHECK(!co_await verify_password(std::string(1025, 'a'), stored));
    bool refused = false;
    try { co_await hash_password(std::string(1025, 'a')); } catch (const http::Error &e) { refused = e.status() == 400; }
    CHECK(refused);
    struct Ticks { int count = 0; bool done = false; };
    const auto ticks = std::make_shared<Ticks>(); // the ticker may wake once more after this function is gone
    loop.spawn([](std::shared_ptr<Ticks> ticks) -> Task<> { while (!ticks->done) { co_await sleep_for(1ms); ++ticks->count; } }(ticks));
    co_await verify_password("x", stored);
    ticks->done = true;
    CHECK(ticks->count > 5); // the loop went on meanwhile
    loop.stop();
}

// serve_tls reports responses as serve does, over HTTP/1.1 and HTTP/2.
void test_monitor(const std::filesystem::path &dir) {
    TlsContext context((dir / "cert.pem").string(), (dir / "key.pem").string());
    const auto entries = std::make_shared<std::vector<http::LogEntry>>();
    const http::Metrics metrics;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve_tls(loop, listener, context, [](http::Request) -> Async<http::Response> { co_return http::Response{.body = "ok"}; }, {}, {},
                               {.log = [entries](const http::LogEntry &e) { entries->push_back(e); }, .metrics = metrics}));
    loop.spawn([](EventLoop &loop, std::uint16_t port, std::string ca) -> Task<> {
        for (const bool http2 : {false, true}) {
            http::ClientOptions options{.ca_file = ca};
            options.http2 = http2;
            CHECK((co_await http::get("https://localhost:" + std::to_string(port) + "/a", options)).body == "ok");
        }
        co_await sleep_for(std::chrono::milliseconds(50));
        loop.stop();
    }(loop, listener.port(), (dir / "cert.pem").string()));
    loop.run();
    CHECK(entries->size() == 2 && (*entries)[0].major_version == 1 && (*entries)[1].major_version == 2 && (*entries)[1].path == "/a");
    CHECK(metrics.text().find("itda_requests_total{status=\"200\"} 2\n") != std::string::npos);
}

void test_passwords() {
    EventLoop loop;
    loop.spawn(password_checks(loop));
    loop.run();
}

// add_certificate picks by SNI name: exact, then a one-label wildcard, else the constructor's certificate.
void test_sni(const std::filesystem::path &dir) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    for (const std::string name : {"exact", "wild", "newer"}) make_certificate(dir, name.c_str(), name + "-");
    TlsContext context(path("cert.pem"), path("key.pem"));
    context.add_certificate("*.example.org", path("wild-cert.pem"), path("wild-key.pem"));
    context.add_certificate("a.example.org", path("wild-cert.pem"), path("wild-key.pem"));
    context.add_certificate("A.example.org", path("exact-cert.pem"), path("exact-key.pem")); // replaces the line above
    int refused = 0;
    try { context.add_certificate("x.test", path("missing.pem"), path("key.pem")); } catch (const std::runtime_error &) { ++refused; }
    try { context.add_certificate("", path("cert.pem"), path("key.pem")); } catch (const std::runtime_error &) { ++refused; }
    TlsContext client(TlsContext::client);
    try { client.add_certificate("x.test", path("cert.pem"), path("key.pem")); } catch (const std::runtime_error &) { ++refused; }
    CHECK(refused == 3);

    with_server(context, {}, [](std::uint16_t port) {
        const std::pair<const char *, const char *> cases[] = {
            {"a.example.org", "exact"}, {"a.EXAMPLE.org", "exact"}, {"b.example.org", "wild"}, {"example.org", "localhost"},
            {"c.b.example.org", "localhost"}, {".example.org", "localhost"}, {"x.test", "localhost"}, {"", "localhost"}};
        for (const auto &[server_name, expected] : cases) {
            const auto [common_name, protocol] = shown(port, server_name);
            if (common_name != expected) std::fprintf(stderr, "SNI \"%s\" got %s\n", server_name, common_name.c_str());
            CHECK(common_name == expected && protocol == "h2"); // HTTP/2 is negotiated whichever certificate is used
        }
    });
}

Task<http::Response> whoami(const http::Request &r) { co_return http::Response::text("[" + r.client_name + "]"); }

Task<> greet(http::Request r, http::WebSocket ws) { co_await ws.send("[" + r.client_name + "]"); }

Task<> mtls_checks(EventLoop &loop, std::uint16_t port, std::filesystem::path dir) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    const std::string url = "https://localhost:" + std::to_string(port) + "/";
    http::ClientOptions known;
    known.ca_file = path("cert.pem");
    http::ClientOptions stranger = known, nobody = known;
    known.certificate = path("alice-cert.pem");
    known.private_key = path("alice-key.pem");
    stranger.certificate = path("mallory-cert.pem");
    stranger.private_key = path("mallory-key.pem");
    const auto got = co_await http::get(url, known);
    CHECK(got.status == 200 && got.body == "[alice]");
    CHECK(co_await fails_with(http::get(url, nobody), ""));
    CHECK(co_await fails_with(http::get(url, stranger), ""));
    CHECK((co_await http::get(url, known)).body == "[alice]"); // the server survived the refusals
    http::ClientOptions over_h2 = known;
    over_h2.http2 = true;
    const http::Client shared(over_h2);
    for (int i = 0; i < 3; ++i) CHECK((co_await shared.get(url)).body == "[alice]");
    http::WebSocket ws = co_await http::connect_websocket("wss" + url.substr(5) + "ws", known);
    CHECK(co_await ws.receive() == "[alice]");
    CHECK(!co_await ws.receive() && ws.close_code() == 1000);
    http::WebSocket tunnel = co_await http::connect_websocket("wss" + url.substr(5) + "ws", over_h2); // RFC 8441
    CHECK(co_await tunnel.receive() == "[alice]");
    CHECK(!co_await tunnel.receive() && tunnel.close_code() == 1000);
    loop.stop();
}

// A CRL signed by dir/prefix key.pem, the self-signed certificate being its own issuer; it names that certificate when revoked.
std::string make_crl(const std::filesystem::path &dir, const std::string &prefix, bool revoked) {
    FILE *c = std::fopen((dir / (prefix + "cert.pem")).c_str(), "r"), *k = std::fopen((dir / (prefix + "key.pem")).c_str(), "r");
    CHECK(c && k);
    X509 *cert = PEM_read_X509(c, nullptr, nullptr, nullptr);
    EVP_PKEY *key = PEM_read_PrivateKey(k, nullptr, nullptr, nullptr);
    std::fclose(c);
    std::fclose(k);
    X509_CRL *crl = X509_CRL_new();
    ASN1_TIME *when = ASN1_TIME_new();
    CHECK(cert && key && crl && when);
    X509_CRL_set_version(crl, 1);
    X509_CRL_set_issuer_name(crl, X509_get_subject_name(cert));
    X509_gmtime_adj(when, 0);
    X509_CRL_set1_lastUpdate(crl, when);
    if (revoked) {
        X509_REVOKED *entry = X509_REVOKED_new();
        X509_REVOKED_set_serialNumber(entry, X509_get_serialNumber(cert));
        X509_REVOKED_set_revocationDate(entry, when);
        X509_CRL_add0_revoked(crl, entry);
    }
    X509_gmtime_adj(when, 3600);
    X509_CRL_set1_nextUpdate(crl, when);
    CHECK(X509_CRL_sign(crl, key, EVP_sha256()) > 0);
    const std::string out = (dir / (prefix + (revoked ? "revoked.pem" : "crl.pem"))).string();
    FILE *file = std::fopen(out.c_str(), "w");
    CHECK(file && PEM_write_X509_CRL(file, crl) == 1);
    std::fclose(file);
    ASN1_TIME_free(when);
    X509_CRL_free(crl);
    EVP_PKEY_free(key);
    X509_free(cert);
    return out;
}

Task<> optional_checks(EventLoop &loop, std::uint16_t port, std::filesystem::path dir, bool alice_revoked, std::string server_crl) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    const std::string url = "https://localhost:" + std::to_string(port) + "/";
    http::ClientOptions nobody;
    nobody.ca_file = path("cert.pem");
    http::ClientOptions alice = nobody, stranger = nobody;
    alice.certificate = path("alice-cert.pem");
    alice.private_key = path("alice-key.pem");
    stranger.certificate = path("mallory-cert.pem");
    stranger.private_key = path("mallory-key.pem");
    CHECK((co_await http::get(url, nobody)).body == "[]"); // no certificate is fine
    CHECK(co_await fails_with(http::get(url, stranger), ""));
    if (alice_revoked) CHECK(co_await fails_with(http::get(url, alice), ""));
    else CHECK((co_await http::get(url, alice)).body == "[alice]");
    nobody.crl_file = server_crl; // the client's own check of the server certificate
    CHECK(co_await fails_with(http::get(url, nobody), "verification failed"));
    loop.stop();
}

void test_optional_certificate_and_revocation(const std::filesystem::path &dir) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    make_certificate(dir, "alice", "alice-");
    make_certificate(dir, "mallory", "mallory-");
    const std::string server_revoked = make_crl(dir, "", true);
    for (const bool revoked : {false, true}) {
        TlsContext context(path("cert.pem"), path("key.pem"));
        context.request_client_certificate(path("alice-cert.pem"));
        context.add_revocation_list(make_crl(dir, "alice-", revoked));
        int refused = 0;
        try { context.add_revocation_list(path("missing.pem")); } catch (const std::runtime_error &) { ++refused; }
        try { context.add_revocation_list(path("cert.pem")); } catch (const std::runtime_error &) { ++refused; } // holds no CRL
        CHECK(refused == 2);
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        http::Router router;
        router.get("/", whoami);
        loop.spawn(http::serve_tls(loop, listener, context, router));
        loop.spawn(optional_checks(loop, listener.port(), dir, revoked, server_revoked));
        loop.run();
    }
}

// An OCSP response about dir/cert.pem, signed with the key of dir/signer (the certificate is its own issuer), good for `valid` seconds.
std::string make_ocsp(const std::filesystem::path &dir, const std::string &name, int status, long valid, const std::string &signer = "") {
    const auto read_cert = [&](const std::string &prefix) {
        FILE *f = std::fopen((dir / (prefix + "cert.pem")).c_str(), "r");
        CHECK(f);
        X509 *cert = PEM_read_X509(f, nullptr, nullptr, nullptr);
        std::fclose(f);
        return cert;
    };
    X509 *subject = read_cert(""), *signing = read_cert(signer);
    FILE *k = std::fopen((dir / (signer + "key.pem")).c_str(), "r");
    CHECK(k);
    EVP_PKEY *key = PEM_read_PrivateKey(k, nullptr, nullptr, nullptr);
    std::fclose(k);
    OCSP_BASICRESP *basic = OCSP_BASICRESP_new();
    OCSP_CERTID *id = OCSP_cert_to_id(EVP_sha1(), subject, subject);
    ASN1_TIME *updated = X509_gmtime_adj(nullptr, -3600), *next = X509_gmtime_adj(nullptr, valid);
    CHECK(subject && signing && key && basic && id && updated && next);
    CHECK(OCSP_basic_add1_status(basic, id, status, 0, status == V_OCSP_CERTSTATUS_REVOKED ? updated : nullptr, updated, next));
    CHECK(OCSP_basic_sign(basic, signing, key, EVP_sha256(), nullptr, 0) == 1);
    OCSP_RESPONSE *response = OCSP_response_create(OCSP_RESPONSE_STATUS_SUCCESSFUL, basic);
    unsigned char *der = nullptr;
    const int length = i2d_OCSP_RESPONSE(response, &der);
    CHECK(length > 0);
    const std::string out = (dir / name).string();
    std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char *>(der), length);
    OPENSSL_free(der);
    OCSP_RESPONSE_free(response);
    OCSP_BASICRESP_free(basic);
    OCSP_CERTID_free(id);
    ASN1_TIME_free(updated);
    ASN1_TIME_free(next);
    EVP_PKEY_free(key);
    X509_free(subject);
    X509_free(signing);
    return out;
}

// "" when the request succeeds, otherwise why not.
Task<std::string> get_error(std::string url, http::ClientOptions options) {
    try { co_await http::get(url, options); } catch (const std::exception &e) { co_return e.what(); }
    co_return "";
}

Task<> ocsp_checks(EventLoop &loop, std::uint16_t port, std::string ca, std::string expected, std::string required) {
    http::ClientOptions options{.ca_file = ca};
    const std::string url = "https://localhost:" + std::to_string(port) + "/";
    const std::string plain = co_await get_error(url, options);
    options.require_ocsp = true;
    const std::string strict = co_await get_error(url, options);
    CHECK(expected.empty() ? plain.empty() : plain.find(expected) != std::string::npos);
    CHECK(required.empty() ? strict.empty() : strict.find(required) != std::string::npos);
    loop.stop();
}

Task<> renewed_checks(EventLoop &loop, std::uint16_t port, std::string ca, std::filesystem::path dir) {
    const http::ClientOptions options{.ca_file = ca};
    const std::string url = "https://localhost:" + std::to_string(port) + "/";
    CHECK((co_await get_error(url, options)).empty());
    std::ofstream(dir / "live.ocsp") << "half written"; // not a response: the previous one stays
    co_await sleep_for(1100ms);
    CHECK((co_await get_error(url, options)).empty());
    make_ocsp(dir, "live.ocsp", V_OCSP_CERTSTATUS_REVOKED, 3600);
    co_await sleep_for(1100ms);
    CHECK((co_await get_error(url, options)).find("revoked (OCSP)") != std::string::npos);
    loop.stop();
}

void test_ocsp(const std::filesystem::path &dir) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    make_certificate(dir, "mallory", "other-");
    const std::string good = make_ocsp(dir, "good.ocsp", V_OCSP_CERTSTATUS_GOOD, 3600), revoked = make_ocsp(dir, "revoked.ocsp", V_OCSP_CERTSTATUS_REVOKED, 3600),
                      stale = make_ocsp(dir, "stale.ocsp", V_OCSP_CERTSTATUS_GOOD, -1800), unknown = make_ocsp(dir, "unknown.ocsp", V_OCSP_CERTSTATUS_UNKNOWN, 3600),
                      forged = make_ocsp(dir, "forged.ocsp", V_OCSP_CERTSTATUS_GOOD, 3600, "other-");
    const std::string missing = "no current OCSP response", bad = "revoked (OCSP)";
    struct Case { std::string staple, plain, required; };
    for (const Case &c : {Case{"", "", missing}, {good, "", ""}, {revoked, bad, bad}, {stale, "", missing}, {unknown, "", missing}, {forged, "", missing}}) {
        TlsContext context(path("cert.pem"), path("key.pem"));
        if (!c.staple.empty()) context.staple_ocsp(c.staple);
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        http::Router router;
        router.get("/", whoami);
        loop.spawn(http::serve_tls(loop, listener, context, router));
        loop.spawn(ocsp_checks(loop, listener.port(), path("cert.pem"), c.plain, c.required));
        loop.run();
    }
    { // the certificate chosen by name has its own response
        TlsContext context(path("cert.pem"), path("key.pem"));
        context.staple_ocsp(revoked);
        context.add_certificate("localhost", path("cert.pem"), path("key.pem"), good);
        int refused = 0;
        try { context.staple_ocsp(path("cert.pem")); } catch (const std::runtime_error &) { ++refused; }
        try { context.staple_ocsp(path("nothing.ocsp")); } catch (const std::runtime_error &) { ++refused; }
        CHECK(refused == 2);
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        http::Router router;
        router.get("/", whoami);
        loop.spawn(http::serve_tls(loop, listener, context, router));
        loop.spawn(ocsp_checks(loop, listener.port(), path("cert.pem"), "", ""));
        loop.run();
    }
    TlsContext context(path("cert.pem"), path("key.pem"));
    context.staple_ocsp(make_ocsp(dir, "live.ocsp", V_OCSP_CERTSTATUS_GOOD, 3600));
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.get("/", whoami);
    loop.spawn(http::serve_tls(loop, listener, context, router));
    loop.spawn(renewed_checks(loop, listener.port(), path("cert.pem"), dir));
    loop.run();
}

// A client with this certificate ("" for none) sends input and returns what comes back until the close; resumes session when given.
std::string as_client(std::uint16_t port, const std::filesystem::path &dir, const std::string &who, const std::string &server_name, const std::string &offer,
                      const std::string &input, SSL_SESSION **session = nullptr, bool *resumed = nullptr) {
    static SSL_CTX *contexts[2] = {SSL_CTX_new(TLS_client_method()), SSL_CTX_new(TLS_client_method())};
    SSL_CTX *ctx = contexts[who.empty()];
    if (!who.empty()) CHECK(SSL_CTX_use_certificate_chain_file(ctx, (dir / (who + "-cert.pem")).c_str()) == 1 && SSL_CTX_use_PrivateKey_file(ctx, (dir / (who + "-key.pem")).c_str(), SSL_FILETYPE_PEM) == 1);
    SSL *ssl = SSL_new(ctx);
    const int fd = open_to(port);
    SSL_set_fd(ssl, fd);
    SSL_set_tlsext_host_name(ssl, server_name.c_str());
    SSL_set_alpn_protos(ssl, reinterpret_cast<const unsigned char *>(offer.data()), static_cast<unsigned int>(offer.size()));
    if (session && *session) SSL_set_session(ssl, *session);
    std::string out;
    if (SSL_connect(ssl) == 1 && SSL_write(ssl, input.data(), static_cast<int>(input.size())) > 0) {
        std::array<char, 4096> buffer;
        for (int n; (n = SSL_read(ssl, buffer.data(), buffer.size())) > 0;) {
            out.append(buffer.data(), static_cast<std::size_t>(n));
            if (out.find("[alice]") != std::string::npos) break; // HTTP/2 and WebSocket connections stay open
        }
    }
    if (resumed) *resumed = SSL_session_reused(ssl);
    if (session) { SSL_SESSION_free(*session); *session = SSL_get1_session(ssl); }
    SSL_shutdown(ssl);
    SSL_free(ssl);
    ERR_clear_error();
    ::close(fd);
    return out;
}

// require_client_certificate on HTTP/1.1, HTTP/2, WebSocket, an SNI certificate and a resumed session.
void test_client_certificate(const std::filesystem::path &dir) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    for (const std::string name : {"alice", "mallory", "named", "later"}) make_certificate(dir, name.c_str(), name + "-");
    TlsContext context(path("cert.pem"), path("key.pem"));
    context.add_certificate("before.test", path("named-cert.pem"), path("named-key.pem"));
    context.require_client_certificate(path("alice-cert.pem"));
    context.add_certificate("after.test", path("later-cert.pem"), path("later-key.pem"));
    int refused = 0;
    try { context.require_client_certificate(path("missing.pem")); } catch (const std::runtime_error &) { ++refused; }
    TlsContext client(TlsContext::client);
    try { client.require_client_certificate(path("alice-cert.pem")); } catch (const std::runtime_error &) { ++refused; }
    CHECK(refused == 2);

    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    http::Router router;
    router.get("/", whoami);
    router.websocket("/ws", greet);
    loop.spawn(http::serve_tls(loop, listener, context, router));
    loop.spawn(mtls_checks(loop, listener.port(), dir));
    loop.run();

    EventLoop second;
    TcpListener again(second, "127.0.0.1", 0);
    second.spawn(http::serve_tls(second, again, context, router));
    std::thread raw([&, port = again.port()] {
        const std::string get = "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
        for (const std::string name : {"localhost", "before.test", "after.test"}) {
            CHECK(as_client(port, dir, "alice", name, "", get).ends_with("[alice]"));
            CHECK(as_client(port, dir, "", name, "", get).empty());
        }
        SSL_SESSION *session = nullptr;
        bool resumed = false;
        CHECK(as_client(port, dir, "alice", "after.test", "", get, &session).ends_with("[alice]"));
        CHECK(as_client(port, dir, "alice", "after.test", "", get, &session, &resumed).ends_with("[alice]") && resumed);
        SSL_SESSION_free(session);
        // The preface, empty SETTINGS and "GET /" over https as HPACK static entries, with :authority "x".
        const std::string h2 = std::string("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n") + std::string("\0\0\0\4\0\0\0\0\0", 9) + std::string("\0\0\6\1\5\0\0\0\1\x82\x87\x84\x41\x01x", 15);
        CHECK(as_client(port, dir, "alice", "localhost", "\x02h2", h2).find("[alice]") != std::string::npos);
        const std::string upgrade = "GET /ws HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                                    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
        CHECK(as_client(port, dir, "alice", "localhost", "", upgrade).find("\x81\x07[alice]") != std::string::npos);
        second.stop();
    });
    second.run();
    raw.join();
}

// With enable_ktls (which changes nothing without support): files arrive whole, and a client that leaves in the middle of one does not
// raise SIGPIPE, neither while sending nor when the socket is closed with records still queued in the kernel.
void test_ktls(const std::filesystem::path &dir) {
    const auto path = [&](const std::string &file) { return (dir / file).string(); };
    std::filesystem::create_directories(dir / "files");
    std::ofstream(dir / "files" / "small.bin") << std::string(300'000, 'k');
    std::ofstream(dir / "files" / "huge.bin") << "";
    std::filesystem::resize_file(dir / "files" / "huge.bin", 32 * 1024 * 1024); // more than the socket buffers take
    TlsContext context(path("cert.pem"), path("key.pem"));
    context.enable_ktls();
    http::Router router;
    router.files("/f", path("files"));
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(http::serve_tls(loop, listener, context, router));
    std::thread client([&, port = listener.port()] {
        SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
        const auto ask = [&](const std::string &target, bool leave) {
            SSL *ssl = SSL_new(ctx);
            const int fd = open_to(port);
            SSL_set_fd(ssl, fd);
            const std::string request = "GET " + target + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
            CHECK(SSL_connect(ssl) == 1 && SSL_write(ssl, request.data(), static_cast<int>(request.size())) > 0);
            std::string out;
            std::array<char, 16384> buffer;
            for (int n; (n = SSL_read(ssl, buffer.data(), buffer.size())) > 0;) {
                out.append(buffer.data(), static_cast<std::size_t>(n));
                if (leave) break;
            }
            if (leave) { // FIN first, then a close with data unread: the server's next send meets EPIPE
                ::shutdown(fd, SHUT_WR);
                std::this_thread::sleep_for(100ms);
            }
            SSL_free(ssl);
            ERR_clear_error();
            ::close(fd);
            return out;
        };
        const auto whole = ask("/f/small.bin", false);
        CHECK(whole.ends_with("\r\n\r\n" + std::string(300'000, 'k')));
        for (int i = 0; i < 3; ++i) ask("/f/huge.bin", true);
        std::this_thread::sleep_for(200ms);
        CHECK(ask("/f/small.bin", false) == whole);
        SSL_CTX_free(ctx);
        loop.stop();
    });
    loop.run();
    client.join();
}

int main() {
    char pattern[] = "/tmp/itda-tls-XXXXXX";
    CHECK(::mkdtemp(pattern));
    const std::filesystem::path dir = pattern;
    make_certificate(dir);
    TlsContext context((dir / "cert.pem").string(), (dir / "key.pem").string());
    bool threw = false;
    try { TlsContext bad((dir / "missing.pem").string(), (dir / "key.pem").string()); } catch (const std::runtime_error &) { threw = true; }
    CHECK(threw);

    with_server(context, {}, [](std::uint16_t port) {
        const std::string two = "POST /a HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\n\r\nabcGET /b HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
        for (const std::size_t piece : {std::size_t{1}, two.size()}) {
            const auto out = https(port, two, piece);
            CHECK(count(out, "HTTP/1.1 200 OK") == 2 && out.find("POST /a 3") != std::string::npos && out.ends_with("GET /b 0"));
        }
        const std::string big(http::max_body_size, 'x'); // many TLS records, with partial writes in both directions
        CHECK(https(port, "POST /big HTTP/1.1\r\nHost: x\r\nConnection: close\r\nContent-Length: " + std::to_string(big.size()) + "\r\n\r\n" + big).ends_with("POST /big 1048576"));
        CHECK(https(port, "bad\r\n\r\n").starts_with("HTTP/1.1 400"));
        const int plain = open_to(port); // plaintext on a TLS port: the server drops it
        ::send(plain, "GET / HTTP/1.1\r\nHost: x\r\n\r\n", 28, MSG_NOSIGNAL);
        char byte;
        CHECK(::recv(plain, &byte, 1, 0) <= 0);
        ::close(plain);
        CHECK(https(port, "GET /again HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n").ends_with("GET /again 0")); // the server survived
    });

    with_server(context, {.handler = 100ms}, [](std::uint16_t port) {
        const auto late = https(port, "GET /slow HTTP/1.1\r\nHost: x\r\n\r\n");
        CHECK(late.starts_with("HTTP/1.1 503") && late.ends_with("{\"error\":\"handler timed out\"}\n"));
        std::this_thread::sleep_for(50ms); // the handler's wait was cancelled after the 503
    });
    CHECK(late_finished == 1);
    with_server(context, {.handshake = 200ms}, [](std::uint16_t port) {
        const int fd = open_to(port); // connects and never speaks
        const auto start = Clock::now();
        char byte;
        CHECK(::recv(fd, &byte, 1, 0) <= 0);
        CHECK(Clock::now() - start < 5s);
        ::close(fd);
    });

    test_streaming_body(context);
    CHECK(uploads_failed == 3);

    test_websocket(context);
    test_run_with_certificate(dir);
    test_https_client(context, dir);
    test_sni(dir);
    test_reload_and_resumption(dir);
    test_reload_on_sighup(dir);
    test_passwords();
    test_monitor(dir);
    test_client_certificate(dir);
    test_optional_certificate_and_revocation(dir);
    test_ktls(dir);
    test_ocsp(dir);

    std::filesystem::remove_all(dir);
    std::puts("all tls tests passed");
}
