#include "accept_internal.hpp"
#include "http1_internal.hpp"
#include "monitor_internal.hpp"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <csignal>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <sys/resource.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <vector>

// The plain server, and run() with its threads and signals.
namespace ieum::itda::http {

namespace {
// Timeouts and peer resets just end the connection without logging.
Task<> plain_session(TcpStream stream, std::shared_ptr<detail::Shared> shared) {
    detail::Live live(*shared, stream.fd());
    try { co_await detail::exchange(stream, shared->handler, shared->timeouts, shared->limits, live); } catch (const std::system_error &) {}
}

} // namespace

namespace detail {
bool out_of_resources(const std::error_code &e) noexcept { return e == std::errc::too_many_files_open || e == std::errc::too_many_files_open_in_system || e == std::errc::no_buffer_space || e == std::errc::not_enough_memory; }
std::size_t default_max_connections() noexcept {
    rlimit limit{};
    if (::getrlimit(RLIMIT_NOFILE, &limit) != 0 || limit.rlim_cur == RLIM_INFINITY) return 100'000;
    return limit.rlim_cur > 64 ? limit.rlim_cur - 32 : 32; // keep a reserve for the listener, files and the loop
}
namespace {
struct Server { EventLoop *loop; std::weak_ptr<Shared> shared; };
std::mutex servers_mutex;
std::vector<Server> servers; // of every loop of the process
} // namespace

void remember(EventLoop &loop, const std::shared_ptr<Shared> &shared) {
    const std::lock_guard lock(servers_mutex);
    std::erase_if(servers, [](const Server &s) { return s.shared.expired(); });
    servers.push_back({&loop, shared});
}

Live::Live(Shared &server, int socket) : shared(server), fd(socket) {
    sockaddr_storage peer{};
    socklen_t length = sizeof peer;
    char text[INET6_ADDRSTRLEN] = "";
    if (::getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &length) == 0) {
        if (peer.ss_family == AF_INET) ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in &>(peer).sin_addr, text, sizeof text);
        if (peer.ss_family == AF_INET6) {
            const in6_addr &v6 = reinterpret_cast<sockaddr_in6 &>(peer).sin6_addr;
            if (IN6_IS_ADDR_V4MAPPED(&v6)) ::inet_ntop(AF_INET, v6.s6_addr + 12, text, sizeof text); // IPv4 on a "::" socket
            else ::inet_ntop(AF_INET6, &v6, text, sizeof text);
        }
    }
    address = text;
    shared.live.insert(this);
    if (shared.monitor.metrics) MetricsAccess::connection(*shared.monitor.metrics, 1);
}

Live::~Live() {
    shared.live.erase(this);
    --shared.active;
    if (shared.monitor.metrics) MetricsAccess::connection(*shared.monitor.metrics, -1);
}

void Live::drain() noexcept {
    if (h2) h2->drain();
    else if (ws) ws->close(1001, "server shutting down");
    else if (idle) ::shutdown(fd, SHUT_RD); // the read for the next request ends, and so does the connection
}

void drain(Shared &shared) noexcept {
    shared.draining = true;
    if (shared.listener >= 0) ::shutdown(shared.listener, SHUT_RDWR); // new clients are refused from here on
    for (Live *live : shared.live) live->drain(); // none of this ends a connection at once, so the set stays as it is
}
Task<> compress_on_thread(const Codec &zip, Response &response, std::string accept_encoding, std::size_t min_size) {
    struct Work { Response response; std::exception_ptr error; };
    const auto work = std::make_shared<Work>(Work{std::move(response), {}}); // the thread may outlive the connection
    co_await ieum::itda::detail::run_aside([work, zip = &zip, accept_encoding = std::move(accept_encoding), min_size] {
        try { zip->compress_response(work->response, accept_encoding, min_size); }
        catch (...) { work->error = std::current_exception(); }
    }, no_deadline, ieum::itda::detail::Lane::compress);
    if (work->error) std::rethrow_exception(work->error);
    response = std::move(work->response);
}
} // namespace detail

Task<bool> shutdown(std::chrono::milliseconds timeout) {
    EventLoop &loop = EventLoop::current();
    std::vector<std::shared_ptr<detail::Shared>> mine;
    {
        const std::lock_guard lock(detail::servers_mutex);
        for (const auto &server : detail::servers)
            if (server.loop == &loop)
                if (auto shared = server.shared.lock()) mine.push_back(std::move(shared));
    }
    for (const auto &shared : mine) detail::drain(*shared);
    const Deadline deadline = Clock::now() + timeout;
    while (std::ranges::any_of(mine, [](const auto &shared) { return shared->active > 0; })) {
        if (Clock::now() >= deadline) co_return false;
        co_await loop.sleep_for(std::chrono::milliseconds(10));
    }
    co_return true;
}

Task<> serve(EventLoop &loop, TcpListener &listener, Handler handler, Timeouts timeouts, Limits limits, Monitor monitor) {
    return detail::accept_loop(loop, listener, std::move(handler), timeouts, limits, std::move(monitor), true, plain_session);
}

