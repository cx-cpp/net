#include "ieum/itda/tls.hpp"
#include "accept_internal.hpp"
#include "client_internal.hpp"
#include "http1_internal.hpp"
#include <cstring>
#include <cerrno>
#include <cstdint>
#include <new>
#include <optional>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <stdexcept>
#include <arpa/inet.h>
#include <openssl/x509v3.h>
#include <sys/socket.h>

namespace ieum::itda {

namespace {

[[noreturn]] void fail_with_queue(const std::string &what) {
    char text[256];
    ERR_error_string_n(ERR_get_error(), text, sizeof text);
    ERR_clear_error();
    throw std::runtime_error("itda: " + what + ": " + text);
}
[[noreturn]] void throw_errc(std::errc code, const char *what) { throw std::system_error(std::make_error_code(code), what); }

// A socket BIO that sends with MSG_NOSIGNAL; OpenSSL's own socket BIO would raise SIGPIPE.
int fd_of(BIO *b) noexcept { return static_cast<int>(reinterpret_cast<std::intptr_t>(BIO_get_data(b))); }
int bio_create(BIO *b) { BIO_set_init(b, 1); return 1; }
int bio_read(BIO *b, char *data, int length) {
    BIO_clear_retry_flags(b);
    if (length <= 0) return 0;
    const ssize_t n = ::recv(fd_of(b), data, static_cast<std::size_t>(length), 0);
    if (n >= 0) return static_cast<int>(n);
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) BIO_set_retry_read(b);
    return -1;
}
int bio_write(BIO *b, const char *data, int length) {
    BIO_clear_retry_flags(b);
    if (length <= 0) return 0;
    const ssize_t n = ::send(fd_of(b), data, static_cast<std::size_t>(length), MSG_NOSIGNAL);
    if (n >= 0) return static_cast<int>(n);
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) BIO_set_retry_write(b);
    return -1;
}
long bio_ctrl(BIO *, int command, long, void *) { return command == BIO_CTRL_FLUSH ? 1 : 0; }

BIO_METHOD *bio_method() {
    static BIO_METHOD *method = [] {
        BIO_METHOD *m = BIO_meth_new(BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "itda-socket");
        if (!m || !BIO_meth_set_create(m, bio_create) || !BIO_meth_set_read(m, bio_read) || !BIO_meth_set_write(m, bio_write) || !BIO_meth_set_ctrl(m, bio_ctrl)) throw std::bad_alloc();
        return m;
    }();
    return method;
}

// Marks the connections that offer HTTP/2.
int http2_index() { static const int index = SSL_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr); return index; }
int select_protocol(SSL *ssl, const unsigned char **out, unsigned char *out_length, const unsigned char *in, unsigned int length, void *) {
    if (!SSL_get_ex_data(ssl, http2_index())) return SSL_TLSEXT_ERR_NOACK;
    for (const std::string_view wanted : {"h2", "http/1.1"})
        for (unsigned int at = 0; at < length; at += 1u + in[at])
            if (in[at] == wanted.size() && at + 1 + wanted.size() <= length && std::memcmp(in + at + 1, wanted.data(), wanted.size()) == 0) {
                *out = in + at + 1;
                *out_length = in[at];
                return SSL_TLSEXT_ERR_OK;
            }
    return SSL_TLSEXT_ERR_NOACK;
}

} // namespace

TlsContext::TlsContext(const std::string &certificate_chain_pem, const std::string &private_key_pem) : ctx_(SSL_CTX_new(TLS_server_method())) {
    if (!ctx_) fail_with_queue("SSL_CTX_new");
    SSL_CTX_set_min_proto_version(ctx_, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx_, SSL_OP_NO_RENEGOTIATION | SSL_OP_IGNORE_UNEXPECTED_EOF); // a peer that just closes the socket reads as a plain EOF
    SSL_CTX_set_mode(ctx_, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_RELEASE_BUFFERS);
    if (SSL_CTX_use_certificate_chain_file(ctx_, certificate_chain_pem.c_str()) != 1 || SSL_CTX_use_PrivateKey_file(ctx_, private_key_pem.c_str(), SSL_FILETYPE_PEM) != 1 || SSL_CTX_check_private_key(ctx_) != 1) {
        SSL_CTX_free(ctx_);
        fail_with_queue("loading the certificate and key");
    }
    SSL_CTX_set_alpn_select_cb(ctx_, select_protocol, nullptr);
}

