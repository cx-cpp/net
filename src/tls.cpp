#include "ieum/itda/tls.hpp"
#include "accept_internal.hpp"
#include "client_internal.hpp"
#include "http1_internal.hpp"
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <cerrno>
#include <cstdint>
#include <new>
#include <optional>
#include <openssl/ocsp.h>
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <stdexcept>
#include <arpa/inet.h>
#include <openssl/x509v3.h>
#include <strings.h>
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
detail::TlsSocket &socket_of(BIO *b) noexcept { return *static_cast<detail::TlsSocket *>(BIO_get_data(b)); }
int bio_create(BIO *b) { BIO_set_init(b, 1); return 1; }
int bio_read(BIO *b, char *data, int length) {
    BIO_clear_retry_flags(b);
    if (length <= 0) return 0;
    const ssize_t n = ::recv(socket_of(b).fd, data, static_cast<std::size_t>(length), 0);
    if (n >= 0) return static_cast<int>(n);
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) BIO_set_retry_read(b);
    return -1;
}
int bio_write(BIO *b, const char *data, int length) {
    BIO_clear_retry_flags(b);
    if (length <= 0) return 0;
    const ssize_t n = ::send(socket_of(b).fd, data, static_cast<std::size_t>(length), MSG_NOSIGNAL | (socket_of(b).more ? MSG_MORE : 0));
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

// Sessions of earlier client connections, for reuse_session(); shared by all contexts, so the key says which settings it needs.
struct Sessions {
    static constexpr std::size_t most = 256;
    std::mutex mutex;
    std::unordered_map<std::string, SSL_SESSION *> kept;
    ~Sessions() { for (const auto &[key, session] : kept) SSL_SESSION_free(session); }
};
Sessions &sessions() { static Sessions all; return all; }
int session_key_index() { static const int index = SSL_get_ex_new_index(0, nullptr, nullptr, nullptr, nullptr); return index; }

// OpenSSL hands over each new session; with TLS 1.3 that is some time after the handshake.
int keep_session(SSL *ssl, SSL_SESSION *session) noexcept {
    const auto *key = static_cast<const std::string *>(SSL_get_ex_data(ssl, session_key_index()));
    if (!key) return 0;
    // A resumed handshake carries no OCSP response, so a server that staples gets a full one each time: a revocation shows.
    const unsigned char *staple = nullptr;
    if (SSL_get_tlsext_status_ocsp_resp(ssl, &staple) > 0) return 0;
    try {
        Sessions &all = sessions();
        const std::lock_guard lock(all.mutex);
        if (all.kept.size() >= Sessions::most && !all.kept.contains(*key)) { // room is made at random
            SSL_SESSION_free(all.kept.begin()->second);
            all.kept.erase(all.kept.begin());
        }
        auto &slot = all.kept[*key];
        SSL_SESSION_free(slot);
        slot = session;
        return 1; // it is ours now
    } catch (const std::exception &) { return 0; }
}

} // namespace

namespace detail {
// An OCSP response read from a file, again when the file changes.
struct OcspStaple {
    std::string path, response;
    std::mutex mutex;
    struct timespec modified{};
    off_t size = -1;
    Clock::time_point looked{};

    // Takes the file if it holds an OCSP response; otherwise what was there stays.
    bool load() {
        struct stat info{};
        if (::stat(path.c_str(), &info) != 0) return false;
        if (info.st_size == size && info.st_mtim.tv_sec == modified.tv_sec && info.st_mtim.tv_nsec == modified.tv_nsec) return true;
        std::ifstream file(path, std::ios::binary);
        std::string bytes(std::istreambuf_iterator<char>(file), {});
        const auto *at = reinterpret_cast<const unsigned char *>(bytes.data());
        OCSP_RESPONSE *parsed = d2i_OCSP_RESPONSE(nullptr, &at, static_cast<long>(bytes.size()));
        ERR_clear_error();
        if (!parsed) return false;
        OCSP_RESPONSE_free(parsed);
        response = std::move(bytes), modified = info.st_mtim, size = info.st_size;
        return true;
    }
};
} // namespace detail

