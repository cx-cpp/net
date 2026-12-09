#include "ieum/itda/tcp.hpp"
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <new>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <netinet/in.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/resource.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); std::exit(1); } } while (0)

using namespace ieum::itda;

// Counts heap allocations so the frame pool test can see whether frames were recycled (glibc's own cache would hide it from pointer comparisons).
static std::atomic<long> heap_allocations{0};
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete" // the replaced operators pair malloc with free, which GCC cannot see through
void *operator new(std::size_t size) {
    heap_allocations.fetch_add(1, std::memory_order_relaxed);
    if (void *p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
#pragma GCC diagnostic pop

Task<int> answer() { co_return 42; }
Task<int> boom() { throw std::runtime_error("boom"); co_return 0; }

Task<> check_task(bool &done) {
    int sum = 0;
    for (int i = 0; i < 1'000'000; ++i) sum += co_await answer();
    CHECK(sum == 42'000'000);
    bool caught = false;
    try { co_await boom(); } catch (const std::runtime_error &) { caught = true; }
    CHECK(caught);
    done = true;
}

void test_task() {
    EventLoop loop;
    bool done = false;
    loop.spawn(check_task(done));
    CHECK(done);
}

Task<> echo(TcpStream stream, int &remaining, EventLoop &loop) {
    std::array<std::byte, 4096> buffer;
    while (auto n = co_await stream.read_some(buffer)) co_await stream.write_all(std::span(buffer).first(n));
    if (--remaining == 0) loop.stop();
}

Task<> accept_n(EventLoop &loop, TcpListener &listener, int count, int &remaining) {
    for (int i = 0; i < count; ++i) loop.spawn(echo(co_await listener.accept(), remaining, loop));
}

int connect_to(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    CHECK(::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0);
    return fd;
}

void client(std::uint16_t port, char fill) {
    const int fd = connect_to(port);
    const std::string sent(4 * 1024 * 1024, fill);
    std::thread writer([&] {
        for (std::size_t off = 0; off < sent.size();) {
            const ssize_t n = ::send(fd, sent.data() + off, sent.size() - off, MSG_NOSIGNAL);
            CHECK(n > 0);
            off += static_cast<std::size_t>(n);
        }
        ::shutdown(fd, SHUT_WR);
    });
    std::string received;
    std::array<char, 8192> buffer;
    for (ssize_t n; (n = ::recv(fd, buffer.data(), buffer.size(), 0)) > 0;) received.append(buffer.data(), static_cast<std::size_t>(n));
    writer.join();
    ::close(fd);
    CHECK(received == sent);
}

void test_echo() {
    constexpr int count = 8;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    int remaining = count;
    loop.spawn(accept_n(loop, listener, count, remaining));
    std::vector<std::thread> clients;
    for (int i = 0; i < count; ++i) clients.emplace_back(client, listener.port(), static_cast<char>('a' + i));
    loop.run();
    for (auto &t : clients) t.join();
    CHECK(remaining == 0);
}

// Data immediately followed by FIN must still produce EOF for a reader that was waiting.
void test_eof_after_data() {
    constexpr int count = 100;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    int remaining = count;
    loop.spawn(accept_n(loop, listener, count, remaining));
    std::vector<std::thread> clients;
    for (int i = 0; i < count; ++i) clients.emplace_back([port = listener.port()] {
        const int fd = connect_to(port);
        CHECK(::send(fd, "hello", 5, MSG_NOSIGNAL) == 5);
        ::shutdown(fd, SHUT_WR);
        char buffer[16];
        CHECK(::recv(fd, buffer, sizeof buffer, MSG_WAITALL) == 5);
        CHECK(::recv(fd, buffer, sizeof buffer, 0) == 0);
        ::close(fd);
    });
    loop.run();
    for (auto &t : clients) t.join();
    CHECK(remaining == 0);
}

Task<> blast(EventLoop &loop, TcpListener &listener, std::size_t size) {
    TcpStream stream = co_await listener.accept();
    std::array<std::byte, 1> eof;
    CHECK(co_await stream.read_some(eof) == 0); // the peer's FIN is seen first
    const std::vector<std::byte> data(size);
    co_await stream.write_all(data);
    loop.stop();
}

// A peer that shut down its write side and does not read yet must not make the loop spin.
void test_no_spin_after_peer_shutdown() {
    constexpr std::size_t size = 16 * 1024 * 1024;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(blast(loop, listener, size));
    std::thread client([port = listener.port()] {
        const int fd = connect_to(port);
        std::this_thread::sleep_for(std::chrono::milliseconds(100)); // the server waits for the FIN
        ::shutdown(fd, SHUT_WR);
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        std::vector<char> buffer(1 << 16);
        std::size_t total = 0;
        for (ssize_t n; (n = ::recv(fd, buffer.data(), buffer.size(), 0)) > 0;) total += static_cast<std::size_t>(n);
        CHECK(total == size);
        ::close(fd);
    });
    const auto cpu = [] { rusage u{}; ::getrusage(RUSAGE_SELF, &u); return u.ru_utime.tv_sec * 1000 + u.ru_utime.tv_usec / 1000 + u.ru_stime.tv_sec * 1000 + u.ru_stime.tv_usec / 1000; };
    const auto before = cpu();
    loop.run();
    client.join();
    CHECK(cpu() - before < 200);
}

Task<> accept_forever(TcpListener &listener) { co_await listener.accept(); }

void test_stop_with_pending_task() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(accept_forever(listener));
    std::thread stopper([&] { loop.stop(); });
    loop.run();
    stopper.join();
}

Task<> expect_timeout(EventLoop &loop, TcpListener &listener, bool &done) {
    using namespace std::chrono_literals;
    TcpStream stream = co_await listener.accept();
    std::array<std::byte, 16> buffer;
    for (int i = 0; i < 2; ++i) {
        const auto start = Clock::now();
        bool timed_out = false;
        try { co_await stream.read_some(buffer, start + 50ms); } catch (const std::system_error &e) { timed_out = e.code() == std::errc::timed_out; }
        CHECK(timed_out && Clock::now() - start >= 50ms);
    }
    const std::vector<std::byte> big(64 * 1024 * 1024);
    bool timed_out = false;
    try { co_await stream.write_all(big, Clock::now() + 50ms); } catch (const std::system_error &e) { timed_out = e.code() == std::errc::timed_out; }
    CHECK(timed_out);
    done = true;
    loop.stop();
}

void test_timeout() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    bool done = false;
    loop.spawn(expect_timeout(loop, listener, done));
    const int fd = connect_to(listener.port());
    loop.run();
    ::close(fd);
    CHECK(done);
}

