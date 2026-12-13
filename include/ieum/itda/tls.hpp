#pragma once
#include "ieum/itda/http.hpp"
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

struct ssl_st;
struct ssl_ctx_st;

namespace ieum::itda {

namespace detail {
struct OcspStaple;
struct TlsSocket { int fd; bool more; }; // what the BIO sends to; more: another record follows at once
} // namespace detail

// TLS settings (TLS 1.2+); keep it alive while any TlsStream or serve_tls uses it. Sharing one context between threads is fine.
class TlsContext {
public:
    struct ClientTag {};
    static constexpr ClientTag client{};

    TlsContext(const std::string &certificate_chain_pem, const std::string &private_key_pem); // server side: file paths; throws std::runtime_error
    // Client side: verifies the server certificate and name against the system trust store, or against ca_file (a PEM file) when given.
    // certificate_chain_pem and private_key_pem are the client certificate, for servers that require one.
    explicit TlsContext(ClientTag, const std::string &ca_file = {}, const std::string &certificate_chain_pem = {}, const std::string &private_key_pem = {}); // throws std::runtime_error
    TlsContext(const TlsContext &) = delete;
    TlsContext &operator=(const TlsContext &) = delete;
    ~TlsContext();
    // Server side, before serving: this certificate answers the SNI name ("example.com" or "*.example.com"); other names get the constructor's.
    // ocsp_response is that certificate's, see staple_ocsp.
    void add_certificate(const std::string &name, const std::string &certificate_chain_pem, const std::string &private_key_pem, const std::string &ocsp_response = {}); // throws std::runtime_error
    // Server side, before serving: sends the OCSP response of this file (DER, as "openssl ocsp -respout" writes it) with the
    // constructor's certificate. The file is read again when it changes, so it can be renewed while serving.
    void staple_ocsp(const std::string &response_file); // throws std::runtime_error
    // Client side, before use: the handshake fails unless the server sends a current OCSP response saying its certificate is good.
    // Without this, only a response saying "revoked" fails it.
    void require_ocsp_staple() noexcept { require_ocsp_ = true; }
    // Server side, before serving: the handshake fails unless the client has a certificate signed by a CA in ca_file (PEM).
    void require_client_certificate(const std::string &ca_file); // throws std::runtime_error
    // Like require_client_certificate, but a client without a certificate is let in too, with an empty client_name. A bad one still fails.
    void request_client_certificate(const std::string &ca_file); // throws std::runtime_error
    // Server or client, before use: certificates named in this list of revoked ones (a PEM CRL) are refused. On a server it applies to client
    // certificates. Once a list is added, a peer whose issuer has none, or only an expired one, is refused as well.
    void add_revocation_list(const std::string &crl_file); // throws std::runtime_error
    // Before use: lets the Linux kernel encrypt what connections send (kTLS), so that files are served with sendfile. Returns false,
    // changing nothing, when OpenSSL was built without it; a connection whose cipher or kernel cannot do it goes on as usual.
    bool enable_ktls() noexcept;
    // Server side, also while serving and from any thread: reads the certificate, key, CA, revocation list and OCSP files again;
    // connections from now on use them. Throws std::runtime_error, keeping what was there, when one of them cannot be read.
    // Settings made through native() are not carried over.
    void reload();
    ssl_ctx_st *native() const noexcept { return ctx_; }

private:
    friend class TlsStream;
    bool ktls_ = false, require_ocsp_ = false;
    std::vector<std::unique_ptr<detail::OcspStaple>> staples_; // one per certificate that has a response
    void staple(ssl_ctx_st *ctx, const std::string &response_file);
    void verify_with(const std::string &ca_file, bool required);
    static int select_certificate(ssl_st *ssl, int *alert, void *self) noexcept;
    ssl_st *new_connection(); // SSL_new, safe against reload()
    struct Files { std::string certificate, private_key, ocsp_response; };
    struct Name { std::string name; Files files; ssl_ctx_st *ctx; };
    ssl_ctx_st *make_server(const Files &files); // a context with every setting made so far
    std::mutex mutex_; // ctx_ and names_, which reload() swaps
    ssl_ctx_st *ctx_;
    bool client_side_ = false;
    std::string client_ca_; // empty: no client certificate is asked for
    bool client_required_ = true;
    std::vector<std::string> revocation_lists_;
    Files files_; // of the constructor
    std::vector<Name> names_;
};

// One TLS connection over a TcpStream; same read/write contract as TcpStream. Do not move it.
class TlsStream {
public:
    TlsStream(TcpStream tcp, TlsContext &context); // server side
    TlsStream(TcpStream tcp, TlsContext &context, const std::string &server_name); // client side: sends server_name (SNI) and checks the certificate against it
    TlsStream(const TlsStream &) = delete;
    TlsStream &operator=(const TlsStream &) = delete;
    ~TlsStream(); // sends close_notify once if the connection is healthy

    Task<> handshake(Deadline deadline = no_deadline); // throws std::system_error on failure or timeout
    Task<std::size_t> read_some(std::span<std::byte> buffer, Deadline deadline = no_deadline); // 0 means the peer closed
    Task<> write_all(std::span<const std::byte> data, Deadline deadline = no_deadline);
    Task<> write_all(std::string text, Deadline deadline = no_deadline);
    int fd() const noexcept { return tcp_.fd(); }
    void offer_http2() noexcept;              // server side, before the handshake: accept "h2" by ALPN
    void offer_protocols() noexcept; // a client's ALPN: h2, then http/1.1
    bool negotiated_http2() const noexcept;   // after the handshake
    std::string client_name() const;          // server side, after the handshake: CN of the verified client certificate, else empty
    void shutdown_send() noexcept;            // close_notify and no more writing; reading still works
    void hold(bool more) noexcept { hold_ = more; } // as TcpStream::hold
    void park() noexcept { tcp_.park(); }                          // as TcpStream::park
    void resume(EventLoop &loop) noexcept { tcp_.resume(loop); }
    void close() noexcept; // sends close_notify once if the connection is healthy, then closes the socket
    // After the handshake: whether the kernel encrypts what is sent, which send_file needs.
    bool sends_files() const noexcept;
    // Client side, before the handshake: takes up the session of an earlier connection with the same key, which makes the handshake
    // cheaper, and keeps the new one. The key has to name the server and everything its certificate is checked against.
    void reuse_session(std::string key);
    bool resumed() const noexcept; // after the handshake: whether it took up an earlier session
    Task<bool> send_file(int file, std::size_t count, Deadline deadline = no_deadline); // the next count bytes; false when the file ends first

private:
    Task<bool> next(int result, const char *what, Deadline deadline); // waits for the socket and returns true to retry, false on a clean close
    TcpStream tcp_;
    detail::TlsSocket socket_{};
    ssl_st *ssl_;
    bool established_ = false, broken_ = false, hold_ = false, require_ocsp_ = false;
    void check_ocsp(); // client side
    bool kernel_ = false; // OpenSSL's own socket BIO, which kTLS needs
    std::string session_key_; // see reuse_session
    void shut() noexcept; // SSL_shutdown
};

namespace http {
// Like serve, but every connection is TLS; Timeouts::handshake limits the handshake and the context must outlive the loop.
Task<> serve_tls(EventLoop &loop, TcpListener &listener, TlsContext &context, Handler handler, Timeouts timeouts = {}, Limits limits = {}, Monitor monitor = {});
namespace detail {
void enable_https(); // lets http::get and friends open https:// URLs
inline const bool https_enabled = (enable_https(), true); // including this header is what turns it on
} // namespace detail
} // namespace http

} // namespace ieum::itda