namespace {

// Puts the response into the handshake of a client that asked for one.
int send_staple(SSL *ssl, void *argument) noexcept {
    try {
        auto &staple = *static_cast<detail::OcspStaple *>(argument);
        const std::lock_guard lock(staple.mutex);
        if (const auto now = Clock::now(); now - staple.looked >= std::chrono::seconds(1)) staple.looked = now, staple.load();
        void *copy = OPENSSL_memdup(staple.response.data(), staple.response.size());
        if (!copy) return SSL_TLSEXT_ERR_NOACK;
        SSL_set_tlsext_status_ocsp_resp(ssl, static_cast<unsigned char *>(copy), static_cast<long>(staple.response.size())); // takes the copy
        return SSL_TLSEXT_ERR_OK;
    } catch (const std::exception &) { return SSL_TLSEXT_ERR_NOACK; }
}

enum class Ocsp { good, revoked, unknown }; // unknown: nothing that can be relied on

// What the stapled response says about the server's certificate, checked against the chain that was just verified.
Ocsp stapled_status(SSL *ssl) {
    const unsigned char *data = nullptr;
    const long length = SSL_get_tlsext_status_ocsp_resp(ssl, &data);
    STACK_OF(X509) *chain = SSL_get0_verified_chain(ssl);
    if (length <= 0 || !chain || sk_X509_num(chain) < 1) return Ocsp::unknown;
    X509 *certificate = sk_X509_value(chain, 0), *issuer = sk_X509_value(chain, sk_X509_num(chain) > 1 ? 1 : 0);
    const std::unique_ptr<OCSP_RESPONSE, decltype(&OCSP_RESPONSE_free)> response(d2i_OCSP_RESPONSE(nullptr, &data, length), &OCSP_RESPONSE_free);
    if (!response || OCSP_response_status(response.get()) != OCSP_RESPONSE_STATUS_SUCCESSFUL) return Ocsp::unknown;
    const std::unique_ptr<OCSP_BASICRESP, decltype(&OCSP_BASICRESP_free)> basic(OCSP_response_get1_basic(response.get()), &OCSP_BASICRESP_free);
    // The signer has to be the issuer, or a responder the issuer has authorized.
    if (!basic || OCSP_basic_verify(basic.get(), chain, SSL_CTX_get_cert_store(SSL_get_SSL_CTX(ssl)), 0) <= 0) return Ocsp::unknown;
    for (int i = 0; i < OCSP_resp_count(basic.get()); ++i) {
        OCSP_SINGLERESP *single = OCSP_resp_get0(basic.get(), i);
        auto *id = const_cast<OCSP_CERTID *>(OCSP_SINGLERESP_get0_id(single));
        ASN1_OBJECT *hash = nullptr;
        OCSP_id_get0_info(nullptr, &hash, nullptr, nullptr, id);
        const EVP_MD *digest = EVP_get_digestbyobj(hash);
        const std::unique_ptr<OCSP_CERTID, decltype(&OCSP_CERTID_free)> ours(digest ? OCSP_cert_to_id(digest, certificate, issuer) : nullptr, &OCSP_CERTID_free);
        if (!ours || OCSP_id_cmp(ours.get(), id) != 0) continue;
        int reason = 0;
        ASN1_GENERALIZEDTIME *revoked = nullptr, *updated = nullptr, *next_update = nullptr;
        const int status = OCSP_single_get0_status(single, &reason, &revoked, &updated, &next_update);
        if (status == V_OCSP_CERTSTATUS_REVOKED) return Ocsp::revoked; // that does not expire
        constexpr long skew = 300; // seconds two clocks may differ
        return status == V_OCSP_CERTSTATUS_GOOD && OCSP_check_validity(updated, next_update, skew, -1) == 1 ? Ocsp::good : Ocsp::unknown;
    }
    return Ocsp::unknown;
}

// The settings that servers and clients share.
SSL_CTX *new_context(const SSL_METHOD *method) {
    SSL_CTX *ctx = SSL_CTX_new(method);
    if (!ctx) fail_with_queue("SSL_CTX_new");
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION | SSL_OP_IGNORE_UNEXPECTED_EOF); // a peer that just closes the socket reads as a plain EOF
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_RELEASE_BUFFERS);
    return ctx;
}

