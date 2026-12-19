// The measured net server. server <echo|plain|router|json|file> <port> [threads] [file]
#include "ieum/net/http.hpp"
#include <array>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace net = ieum::net;
namespace http = ieum::net::http;

#ifdef IEUM_NET_TRACE
// Heap allocations of the whole process; SIGUSR1 writes the count so far.
static std::atomic<unsigned long long> allocations{0};
void *operator new(std::size_t size) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (void *p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
static void report_allocations(int) {
    char text[48] = "allocs ", digits[24];
    int at = 7, n = 0;
    for (auto v = allocations.load(std::memory_order_relaxed); !n || v; v /= 10) digits[n++] = static_cast<char>('0' + v % 10);
    while (n) text[at++] = digits[--n];
    text[at++] = '\n';
    [[maybe_unused]] const auto written = ::write(2, text, static_cast<std::size_t>(at));
}
#endif

static net::Task<> session(net::TcpStream stream) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
}
static net::Task<> accept_all(net::EventLoop &loop, net::TcpListener &listener) {
    while (true) loop.spawn(session(co_await listener.accept()));
}

static std::vector<net::EventLoop *> loops;
static void stop_loops(int) { for (auto *loop : loops) loop->stop(); }

static void serve_echo(std::uint16_t port, std::size_t threads) {
    std::vector<std::unique_ptr<net::EventLoop>> owned;
    std::vector<std::unique_ptr<net::TcpListener>> listeners;
    for (std::size_t i = 0; i < threads; ++i) {
        owned.push_back(std::make_unique<net::EventLoop>());
        listeners.push_back(std::make_unique<net::TcpListener>(*owned.back(), "127.0.0.1", port, 1024, threads > 1));
        owned.back()->spawn(accept_all(*owned.back(), *listeners.back()));
        loops.push_back(owned.back().get());
    }
    std::signal(SIGTERM, stop_loops);
    std::vector<std::thread> others;
    for (std::size_t i = 1; i < threads; ++i) others.emplace_back([loop = loops[i]] { loop->run(); });
    loops[0]->run();
    for (auto &thread : others) thread.join();
    loops.clear();
}

int main(int argc, char **argv) {
    if (argc < 3) return std::fprintf(stderr, "usage: server <echo|plain|router|json|file> <port> [threads] [file]\n"), 2;
    const std::string mode = argv[1], path = argc > 4 ? argv[4] : "";
    const auto port = static_cast<std::uint16_t>(std::atoi(argv[2]));
    const auto threads = static_cast<std::size_t>(argc > 3 ? std::atoi(argv[3]) : 1);
#ifdef IEUM_NET_TRACE
    std::signal(SIGUSR1, report_allocations);
#endif
    http::Options options{.port = port, .threads = threads};
    options.timeouts.idle = std::chrono::minutes(10); // idle connections stay while memory is read
    options.shutdown_timeout = std::chrono::milliseconds(0);
    const auto plain = [](const http::Request &) -> net::Task<http::Response> { co_return http::Response{.headers = {{"Content-Type", "text/plain"}}, .body = "hello, world\n"}; };

    if (mode == "echo") serve_echo(port, threads);
    else if (mode == "plain") http::run(options, plain);
    else if (mode == "router") {
        http::Router router;
        router.get("/", plain);
        http::run(options, router);
    } else if (mode == "json") {
        http::run(options, [](const http::Request &) -> net::Task<http::Response> {
            co_return http::Response::json(net::Json{{"id", 42}, {"name", "net"}, {"ok", true}, {"tags", net::Json::Array{"net", "http", "json"}}});
        });
    } else if (mode == "file") {
        http::run(options, [path](const http::Request &) -> net::Task<http::Response> { co_return http::Response::file(path); });
    } else return std::fprintf(stderr, "unknown mode\n"), 2;
}