TlsContext::TlsContext(ClientTag, const std::string &ca_file) : ctx_(SSL_CTX_new(TLS_client_method())) {
    if (!ctx_) fail_with_queue("SSL_CTX_new");
    SSL_CTX_set_min_proto_version(ctx_, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx_, SSL_OP_NO_RENEGOTIATION | SSL_OP_IGNORE_UNEXPECTED_EOF);
    SSL_CTX_set_mode(ctx_, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_RELEASE_BUFFERS);
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
    if ((ca_file.empty() ? SSL_CTX_set_default_verify_paths(ctx_) : SSL_CTX_load_verify_locations(ctx_, ca_file.c_str(), nullptr)) != 1) {
        SSL_CTX_free(ctx_);
        fail_with_queue("loading the trusted certificates");
    }
}

TlsContext::~TlsContext() { SSL_CTX_free(ctx_); }

TlsStream::TlsStream(TcpStream tcp, TlsContext &context) : tcp_(std::move(tcp)), ssl_(SSL_new(context.native())) {
    BIO *bio = ssl_ ? BIO_new(bio_method()) : nullptr;
    if (!bio) { SSL_free(ssl_); throw std::bad_alloc(); }
    BIO_set_data(bio, reinterpret_cast<void *>(static_cast<std::intptr_t>(tcp_.fd())));
    SSL_set_bio(ssl_, bio, bio); // one BIO for both directions, owned by the SSL
    SSL_set_accept_state(ssl_);
}

TlsStream::TlsStream(TcpStream tcp, TlsContext &context, const std::string &server_name) : TlsStream(std::move(tcp), context) {
    SSL_set_connect_state(ssl_);
    unsigned char address[16];
    const bool numeric = ::inet_pton(AF_INET, server_name.c_str(), address) == 1 || ::inet_pton(AF_INET6, server_name.c_str(), address) == 1;
    if (numeric) { if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl_), server_name.c_str()) != 1) fail_with_queue("setting the expected address"); } // an address is no SNI name
    else if (SSL_set_tlsext_host_name(ssl_, server_name.c_str()) != 1 || SSL_set1_host(ssl_, server_name.c_str()) != 1) fail_with_queue("setting the expected host name");
}

void TlsStream::close() noexcept {
    if (established_ && !broken_) { ERR_clear_error(); SSL_shutdown(ssl_); } // one best-effort attempt, the socket is still open here
    established_ = false;
    tcp_.close();
}

TlsStream::~TlsStream() {
    close();
    SSL_free(ssl_);
    ERR_clear_error();
}

void TlsStream::offer_http2() noexcept { SSL_set_ex_data(ssl_, http2_index(), this); }

bool TlsStream::negotiated_http2() const noexcept {
    const unsigned char *name = nullptr;
    unsigned int length = 0;
    SSL_get0_alpn_selected(ssl_, &name, &length);
    return length == 2 && std::memcmp(name, "h2", 2) == 0;
}

void TlsStream::shutdown_send() noexcept {
    if (established_ && !broken_) { ERR_clear_error(); SSL_shutdown(ssl_); }
    established_ = false;
    ::shutdown(tcp_.fd(), SHUT_WR);
}

Task<bool> TlsStream::next(int result, const char *what, Deadline deadline) {
    switch (SSL_get_error(ssl_, result)) {
    case SSL_ERROR_WANT_READ:
        if (!co_await tcp_.loop().readable(tcp_.fd(), deadline)) throw_errc(std::errc::timed_out, what);
        co_return true;
    case SSL_ERROR_WANT_WRITE:
        if (!co_await tcp_.loop().writable(tcp_.fd(), deadline)) throw_errc(std::errc::timed_out, what);
        co_return true;
    case SSL_ERROR_ZERO_RETURN: co_return false;
    case SSL_ERROR_SYSCALL: {
        const int error = errno;
        broken_ = true;
        ERR_clear_error();
        if (error == 0) co_return false;
        throw std::system_error(error, std::system_category(), what);
    }
    default: {
        const long verify = SSL_get_verify_result(ssl_);
        broken_ = true;
        ERR_clear_error();
        if (verify != X509_V_OK) throw std::runtime_error(std::string("itda: tls certificate verification failed: ") + X509_verify_cert_error_string(verify));
        throw_errc(std::errc::protocol_error, what);
    }
    }
}