void use_certificate(SSL_CTX *ctx, const std::string &certificate_chain_pem, const std::string &private_key_pem) {
    if (SSL_CTX_use_certificate_chain_file(ctx, certificate_chain_pem.c_str()) != 1 || SSL_CTX_use_PrivateKey_file(ctx, private_key_pem.c_str(), SSL_FILETYPE_PEM) != 1 || SSL_CTX_check_private_key(ctx) != 1) {
        SSL_CTX_free(ctx);
        fail_with_queue("loading the certificate and key");
    }
}

// SNI moves a connection to another context, which then verifies the client, so every server context gets this.
bool verify_clients(SSL_CTX *ctx, const std::string &ca_file, bool required) {
    static constexpr unsigned char session[] = "itda"; // without it OpenSSL fails a resumed handshake that verifies the client
    STACK_OF(X509_NAME) *names = SSL_load_client_CA_file(ca_file.c_str());
    if (!names || SSL_CTX_load_verify_locations(ctx, ca_file.c_str(), nullptr) != 1 || SSL_CTX_set_session_id_context(ctx, session, sizeof session - 1) != 1) {
        sk_X509_NAME_pop_free(names, X509_NAME_free);
        return false;
    }
    SSL_CTX_set_client_CA_list(ctx, names); // takes ownership
    SSL_CTX_set_verify(ctx, required ? SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT : SSL_VERIFY_PEER, nullptr);
    return true;
}

// Adds every CRL of the file to the store that the context verifies with, and turns the check on.
bool revoke_with(SSL_CTX *ctx, const std::string &crl_file) {
    BIO *file = BIO_new_file(crl_file.c_str(), "r");
    if (!file) return false;
    X509_STORE *store = SSL_CTX_get_cert_store(ctx);
    int added = 0;
    while (X509_CRL *crl = PEM_read_bio_X509_CRL(file, nullptr, nullptr, nullptr)) {
        const bool stored = X509_STORE_add_crl(store, crl) == 1;
        X509_CRL_free(crl);
        if (!stored) break;
        ++added;
    }
    BIO_free(file);
    if (added) ERR_clear_error(); // reading past the last one leaves an error behind
    return added && X509_STORE_set_flags(store, X509_V_FLAG_CRL_CHECK) == 1;
}

SSL_CTX *new_server_context(const std::string &certificate_chain_pem, const std::string &private_key_pem) {
    SSL_CTX *ctx = new_context(TLS_server_method());
    use_certificate(ctx, certificate_chain_pem, private_key_pem);
    SSL_CTX_set_alpn_select_cb(ctx, select_protocol, nullptr); // every context needs it: SNI switches the connection to another one
    return ctx;
}

} // namespace

TlsContext::TlsContext(const std::string &certificate_chain_pem, const std::string &private_key_pem)
    : ctx_(new_server_context(certificate_chain_pem, private_key_pem)), files_{certificate_chain_pem, private_key_pem, {}} {
    SSL_CTX_set_tlsext_servername_callback(ctx_, &TlsContext::select_certificate);
    SSL_CTX_set_tlsext_servername_arg(ctx_, this);
}

SSL_CTX *TlsContext::make_server(const Files &files) {
    SSL_CTX *ctx = new_server_context(files.certificate, files.private_key);
    try {
        if (!client_ca_.empty() && !verify_clients(ctx, client_ca_, client_required_)) fail_with_queue("loading the client CA certificates");
        for (const auto &list : revocation_lists_)
            if (!revoke_with(ctx, list)) fail_with_queue("loading the revocation list");
        if (!files.ocsp_response.empty()) staple(ctx, files.ocsp_response);
    } catch (...) { SSL_CTX_free(ctx); throw; }
    return ctx;
}