Task<> nap(EventLoop &loop, std::chrono::milliseconds duration, int &done) {
    co_await loop.sleep_for(duration);
    ++done;
}

void test_sleep() {
    using namespace std::chrono_literals;
    EventLoop loop;
    int done = 0;
    const auto start = Clock::now();
    loop.spawn(nap(loop, 80ms, done));
    loop.spawn(nap(loop, 20ms, done));
    loop.run();
    CHECK(done == 2 && Clock::now() - start >= 80ms && Clock::now() - start < 2s);
}

void test_bad_address() {
    EventLoop loop;
    bool caught = false;
    try { TcpListener listener(loop, "not-an-ip", 0); } catch (const std::invalid_argument &) { caught = true; }
    CHECK(caught);
}

// Coroutine frames are recycled per thread (not in sanitizer builds, where every frame stays a separate allocation so ASan sees use-after-free).
void test_frame_pool() {
    using ieum::itda::detail::FramePool;
    void *a = FramePool::allocate(100), *b = FramePool::allocate(100); // two live frames never share memory
    CHECK(a != b);
    FramePool::deallocate(a, 100);
    FramePool::deallocate(b, 100);
    void *c = FramePool::allocate(90), *d = FramePool::allocate(100); // 90 and 100 bytes share the 128-byte class
    CHECK(c != d);
    FramePool::deallocate(c, 90);
    FramePool::deallocate(d, 100);
#ifndef IEUM_ITDA_NO_FRAME_POOL
    const long before = heap_allocations;
    for (int i = 0; i < 1000; ++i) FramePool::deallocate(FramePool::allocate(100), 100); // served from the free list
    CHECK(heap_allocations == before);
    for (int i = 0; i < 1000; ++i) FramePool::deallocate(FramePool::allocate(5000), 5000); // above the pooled sizes: heap every time
    CHECK(heap_allocations == before + 1000);
#endif
    void *big = FramePool::allocate(5000); // larger than the pooled classes: plain heap
    FramePool::deallocate(big, 5000);

    std::vector<void *> frames;
    for (int i = 0; i < 200; ++i) frames.push_back(FramePool::allocate(64)); // more than one list keeps
    for (void *f : frames) FramePool::deallocate(f, 64);

    std::vector<void *> across; // allocated here, freed by another thread whose cache is released when it exits
    for (int i = 0; i < 100; ++i) across.push_back(FramePool::allocate(200));
    std::thread([&across] { for (void *f : across) FramePool::deallocate(f, 200); }).join();

    bool done = false;
    std::thread([&done] { // tasks created and finished on a short-lived thread
        EventLoop loop;
        loop.spawn(check_task(done)); // finishes without waiting, like test_task
    }).join();
    CHECK(done);
}

int main() {
    test_frame_pool();
    test_task();
    test_echo();
    test_eof_after_data();
    test_no_spin_after_peer_shutdown();
    test_stop_with_pending_task();
    test_bad_address();
    test_timeout();
    test_sleep();
    std::puts("all tests passed");
}
