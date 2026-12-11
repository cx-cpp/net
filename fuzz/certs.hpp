#pragma once
// Throwaway self-signed certificates for the TLS targets, written once per process. Their CNs are the awkward ones.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <string>
#include <unistd.h>

struct Certs {
    struct Kind {
        const char *file;
        std::string cn;       // empty: the subject has no CN
        std::string expected; // what client_name() must say
    };
    const Kind kinds[5] = {{"server", "localhost", "localhost"},
                           {"nul", std::string("admin\0evil", 10), ""},
                           {"nameless", "", ""},
                           {"utf8", "\xed\x95\x9c\xea\xb8\x80 \r\n name", "\xed\x95\x9c\xea\xb8\x80 \r\n name"},
                           {"long", std::string(64, 'n'), std::string(64, 'n')}};
    std::filesystem::path dir = std::filesystem::temp_directory_path() / ("itda-fuzz-certs-" + std::to_string(::getpid()));
    std::string cert(const std::string &name) const { return (dir / (name + "-cert.pem")).string(); }
    std::string key(const std::string &name) const { return (dir / (name + "-key.pem")).string(); }
    std::string all() const { return (dir / "all.pem").string(); } // every certificate, as one CA file

    Certs() {
        std::filesystem::create_directories(dir);
        FILE *bundle = std::fopen(all().c_str(), "w");
        for (const auto &kind : kinds) make(kind, bundle);
        std::fclose(bundle);
    }
    ~Certs() { std::filesystem::remove_all(dir); }

private:
    void make(const Kind &kind, FILE *bundle) {
        EVP_PKEY *pkey = EVP_EC_gen("P-256");
        X509 *x = X509_new();
        X509_set_version(x, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(x), 1 + (&kind - kinds));
        X509_gmtime_adj(X509_getm_notBefore(x), -60);
        X509_gmtime_adj(X509_getm_notAfter(x), 24 * 3600);
        X509_set_pubkey(x, pkey);
        X509_NAME *name = X509_get_subject_name(x);
        X509_NAME_add_entry_by_txt(name, "O", MBSTRING_UTF8, reinterpret_cast<const unsigned char *>(kind.file), -1, -1, 0);
        if (!kind.cn.empty()) X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_UTF8, reinterpret_cast<const unsigned char *>(kind.cn.data()), static_cast<int>(kind.cn.size()), -1, 0);
        X509_set_issuer_name(x, name);
        if (!X509_sign(x, pkey, EVP_sha256())) std::abort();
        FILE *c = std::fopen(cert(kind.file).c_str(), "w"), *k = std::fopen(key(kind.file).c_str(), "w");
        if (!c || !k || !PEM_write_X509(c, x) || !PEM_write_X509(bundle, x) || !PEM_write_PrivateKey(k, pkey, nullptr, nullptr, 0, nullptr, nullptr)) std::abort();
        std::fclose(c);
        std::fclose(k);
        X509_free(x);
        EVP_PKEY_free(pkey);
    }
};