void TlsContext::reload() {
    if (client_side_) throw std::runtime_error("itda: reload is for server contexts");
    const std::lock_guard lock(mutex_); // handshakes that are starting wait for the few files to be read
    std::vector<SSL_CTX *> fresh;
    fresh.reserve(names_.size() + 1);
    try {
        fresh.push_back(make_server(files_));
        for (const auto &entry : names_) fresh.push_back(make_server(entry.files));
    } catch (...) {
        for (SSL_CTX *ctx : fresh) SSL_CTX_free(ctx);
        throw;
    }
    SSL_CTX_set_tlsext_servername_callback(fresh[0], &TlsContext::select_certificate);
    SSL_CTX_set_tlsext_servername_arg(fresh[0], this);
    // Connections that use an old one hold it until they end.
    SSL_CTX_free(std::exchange(ctx_, fresh[0]));
    for (std::size_t i = 0; i < names_.size(); ++i) SSL_CTX_free(std::exchange(names_[i].ctx, fresh[i + 1]));
}

SSL *TlsContext::new_connection() {
    const std::lock_guard lock(mutex_);
    return SSL_new(ctx_);
}

TlsContext::TlsContext(ClientTag, const std::string &ca_file, const std::string &certificate_chain_pem, const std::string &private_key_pem) : ctx_(new_context(TLS_client_method())), client_side_(true) {
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER, nullptr);
    SSL_CTX_set_session_cache_mode(ctx_, SSL_SESS_CACHE_CLIENT | SSL_SESS_CACHE_NO_INTERNAL_STORE);
    SSL_CTX_sess_set_new_cb(ctx_, keep_session);
    if ((ca_file.empty() ? SSL_CTX_set_default_verify_paths(ctx_) : SSL_CTX_load_verify_locations(ctx_, ca_file.c_str(), nullptr)) != 1) {
        SSL_CTX_free(ctx_);
        fail_with_queue("loading the trusted certificates");
    }
    if (!certificate_chain_pem.empty() || !private_key_pem.empty()) use_certificate(ctx_, certificate_chain_pem, private_key_pem);
}

void TlsContext::verify_with(const std::string &ca_file, bool required) {
    if (client_side_) throw std::runtime_error("itda: client certificates are asked for by server contexts");
    if (!verify_clients(ctx_, ca_file, required)) fail_with_queue("loading the client CA certificates");
    for (const auto &entry : names_)
        if (!verify_clients(entry.ctx, ca_file, required)) fail_with_queue("loading the client CA certificates");
    client_ca_ = ca_file;
    client_required_ = required;
}

void TlsContext::require_client_certificate(const std::string &ca_file) { verify_with(ca_file, true); }
void TlsContext::request_client_certificate(const std::string &ca_file) { verify_with(ca_file, false); }

void TlsContext::add_revocation_list(const std::string &crl_file) {
    revocation_lists_.reserve(revocation_lists_.size() + 1);
    std::string stored = crl_file;
    if (!revoke_with(ctx_, crl_file)) fail_with_queue("loading the revocation list");
    for (const auto &entry : names_)
        if (!revoke_with(entry.ctx, crl_file)) fail_with_queue("loading the revocation list");
    revocation_lists_.push_back(std::move(stored));
}

void TlsContext::staple(ssl_ctx_st *ctx, const std::string &response_file) {
    detail::OcspStaple *entry = nullptr;
    for (const auto &kept : staples_) // one per file: reload() would otherwise add one each time
        if (kept->path == response_file) entry = kept.get();
    if (!entry) {
        auto added = std::make_unique<detail::OcspStaple>();
        added->path = response_file;
        added->looked = Clock::now();
        if (!added->load()) throw std::runtime_error("itda: " + response_file + " is not a readable OCSP response");
        entry = added.get();
        staples_.push_back(std::move(added));
    } else {
        const std::lock_guard lock(entry->mutex);
        if (!entry->load()) throw std::runtime_error("itda: " + response_file + " is not a readable OCSP response");
    }
    SSL_CTX_set_tlsext_status_cb(ctx, send_staple);
    SSL_CTX_set_tlsext_status_arg(ctx, entry);
}

