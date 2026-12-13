#include "ieum/itda/password.hpp"
#include "ieum/itda/http.hpp"
#include "worker_internal.hpp"
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <memory>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <stdexcept>
#include <vector>

namespace ieum::itda {

namespace {
constexpr std::size_t max_password = 1024, salt_size = 16, hash_size = 32, max_waiting = 64;
// N = 2^14, r = 8, p = 5: one of the settings OWASP lists, with little memory, which a busy server can afford.
struct Cost { unsigned ln = 14, r = 8, p = 5; };

std::string base64(const std::vector<unsigned char> &bytes) {
    std::string out((bytes.size() + 2) / 3 * 4 + 1, '\0'); // with the NUL that OpenSSL writes
    out.resize(static_cast<std::size_t>(EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()), bytes.data(), static_cast<int>(bytes.size()))));
    out.erase(out.find_last_not_of('=') + 1);
    return out;
}

bool from_base64(std::string_view text, std::vector<unsigned char> &out, std::size_t size) {
    if (text.size() != (size * 4 + 2) / 3) return false;
    std::string padded(text);
    padded.resize((text.size() + 3) / 4 * 4, '=');
    out.assign(padded.size() / 4 * 3, 0);
    if (EVP_DecodeBlock(out.data(), reinterpret_cast<const unsigned char *>(padded.data()), static_cast<int>(padded.size())) < 0) return false;
    out.resize(size);
    return true;
}

bool derive(const std::string &password, const std::vector<unsigned char> &salt, Cost cost, std::vector<unsigned char> &out) {
    const std::uint64_t n = std::uint64_t{1} << cost.ln, memory = 128 * cost.r * (n + cost.p + 2);
    out.assign(hash_size, 0);
    return EVP_PBE_scrypt(password.data(), password.size(), salt.data(), salt.size(), n, cost.r, cost.p, memory, out.data(), out.size()) == 1;
}

// "name=<number>" at the front of text, within 1 to most.
bool number(std::string_view &text, std::string_view name, unsigned &value, unsigned most) {
    if (!text.starts_with(name)) return false;
    text.remove_prefix(name.size());
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    text.remove_prefix(static_cast<std::size_t>(end - text.data()));
    return error == std::errc{} && value >= 1 && value <= most;
}

// The parts of a stored line. The limits keep a damaged or planted one from asking for gigabytes or minutes.
bool parse(std::string_view line, Cost &cost, std::vector<unsigned char> &salt, std::vector<unsigned char> &hash) {
    if (!number(line, "$scrypt$ln=", cost.ln, 17) || !number(line, ",r=", cost.r, 8) || !number(line, ",p=", cost.p, 8) || !line.starts_with('$')) return false;
    line.remove_prefix(1);
    const auto dollar = line.find('$');
    return dollar != std::string_view::npos && from_base64(line.substr(0, dollar), salt, salt_size) && from_base64(line.substr(dollar + 1), hash, hash_size);
}

std::atomic<std::size_t> waiting{0};

// Runs work on a password thread, unless too many are waiting already.
template <class R> Task<R> aside(std::function<R()> work) {
    if (waiting.fetch_add(1) >= max_waiting) {
        waiting.fetch_sub(1);
        throw http::Error(503, "too many password checks at once");
    }
    const auto result = std::make_shared<R>();
    co_await detail::run_aside([work = std::move(work), result] {
        try { *result = work(); }
        catch (const std::exception &) {} // out of memory: an empty result
        waiting.fetch_sub(1);
    }, no_deadline, detail::Lane::heavy);
    co_return std::move(*result);
}
} // namespace

Task<std::string> hash_password(std::string password) {
    if (password.size() > max_password) throw http::Error(400, "password too long");
    std::string line = co_await aside<std::string>([password = std::move(password)] {
        const Cost cost;
        std::vector<unsigned char> salt(salt_size), hash;
        if (RAND_bytes(salt.data(), static_cast<int>(salt.size())) != 1 || !derive(password, salt, cost, hash)) return std::string();
        return "$scrypt$ln=" + std::to_string(cost.ln) + ",r=" + std::to_string(cost.r) + ",p=" + std::to_string(cost.p) + "$" + base64(salt) + "$" + base64(hash);
    });
    if (line.empty()) throw std::runtime_error("itda: hashing the password failed");
    co_return line;
}

Task<bool> verify_password(std::string password, std::string stored) {
    if (password.size() > max_password) co_return false;
    co_return co_await aside<bool>([password = std::move(password), stored = std::move(stored)] {
        Cost cost;
        std::vector<unsigned char> salt, expected, hash;
        const bool readable = parse(stored, cost, salt, expected);
        if (!readable) cost = {}, salt.assign(salt_size, 0); // as much work as for a user that exists
        return derive(password, salt, cost, hash) && readable && CRYPTO_memcmp(hash.data(), expected.data(), hash.size()) == 0;
    });
}

} // namespace ieum::itda
