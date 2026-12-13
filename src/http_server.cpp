#include "accept_internal.hpp"
#include "http1_internal.hpp"
#include <algorithm>
#include <atomic>
#include <csignal>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <sys/resource.h>
#include <system_error>
#include <thread>
#include <vector>

// The plain server, and run() with its threads and signals.
namespace ieum::itda::http {

namespace {
// Timeouts and peer resets just end the connection without logging.
Task<> plain_session(TcpStream stream, std::shared_ptr<detail::Shared> shared) {
    struct Active { detail::Shared &s; ~Active() { --s.active; } } active{*shared}; // the caller already counted this connection
    try { co_await detail::exchange(stream, shared->handler, shared->timeouts, shared->limits); } catch (const std::system_error &) {}
}

} // namespace

namespace detail {
bool out_of_resources(const std::error_code &e) noexcept { return e == std::errc::too_many_files_open || e == std::errc::too_many_files_open_in_system || e == std::errc::no_buffer_space || e == std::errc::not_enough_memory; }
std::size_t default_max_connections() noexcept {
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) return 100'000;
    return limit.rlim_cur > 64 ? limit.rlim_cur - 32 : 32; // keep a reserve for the listener, files and the loop
}
} // namespace detail

Task<> serve(EventLoop &loop, TcpListener &listener, Handler handler, Timeouts timeouts, Limits limits) { return detail::accept_loop(loop, listener, std::move(handler), timeouts, limits, true, plain_session); }

namespace {
std::atomic<const std::vector<EventLoop *> *> g_loops{nullptr};
void on_signal(int) { if (const auto *loops = g_loops.load()) for (EventLoop *loop : *loops) loop->stop(); } // stop() is signal-safe
} // namespace

namespace {
detail::MakeTls g_make_tls = nullptr;
detail::ServeTls g_serve_tls = nullptr;
} // namespace
void detail::set_tls_server(MakeTls make, ServeTls serve) noexcept { g_make_tls = make; g_serve_tls = serve; }

void detail::run_impl(const Options &options, Handler handler) {
    std::shared_ptr<void> tls; // one context for all threads
    if (!options.certificate.empty() || !options.private_key.empty()) {
        if (!g_make_tls) throw std::logic_error("itda: HTTPS needs the TLS module: link ieum::itda_tls and include <ieum/itda/tls.hpp>");
        tls = g_make_tls(options.certificate, options.private_key, options.ktls, options.ocsp_response);
    }
    const std::size_t count = std::max<std::size_t>(options.threads, 1);
    Limits limits = options.limits;
    if (count > 1) limits.max_connections = ((limits.max_connections ? limits.max_connections : default_max_connections()) + count - 1) / count; // the total is split evenly
    std::vector<std::unique_ptr<EventLoop>> loops;
    std::vector<std::unique_ptr<TcpListener>> listeners;
    std::uint16_t port = options.port;
    for (std::size_t i = 0; i < count; ++i) {
        loops.push_back(std::make_unique<EventLoop>());
        const bool local = options.host.starts_with("unix:"); // one socket for every loop: a path cannot be bound twice
        if (local && i) listeners.push_back(std::make_unique<TcpListener>(*loops.back(), *listeners.front()));
        else listeners.push_back(std::make_unique<TcpListener>(*loops.back(), options.host, port, 1024, count > 1));
        port = listeners.front()->port(); // with port 0 the first listener picks it and the rest join it
    }
    std::vector<EventLoop *> all;
    for (const auto &loop : loops) all.push_back(loop.get());
    for (std::size_t i = 0; i < count; ++i) // each loop gets a copy of the handler
        loops[i]->spawn(tls ? g_serve_tls(*loops[i], *listeners[i], tls.get(), handler, options.timeouts, limits) : serve(*loops[i], *listeners[i], handler, options.timeouts, limits));

    struct sigaction action{}, old_int{}, old_term{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    g_loops = &all;
    sigaction(SIGINT, &action, &old_int);
    sigaction(SIGTERM, &action, &old_term);

    std::mutex mutex;
    std::exception_ptr error;
    const auto run_loop = [&](EventLoop &loop) {
        try { loop.run(); }
        catch (...) {
            { const std::lock_guard lock(mutex); if (!error) error = std::current_exception(); }
            for (EventLoop *other : all) other->stop();
        }
    };
    std::vector<std::thread> workers;
    for (std::size_t i = 1; i < count; ++i) workers.emplace_back(run_loop, std::ref(*loops[i]));
    run_loop(*loops[0]);
    for (EventLoop *loop : all) loop->stop(); // the main loop is done, so stop the others
    for (auto &worker : workers) worker.join();

    sigaction(SIGINT, &old_int, nullptr);
    sigaction(SIGTERM, &old_term, nullptr);
    g_loops = nullptr;
    if (error) std::rethrow_exception(error);
}

} // namespace ieum::itda::http
