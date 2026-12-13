#include "ieum/itda/http.hpp"
#include "lru_internal.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cmath>
#include <mutex>
#include <netinet/in.h>

namespace ieum::itda::http {

namespace {
// The peer's address; of an IPv6 address the first 64 bits, since one client usually has that whole network.
std::string client_key(const Request &request) {
    const std::string &address = request.remote_address;
    in6_addr v6{};
    if (address.find(':') == std::string::npos || ::inet_pton(AF_INET6, address.c_str(), &v6) != 1) return address;
    std::fill(v6.s6_addr + 8, v6.s6_addr + 16, std::uint8_t{0});
    char text[INET6_ADDRSTRLEN] = "";
    ::inet_ntop(AF_INET6, &v6, text, sizeof text);
    return std::string(text) + "/64";
}

struct Bucket {
    double tokens;
    Clock::time_point seen;
};

// Shared by all threads; in parts, so that they seldom wait for one another.
struct Buckets {
    static constexpr std::size_t parts = 16;
    struct Part {
        std::mutex mutex;
        itda::detail::Lru<Bucket> clients;
        explicit Part(std::size_t most) : clients(most) {}
    };
    std::array<std::unique_ptr<Part>, parts> part;
    double burst, per_second;

    Buckets(std::size_t most, double burst, double per_second) : burst(burst), per_second(per_second) {
        for (auto &p : part) p = std::make_unique<Part>((most + parts - 1) / parts);
    }

    // Takes a token of this client; else the seconds until there is one.
    double take(const std::string &key) {
        Part &p = *part[std::hash<std::string>{}(key) % parts];
        const std::lock_guard lock(p.mutex);
        const auto now = Clock::now();
        Bucket *bucket = p.clients.find(key);
        if (!bucket) bucket = &p.clients.add(key, {burst, now});
        bucket->tokens = std::min(burst, bucket->tokens + std::chrono::duration<double>(now - bucket->seen).count() * per_second);
        bucket->seen = now;
        if (bucket->tokens < 1) return (1 - bucket->tokens) / per_second;
        bucket->tokens -= 1;
        return 0;
    }
};
} // namespace

Gate rate_limit(RateLimit options) {
    if (options.requests == 0 || options.per.count() <= 0 || options.max_keys == 0)
        throw std::invalid_argument("itda: rate_limit: requests, per and max_keys have to be above zero");
    const double burst = static_cast<double>(options.burst ? options.burst : options.requests);
    const double per_second = static_cast<double>(options.requests) / std::chrono::duration<double>(options.per).count();
    const auto buckets = std::make_shared<Buckets>(options.max_keys, burst, per_second);
    return [buckets, key = std::move(options.key)](const Request &request) -> std::optional<Response> {
        const std::string who = key ? key(request) : client_key(request);
        if (who.empty()) return std::nullopt; // not limited
        const double wait = buckets->take(who);
        if (wait <= 0) return std::nullopt;
        Response response = Response::json(Json{{"error", "too many requests"}}, 429);
        response.headers.push_back({"Retry-After", std::to_string(static_cast<long long>(std::ceil(wait)))});
        return response;
    };
}

} // namespace ieum::itda::http
