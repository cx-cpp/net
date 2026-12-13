#include "ieum/itda/http.hpp"
#include "lru_internal.hpp"
#include <cerrno>
#include <mutex>
#include <sys/random.h>
#include <system_error>

namespace ieum::itda::http {

namespace {
// 256 random bits as hex: not to be guessed.
std::string new_id() {
    unsigned char bytes[32];
    for (std::size_t got = 0; got < sizeof bytes;) {
        const auto n = ::getrandom(bytes + got, sizeof bytes - got, 0);
        if (n < 0 && errno != EINTR) throw std::system_error(errno, std::system_category(), "getrandom");
        if (n > 0) got += static_cast<std::size_t>(n);
    }
    std::string id;
    for (const unsigned char byte : bytes) {
        id += "0123456789abcdef"[byte >> 4];
        id += "0123456789abcdef"[byte & 15];
    }
    return id;
}

struct Session {
    Json data;
    Clock::time_point used, started;
};
} // namespace

struct Sessions::Store {
    SessionOptions options;
    std::mutex mutex;
    itda::detail::Lru<Session> sessions;
    explicit Store(SessionOptions o) : options(std::move(o)), sessions(options.max_sessions) {}

    // With the lock held: the live session of this id, which counts as used.
    Session *find(const std::string &id) {
        Session *session = id.empty() ? nullptr : sessions.find(id);
        if (!session) return nullptr;
        const auto now = Clock::now();
        if (now - session->used >= options.idle || now - session->started >= options.lifetime) {
            sessions.erase(id);
            return nullptr;
        }
        session->used = now;
        return session;
    }
    Cookie cookie(std::string value) const {
        return {.name = options.cookie, .value = std::move(value), .path = options.path, .domain = options.domain,
                .secure = options.secure, .same_site = options.same_site};
    }
};

Sessions::Sessions(SessionOptions options) {
    if (options.max_sessions == 0 || options.idle.count() <= 0 || options.lifetime.count() <= 0)
        throw std::invalid_argument("itda: Sessions: max_sessions, idle and lifetime have to be above zero");
    store_ = std::make_shared<Store>(std::move(options));
    Response probe;
    probe.set_cookie(store_->cookie("x")); // a bad cookie name or attribute shows here, not at the first login
}

void Sessions::start(Response &response, Json data) const {
    std::string id = new_id(); // never one the client brought
    response.set_cookie(store_->cookie(id));
    const auto now = Clock::now();
    const std::lock_guard lock(store_->mutex);
    store_->sessions.add(std::move(id), {std::move(data), now, now});
}

std::optional<Json> Sessions::get(const Request &request) const {
    const std::string id = request.cookie(store_->options.cookie);
    const std::lock_guard lock(store_->mutex);
    const Session *session = store_->find(id);
    return session ? std::optional<Json>(session->data) : std::nullopt;
}

bool Sessions::set(const Request &request, Json data) const {
    const std::string id = request.cookie(store_->options.cookie);
    const std::lock_guard lock(store_->mutex);
    Session *session = store_->find(id);
    if (session) session->data = std::move(data);
    return session != nullptr;
}

void Sessions::end(const Request &request, Response &response) const {
    {
        const std::lock_guard lock(store_->mutex);
        store_->sessions.erase(request.cookie(store_->options.cookie));
    }
    Cookie gone = store_->cookie("");
    gone.max_age = std::chrono::seconds(0);
    response.set_cookie(gone);
}

std::size_t Sessions::size() const {
    const std::lock_guard lock(store_->mutex);
    return store_->sessions.size();
}

} // namespace ieum::itda::http