Task<> TlsStream::handshake(Deadline deadline) {
    while (true) {
        ERR_clear_error();
        const int result = SSL_is_server(ssl_) ? SSL_accept(ssl_) : SSL_connect(ssl_);
        if (result == 1) { established_ = true; co_return; }
        if (!co_await next(result, "tls handshake", deadline)) throw_errc(std::errc::connection_reset, "tls handshake");
    }
}

Task<std::size_t> TlsStream::read_some(std::span<std::byte> buffer, Deadline deadline) {
    while (true) {
        ERR_clear_error();
        std::size_t n = 0;
        co_await tcp_.turn();
        const int result = SSL_read_ex(ssl_, buffer.data(), buffer.size(), &n);
        if (result == 1) co_return n;
        if (!co_await next(result, "tls read", deadline)) co_return 0;
    }
}

Task<> TlsStream::write_all(std::span<const std::byte> data, Deadline deadline) {
    while (!data.empty()) {
        ERR_clear_error();
        std::size_t n = 0;
        co_await tcp_.turn();
        const int result = SSL_write_ex(ssl_, data.data(), data.size(), &n);
        if (result == 1) data = data.subspan(n);
        else if (!co_await next(result, "tls write", deadline)) throw_errc(std::errc::broken_pipe, "tls write");
    }
}

namespace http {

namespace {
// Timeouts, resets and TLS failures just end the connection without logging.
Task<> tls_session(TcpStream tcp, std::shared_ptr<detail::Shared> shared, TlsContext *context) {
    struct Active { detail::Shared &s; ~Active() { --s.active; } } active{*shared}; // the caller already counted this connection
    try {
        TlsStream stream(std::move(tcp), *context);
        if (shared->limits.http2) stream.offer_http2();
        co_await stream.handshake(Clock::now() + shared->timeouts.handshake);
        if (stream.negotiated_http2()) co_await detail::h2_session(stream, shared->handler, shared->timeouts, shared->limits.max_streamed_body, {});
        else co_await detail::exchange(stream, shared->handler, shared->timeouts, shared->limits);
    } catch (const std::system_error &) {}
}
} // namespace

namespace {
Task<Response> https_fetch(std::string method, std::string url, std::string body, ClientOptions options) {
    const Deadline deadline = Clock::now() + options.timeout;
    const detail::Url target = detail::parse_url(url);
    detail::check_request(method, options);
    const std::string request = detail::build_request(method, target, body, options);
    TcpStream tcp = co_await connect(target.host, target.port, deadline);
    static TlsContext shared(TlsContext::client); // the system trust store, built on first use
    std::optional<TlsContext> own;
    if (!options.ca_file.empty()) own.emplace(TlsContext::client, options.ca_file);
    TlsStream stream(std::move(tcp), own ? *own : shared, target.host);
    co_await stream.handshake(deadline);
    co_await stream.write_all(std::as_bytes(std::span(request)), deadline);
    co_return co_await detail::read_response(stream, method == "HEAD", deadline);
}
} // namespace

namespace {
std::shared_ptr<void> make_context(const std::string &certificate, const std::string &private_key) { return std::make_shared<TlsContext>(certificate, private_key); }
Task<> serve_context(EventLoop &loop, TcpListener &listener, void *context, Handler handler, Timeouts timeouts, Limits limits) {
    return serve_tls(loop, listener, *static_cast<TlsContext *>(context), std::move(handler), timeouts, limits);
}
} // namespace

void detail::enable_https() {
    detail::set_https_fetch(&https_fetch);
    detail::set_tls_server(&make_context, &serve_context);
}

Task<> serve_tls(EventLoop &loop, TcpListener &listener, TlsContext &context, Handler handler, Timeouts timeouts, Limits limits) {
    return detail::accept_loop(loop, listener, std::move(handler), timeouts, limits, false, [&context](TcpStream stream, std::shared_ptr<detail::Shared> shared) { return tls_session(std::move(stream), std::move(shared), &context); });
}

} // namespace http

} // namespace ieum::itda