namespace {
// What the signal handler reaches. It may only do what is safe there: atomics, write(2) and EventLoop::stop.
std::atomic<const std::vector<EventLoop *> *> g_loops{nullptr};
std::atomic<int> g_wake{-1}, g_stops{0};
std::atomic<bool> g_reload{false};
void wake_watcher() {
    const std::uint64_t one = 1;
    [[maybe_unused]] const auto n = ::write(g_wake, &one, sizeof one);
}
void on_signal(int signal) {
    const int error = errno;
    if (signal == SIGHUP) g_reload = true, wake_watcher();
    else if (++g_stops == 1) wake_watcher(); // the first one lets requests finish
    else if (const auto *loops = g_loops.load()) for (EventLoop *loop : *loops) loop->stop();
    errno = error;
}

// The eventfd that the signal handler writes to.
struct Wake {
    int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    Wake() { if (fd < 0) throw std::system_error(errno, std::system_category(), "eventfd"); }
    Wake(const Wake &) = delete;
    ~Wake() { ::close(fd); }
};

Task<> drain_then_stop(EventLoop &loop, std::chrono::milliseconds timeout) {
    co_await shutdown(timeout);
    loop.stop();
}

// Runs on the first loop: turns signals into a reload of the certificates or the shutdown of every loop.
Task<> watch_signals(EventLoop &loop, int fd, const std::vector<EventLoop *> &all, std::chrono::milliseconds timeout, std::function<void()> reload) {
    while (true) {
        co_await loop.readable(fd);
        std::uint64_t count;
        while (::read(fd, &count, sizeof count) > 0) {}
        if (g_reload.exchange(false) && reload) reload();
        if (g_stops == 0) continue;
        if (timeout.count() <= 0) {
            for (EventLoop *each : all) each->stop();
        } else {
            for (EventLoop *each : all)
                if (each != &loop) each->remote().call([each, timeout] { each->spawn(drain_then_stop(*each, timeout)); });
            loop.spawn(drain_then_stop(loop, timeout));
        }
        loop.forget(fd);
        co_return;
    }
}
} // namespace

namespace {
detail::MakeTls g_make_tls = nullptr;
detail::ServeTls g_serve_tls = nullptr;
detail::ReloadTls g_reload_tls = nullptr;
} // namespace
void detail::set_tls_server(MakeTls make, ServeTls serve, ReloadTls reload) noexcept { g_make_tls = make; g_serve_tls = serve; g_reload_tls = reload; }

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
        loops.back()->busy_poll(options.busy_poll);
        const bool local = options.host.starts_with("unix:"); // one socket for every loop: a path cannot be bound twice
        if (local && i) listeners.push_back(std::make_unique<TcpListener>(*loops.back(), *listeners.front()));
        else listeners.push_back(std::make_unique<TcpListener>(*loops.back(), options.host, port, 1024, count > 1));
        port = listeners.front()->port(); // with port 0 the first listener picks it and the rest join it
    }
    std::vector<EventLoop *> all;
    for (const auto &loop : loops) all.push_back(loop.get());
    for (std::size_t i = 0; i < count; ++i) // each loop gets a copy of the handler
        loops[i]->spawn(tls ? g_serve_tls(*loops[i], *listeners[i], tls.get(), handler, options.timeouts, limits, options.monitor) : serve(*loops[i], *listeners[i], handler, options.timeouts, limits, options.monitor));

    const bool hangup = tls && options.reload_certificate_on_sighup;
    std::function<void()> reload;
    if (hangup)
        reload = [context = tls.get()] {
            try { g_reload_tls(context); }
            catch (const std::exception &e) { std::fprintf(stderr, "itda: certificates not reloaded, the old ones stay: %s\n", e.what()); }
        };
    const Wake wake;
    g_wake = wake.fd;
    g_stops = 0;
    g_reload = false;
    loops[0]->spawn(watch_signals(*loops[0], wake.fd, all, options.shutdown_timeout, std::move(reload)));

    struct sigaction action{}, old_int{}, old_term{}, old_hup{};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    g_loops = &all;
    sigaction(SIGINT, &action, &old_int);
    sigaction(SIGTERM, &action, &old_term);
    if (hangup) sigaction(SIGHUP, &action, &old_hup);

    std::mutex mutex;
    std::exception_ptr error;
    const auto run_loop = [&](std::size_t index) {
        EventLoop &loop = *loops[index];
        try {
            if (!options.cpus.empty()) pin_thread(options.cpus[index % options.cpus.size()]);
            loop.run();
        }
        catch (...) {
            { const std::lock_guard lock(mutex); if (!error) error = std::current_exception(); }
            for (EventLoop *other : all) other->stop();
        }
    };
    std::vector<std::thread> workers;
    for (std::size_t i = 1; i < count; ++i) workers.emplace_back(run_loop, i);
    cpu_set_t before; // the caller's thread runs the first loop; it gets its CPUs back afterwards
    const bool restore = !options.cpus.empty() && ::pthread_getaffinity_np(::pthread_self(), sizeof before, &before) == 0;
    run_loop(0);
    if (restore) ::pthread_setaffinity_np(::pthread_self(), sizeof before, &before);
    if (!g_stops) for (EventLoop *loop : all) loop->stop(); // the main loop is done for another reason, so stop the others
    for (auto &worker : workers) worker.join(); // after a signal each one stops once its connections are done

    sigaction(SIGINT, &old_int, nullptr);
    sigaction(SIGTERM, &old_term, nullptr);
    if (hangup) sigaction(SIGHUP, &old_hup, nullptr);
    g_loops = nullptr;
    g_wake = -1;
    if (error) std::rethrow_exception(error);
}

} // namespace ieum::itda::http
