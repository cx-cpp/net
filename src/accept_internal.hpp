#pragma once
#include "connection_internal.hpp"
#include "http_internal.hpp"
#include "monitor_internal.hpp"
#include <memory>
#include <system_error>

// Accepting connections, for the plain and TLS servers.
namespace ieum::itda::http::detail {

std::size_t default_max_connections() noexcept;
void remember(EventLoop &loop, const std::shared_ptr<Shared> &shared); // so that shutdown() finds it
bool out_of_resources(const std::error_code &e) noexcept;

// Accepts connections and runs make(stream, shared) for each; busy_reply sends a plaintext 503 to connections over the limit.
template <class Make> Task<> accept_loop(EventLoop &loop, TcpListener &listener, Handler handler, Timeouts timeouts, Limits limits, Monitor monitor, bool busy_reply, Make make) {
    const auto shared = std::make_shared<Shared>(Shared{std::move(handler), timeouts, 0, limits.max_connections ? limits.max_connections : default_max_connections(), limits});
    shared->monitor = std::move(monitor);
    remember(loop, shared);
    shared->listener = listener.fd();
    struct Closed { Shared &s; ~Closed() { s.listener = -1; } } closed{*shared}; // the listener may go away after this
    static constexpr std::string_view busy = "HTTP/1.1 503 Service Unavailable\r\nRetry-After: 1\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
    while (true) {
        std::optional<TcpStream> stream;
        bool exhausted = false;
        try { stream.emplace(co_await listener.accept()); }
        catch (const std::system_error &e) {
            if (e.code() == std::errc::invalid_argument) co_return; // the socket stopped listening: a shutdown, here or on another loop
            if (!out_of_resources(e.code())) throw;
            exhausted = true;
        }
        if (shared->draining) co_return;
        if (exhausted) { co_await loop.sleep_for(limits.accept_backoff); continue; }
        if (shared->active >= shared->max_connections) { // the stream closes here
            if (busy_reply) stream->send_now(std::as_bytes(std::span(busy)));
            if (shared->monitor.metrics) MetricsAccess::rejected(*shared->monitor.metrics);
            continue;
        }
        ++shared->active;
        loop.spawn(make(std::move(*stream), shared));
    }
}

} // namespace ieum::itda::http::detail