void TlsContext::staple_ocsp(const std::string &response_file) {
    if (client_side_) throw std::runtime_error("itda: staple_ocsp is for server contexts");
    staple(ctx_, response_file);
    files_.ocsp_response = response_file;
}

TlsContext::~TlsContext() {
    for (const auto &entry : names_) SSL_CTX_free(entry.ctx);
    SSL_CTX_free(ctx_);
}

void TlsContext::add_certificate(const std::string &name, const std::string &certificate_chain_pem, const std::string &private_key_pem, const std::string &ocsp_response) {
    if (client_side_) throw std::runtime_error("itda: add_certificate is for server contexts");
    if (name.empty()) throw std::runtime_error("itda: add_certificate needs a server name");
    names_.reserve(names_.size() + 1); // so that nothing throws while the new context is unowned
    Name added{name, {certificate_chain_pem, private_key_pem, ocsp_response}, nullptr};
    added.ctx = make_server(added.files);
    for (auto &existing : names_)
        if (::strcasecmp(existing.name.c_str(), added.name.c_str()) == 0) { // the same name again replaces it
            SSL_CTX_free(existing.ctx);
            existing = std::move(added);
            return;
        }
    names_.push_back(std::move(added));
}

// An exact name wins over a wildcard, and "*." stands for exactly one label. It does not allocate, as OpenSSL calls it.
int TlsContext::select_certificate(ssl_st *ssl, int *, void *self) noexcept {
    const char *wanted = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    if (!wanted) return SSL_TLSEXT_ERR_NOACK;
    auto &context = *static_cast<TlsContext *>(self);
    const std::lock_guard lock(context.mutex_);
    const auto &names = context.names_;
    const char *dot = std::strchr(wanted, '.');
    for (const bool wildcard : {false, true}) {
        if (wildcard && (!dot || dot == wanted)) break;
        for (const auto &[name, files, ctx] : names) {
            const bool match = wildcard ? name.starts_with("*.") && ::strcasecmp(name.c_str() + 1, dot) == 0 : ::strcasecmp(name.c_str(), wanted) == 0;
            if (match) { SSL_set_SSL_CTX(ssl, ctx); return SSL_TLSEXT_ERR_OK; }
        }
    }
    return SSL_TLSEXT_ERR_NOACK;
}

TlsStream::TlsStream(TcpStream tcp, TlsContext &context) : tcp_(std::move(tcp)), ssl_(context.new_connection()) {
    kernel_ = context.ktls_;
    BIO *bio = !ssl_ ? nullptr : kernel_ ? BIO_new_socket(tcp_.fd(), BIO_NOCLOSE) : BIO_new(bio_method());
    if (!bio) { SSL_free(ssl_); throw std::bad_alloc(); }
    socket_ = {tcp_.fd(), false};
    if (!kernel_) BIO_set_data(bio, &socket_);
#ifdef SSL_OP_ENABLE_KTLS
    if (kernel_) SSL_set_options(ssl_, SSL_OP_ENABLE_KTLS);
#endif
    SSL_set_bio(ssl_, bio, bio); // one BIO for both directions, owned by the SSL
    SSL_set_accept_state(ssl_);
}

TlsStream::TlsStream(TcpStream tcp, TlsContext &context, const std::string &server_name) : TlsStream(std::move(tcp), context) {
    SSL_set_connect_state(ssl_);
    require_ocsp_ = context.require_ocsp_;
    SSL_set_tlsext_status_type(ssl_, TLSEXT_STATUSTYPE_ocsp); // ask for a stapled response
    unsigned char address[16];
    const bool numeric = ::inet_pton(AF_INET, server_name.c_str(), address) == 1 || ::inet_pton(AF_INET6, server_name.c_str(), address) == 1;
    if (numeric) { if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl_), server_name.c_str()) != 1) fail_with_queue("setting the expected address"); } // an address is no SNI name
    else if (SSL_set_tlsext_host_name(ssl_, server_name.c_str()) != 1 || SSL_set1_host(ssl_, server_name.c_str()) != 1) fail_with_queue("setting the expected host name");
}

