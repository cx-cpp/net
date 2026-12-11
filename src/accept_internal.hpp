#pragma once
#include "http_internal.hpp"
#include <memory>
#include <system_error>

// Accepting connections, for the plain and TLS servers.
namespace ieum::itda::http::detail {

struct Shared {
    Handler handler;
    Timeouts timeouts;
    std::size_t active = 0, max_connections = 0;
    Limits limits{};
};

std::size_t default_max_connections() noexcept;
bool out_of_resources(const std::error_code &e) noexcept;

// Accepts connections and runs make(stream, shared) for each; busy_reply sends a plaintext 503 to connections over the limit.
template <class Make> Task<> accept_loop(EventLoop &loop, TcpListener &listener, Handler handler, Timeouts timeouts, Limits limits, bool busy_reply, Make make) {
    const auto shared = std::make_shared<Shared>(Shared{std::move(handler), timeouts, 0, limits.max_connections ? limits.max_connections : default_max_connections(), limits});
    static constexpr std::string_view busy = "HTTP/1.1 503 Service Unavailable\r\nRetry-After: 1\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
    while (true) {
        std::optional<TcpStream> stream;
        bool exhausted = false;
        try { stream.emplace(co_await listener.accept()); }
        catch (const std::system_error &e) { if (!out_of_resources(e.code())) throw; exhausted = true; }
        if (exhausted) { co_await loop.sleep_for(limits.accept_backoff); continue; }
        if (shared->active >= shared->max_connections) { if (busy_reply) stream->send_now(std::as_bytes(std::span(busy))); continue; } // the stream closes here
        ++shared->active;
        loop.spawn(make(std::move(*stream), shared));
    }
}

} // namespace ieum::itda::http::detail