void TlsStream::reuse_session(std::string key) {
    session_key_ = std::move(key);
    SSL_set_ex_data(ssl_, session_key_index(), &session_key_);
    Sessions &all = sessions();
    const std::lock_guard lock(all.mutex);
    if (const auto it = all.kept.find(session_key_); it != all.kept.end()) SSL_set_session(ssl_, it->second); // takes a reference
}

bool TlsStream::resumed() const noexcept { return SSL_session_reused(ssl_) == 1; }

bool TlsContext::enable_ktls() noexcept {
#if defined(SSL_OP_ENABLE_KTLS) && !defined(OPENSSL_NO_KTLS)
    return ktls_ = true;
#else
    return false;
#endif
}

// OpenSSL's socket BIO writes without MSG_NOSIGNAL, so SIGPIPE is held back around the calls that may write.
void TlsStream::shut() noexcept {
    std::optional<http::detail::QuietPipe> quiet;
    if (kernel_) quiet.emplace();
    ERR_clear_error();
    SSL_shutdown(ssl_);
}

bool TlsStream::sends_files() const noexcept { return kernel_ && BIO_get_ktls_send(SSL_get_wbio(ssl_)); }

Task<bool> TlsStream::send_file(int file, std::size_t count, Deadline deadline) {
    off_t at = ::lseek(file, 0, SEEK_CUR);
    while (count) {
        co_await tcp_.turn();
        ERR_clear_error();
        ossl_ssize_t n;
        { const http::detail::QuietPipe quiet; n = SSL_sendfile(ssl_, file, at, count, 0); }
        if (n > 0) at += n, count -= static_cast<std::size_t>(n);
        else if (n == 0) break;
        else if (!co_await next(static_cast<int>(n), "tls sendfile", deadline)) throw_errc(std::errc::broken_pipe, "tls sendfile");
    }
    ::lseek(file, at, SEEK_SET);
    co_return count == 0;
}

void TlsStream::close() noexcept {
    if (established_ && !broken_) shut(); // one best-effort attempt, the socket is still open here
    established_ = false;
    std::optional<http::detail::QuietPipe> quiet; // closing a kTLS socket sends what the kernel still holds
    if (kernel_) quiet.emplace();
    tcp_.close();
}

TlsStream::~TlsStream() {
    close();
    SSL_free(ssl_);
    ERR_clear_error();
}

void TlsStream::offer_protocols() noexcept {
    static constexpr unsigned char offered[] = "\2h2\x08http/1.1";
    SSL_set_alpn_protos(ssl_, offered, sizeof offered - 1);
}

void TlsStream::offer_http2() noexcept { SSL_set_ex_data(ssl_, http2_index(), this); }

bool TlsStream::negotiated_http2() const noexcept {
    const unsigned char *name = nullptr;
    unsigned int length = 0;
    SSL_get0_alpn_selected(ssl_, &name, &length);
    return length == 2 && std::memcmp(name, "h2", 2) == 0;
}

std::string TlsStream::client_name() const {
    if (!SSL_is_server(ssl_) || SSL_get_verify_result(ssl_) != X509_V_OK) return {};
    X509 *certificate = SSL_get0_peer_certificate(ssl_); // null unless one was asked for
    if (!certificate) return {};
    X509_NAME *subject = X509_get_subject_name(certificate);
    const int at = X509_NAME_get_index_by_NID(subject, NID_commonName, -1);
    if (at < 0) return {};
    unsigned char *text = nullptr;
    const int length = ASN1_STRING_to_UTF8(&text, X509_NAME_ENTRY_get_data(X509_NAME_get_entry(subject, at)));
    if (length < 0) return {};
    std::string name(reinterpret_cast<const char *>(text), static_cast<std::size_t>(length));
    OPENSSL_free(text);
    if (name.find('\0') != std::string::npos) return {}; // "admin\0..." must not read as "admin"
    return name;
}

void TlsStream::shutdown_send() noexcept {
    if (established_ && !broken_) shut();
    established_ = false;
    std::optional<http::detail::QuietPipe> quiet;
    if (kernel_) quiet.emplace();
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
        if (verify != X509_V_OK && !SSL_is_server(ssl_)) throw std::runtime_error(std::string("itda: tls certificate verification failed: ") + X509_verify_cert_error_string(verify));
        throw_errc(std::errc::protocol_error, what);
    }
    }
}

Task<> TlsStream::handshake(Deadline deadline) {
    while (true) {
        ERR_clear_error();
        int result;
        {
            std::optional<http::detail::QuietPipe> quiet;
            if (kernel_) quiet.emplace();
            result = SSL_is_server(ssl_) ? SSL_accept(ssl_) : SSL_connect(ssl_);
        }
        if (result == 1) {
            established_ = true;
            if (!SSL_is_server(ssl_)) check_ocsp();
            co_return;
        }
        if (!co_await next(result, "tls handshake", deadline)) throw_errc(std::errc::connection_reset, "tls handshake");
    }
}

void TlsStream::check_ocsp() {
    const Ocsp status = stapled_status(ssl_);
    ERR_clear_error();
    if (status == Ocsp::good || (status == Ocsp::unknown && !require_ocsp_)) return;
    broken_ = true;
    throw std::runtime_error(status == Ocsp::revoked ? "itda: tls certificate verification failed: revoked (OCSP)" : "itda: tls certificate verification failed: no current OCSP response");
}

Task<std::size_t> TlsStream::read_some(std::span<std::byte> buffer, Deadline deadline) {
    while (true) {
        ERR_clear_error();
        std::size_t n = 0;
        co_await tcp_.turn();
        int result;
        {
            std::optional<http::detail::QuietPipe> quiet; // reading may answer with an alert or a key update
            if (kernel_) quiet.emplace();
            result = SSL_read_ex(ssl_, buffer.data(), buffer.size(), &n);
        }
        if (result == 1) co_return n;
        if (!co_await next(result, "tls read", deadline)) co_return 0;
    }
}

Task<> TlsStream::write_all(std::string text, Deadline deadline) { co_await write_all(std::as_bytes(std::span(text)), deadline); }

Task<> TlsStream::write_all(std::span<const std::byte> data, Deadline deadline) {
    while (!data.empty()) {
        ERR_clear_error();
        std::size_t n = 0;
        co_await tcp_.turn();
        socket_.more = hold_ || data.size() > SSL3_RT_MAX_PLAIN_LENGTH; // one record per call
        int result;
        {
            std::optional<http::detail::QuietPipe> quiet;
            if (kernel_) quiet.emplace();
            result = SSL_write_ex(ssl_, data.data(), data.size(), &n);
        }
        if (result == 1) data = data.subspan(n);
        else if (!co_await next(result, "tls write", deadline)) throw_errc(std::errc::broken_pipe, "tls write");
    }
    socket_.more = false; // close_notify and handshake messages go out at once
}

namespace http {

namespace {
// Timeouts, resets and TLS failures just end the connection without logging.
Task<> tls_session(TcpStream tcp, std::shared_ptr<detail::Shared> shared, TlsContext *context) {
    detail::Live live(*shared, tcp.fd());
    try {
        TlsStream stream(std::move(tcp), *context);
        if (shared->limits.http2) stream.offer_http2();
        co_await stream.handshake(Clock::now() + shared->timeouts.handshake);
        if (stream.negotiated_http2()) co_await detail::h2_session(stream, shared->handler, shared->timeouts, shared->limits, {}, live);
        else co_await detail::exchange(stream, shared->handler, shared->timeouts, shared->limits, live);
    } catch (const std::system_error &) {}
}
} // namespace

namespace {
struct TlsConnection : detail::Connection {
    std::shared_ptr<TlsContext> context; // before stream: it has to outlive it
    TlsStream stream;
    TlsConnection(TcpStream tcp, std::shared_ptr<TlsContext> settings, const std::string &host) : context(std::move(settings)), stream(std::move(tcp), *context, host) {}
    Task<std::size_t> read_some(std::span<std::byte> buffer, Deadline deadline) override { return stream.read_some(buffer, deadline); }
    Task<> write_all(std::span<const std::byte> data, Deadline deadline) override { return stream.write_all(data, deadline); }
    void shutdown_send() noexcept override { stream.shutdown_send(); }
    int fd() const noexcept override { return stream.fd(); }
    void park() noexcept override { stream.park(); }
    void resume(EventLoop &loop) noexcept override { stream.resume(loop); }
    bool negotiated_http2() const noexcept override { return stream.negotiated_http2(); }
};

Task<std::unique_ptr<detail::Connection>> https_open(std::string host, std::uint16_t port, ClientOptions options, Deadline deadline) {
    TcpStream tcp = co_await connect(options.unix_socket.empty() ? host : "unix:" + options.unix_socket, port, deadline);
    static const auto shared = std::make_shared<TlsContext>(TlsContext::client); // the system trust store, built on first use
    auto context = shared;
    if (!options.ca_file.empty() || !options.certificate.empty() || !options.private_key.empty() || !options.crl_file.empty() || options.require_ocsp) {
        context = std::make_shared<TlsContext>(TlsContext::client, options.ca_file, options.certificate, options.private_key);
        if (!options.crl_file.empty()) context->add_revocation_list(options.crl_file);
        if (options.require_ocsp) context->require_ocsp_staple();
    }
    auto connection = std::make_unique<TlsConnection>(std::move(tcp), std::move(context), host);
    // A session is reused only where the same files, unchanged, would check the same server. With require_ocsp every
    // handshake has to bring a fresh response, so there is nothing to reuse.
    if (!options.require_ocsp) {
        std::string key = host + '\0' + std::to_string(port) + '\0' + options.unix_socket;
        for (const std::string &file : {options.ca_file, options.certificate, options.private_key, options.crl_file}) {
            struct stat info{};
            key += '\0' + file;
            if (!file.empty() && ::stat(file.c_str(), &info) == 0) key += '\0' + std::to_string(info.st_mtim.tv_sec) + '.' + std::to_string(info.st_mtim.tv_nsec);
        }
        connection->stream.reuse_session(std::move(key));
    }
    if (options.http2) connection->stream.offer_protocols();
    co_await connection->stream.handshake(deadline);
    co_return connection;
}
} // namespace

namespace {
std::shared_ptr<void> make_context(const std::string &certificate, const std::string &private_key, bool ktls, const std::string &ocsp_response) {
    auto context = std::make_shared<TlsContext>(certificate, private_key);
    if (!ocsp_response.empty()) context->staple_ocsp(ocsp_response);
    if (ktls) context->enable_ktls(); // without support the server runs as usual
    return context;
}
void reload_context(void *context) { static_cast<TlsContext *>(context)->reload(); }
Task<> serve_context(EventLoop &loop, TcpListener &listener, void *context, Handler handler, Timeouts timeouts, Limits limits, Monitor monitor) {
    return serve_tls(loop, listener, *static_cast<TlsContext *>(context), std::move(handler), timeouts, limits, std::move(monitor));
}
} // namespace

void detail::enable_https() {
    detail::set_https_open(&https_open);
    detail::set_tls_server(&make_context, &serve_context, &reload_context);
}

Task<> serve_tls(EventLoop &loop, TcpListener &listener, TlsContext &context, Handler handler, Timeouts timeouts, Limits limits, Monitor monitor) {
    return detail::accept_loop(loop, listener, std::move(handler), timeouts, limits, std::move(monitor), false, [&context](TcpStream stream, std::shared_ptr<detail::Shared> shared) { return tls_session(std::move(stream), std::move(shared), &context); });
}

} // namespace http

} // namespace ieum::itda
