#include "ieum/net/tcp.hpp"
#include <arpa/inet.h>
#include <array>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/resource.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
#ifndef __has_feature
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || __has_feature(address_sanitizer)
#include <sanitizer/lsan_interface.h>
#define IEUM_NET_TEST_LEAKS() CHECK(__lsan_do_recoverable_leak_check() == 0)
#else
#define IEUM_NET_TEST_LEAKS()
#endif

#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); std::exit(1); } } while (0)

using namespace ieum::net;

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

// Rounds of 64 bytes there and back, after a wait that its deadline ends.
Task<> talk(EventLoop &loop, std::uint16_t port, char letter) {
    TcpStream stream = co_await connect(loop, "127.0.0.1", port);
    std::array<std::byte, 64> out, in;
    out.fill(static_cast<std::byte>(letter));
    bool late = false;
    try { co_await stream.read_some(in, Clock::now() + std::chrono::milliseconds(20)); }
    catch (const std::system_error &) { late = true; }
    CHECK(late);
    for (int round = 0; round < 20; ++round) {
        co_await stream.write_all(out);
        for (std::size_t got = 0; got < in.size();) {
            const auto n = co_await stream.read_some(std::span(in).subspan(got));
            CHECK(n);
            got += n;
        }
        CHECK(in == out);
    }
}

// More receives and sends at once than the submission queue of io_uring holds (256).
void test_many_at_once() {
    constexpr int count = 300;
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    int remaining = count;
    loop.spawn(accept_n(loop, listener, count, remaining));
    for (int i = 0; i < count; ++i) loop.spawn(talk(loop, listener.port(), static_cast<char>('a' + i % 26)));
    loop.run();
    CHECK(remaining == 0);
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
// write_all takes text as it is, without the terminating zero of a literal.
void test_write_text() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    std::string got;
    loop.spawn([](TcpListener &l, std::string &out, EventLoop &lp) -> Task<> {
        TcpStream stream = co_await l.accept();
        std::array<char, 64> chunk;
        while (auto n = co_await stream.read_some(std::as_writable_bytes(std::span(chunk)))) out.append(chunk.data(), n);
        lp.stop();
    }(listener, got, loop));
    loop.spawn([](EventLoop &lp, std::uint16_t port) -> Task<> {
        TcpStream stream = co_await connect(lp, "127.0.0.1", port);
        co_await stream.write_all("literal ");
        const std::string kept = "kept ";
        co_await stream.write_all(kept);
        co_await stream.write_all(std::string("temporary") + " text", Clock::now() + std::chrono::seconds(1));
    }(loop, listener.port()));
    loop.run();
    CHECK(got == "literal kept temporary text");
}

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
    timed_out = false; // small writes take another path with io_uring; the send buffer is full by now or soon
    try { while (true) co_await stream.write_all(std::span(big).first(1000), Clock::now() + 50ms); } catch (const std::system_error &e) { timed_out = e.code() == std::errc::timed_out; }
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

Task<> greet_each(TcpListener &listener, int count) {
    for (int i = 0; i < count; ++i) {
        auto stream = co_await listener.accept();
        co_await stream.write_all(std::as_bytes(std::span("hi", 2)));
    }
}

Task<> expect_greeting(std::string host, std::uint16_t port) {
    auto stream = co_await connect(host, port, Clock::now() + std::chrono::seconds(5));
    std::array<std::byte, 2> buffer;
    CHECK(co_await stream.read_some(buffer) == 2);
}

// Connects to a listener bound to listen_on through each of the hosts.
void check_reachable(const char *listen_on, std::initializer_list<const char *> hosts) {
    EventLoop loop;
    TcpListener listener(loop, listen_on, 0);
    CHECK(listener.port() != 0);
    loop.spawn(greet_each(listener, static_cast<int>(hosts.size())));
    for (const char *host : hosts) loop.spawn(expect_greeting(host, listener.port()));
    loop.run();
}

void test_ipv6() {
    check_reachable("::1", {"::1", "localhost"}); // localhost may resolve to 127.0.0.1 first
    check_reachable("::", {"::1", "127.0.0.1"});  // the IPv6 wildcard takes IPv4 too
    check_reachable("127.0.0.1", {"localhost"});  // and may resolve to ::1 first
}

constexpr std::size_t flood_size = 64 * 1024;

Task<> look(std::size_t &received, std::size_t &seen) {
    co_await sleep_for(std::chrono::milliseconds(0)); // due at once, so it runs as soon as the reader lets the loop go
    seen = received;
}

Task<> read_flood(EventLoop &loop, TcpListener &listener, std::size_t &received, std::size_t &seen) {
    auto stream = co_await listener.accept();
    co_await sleep_for(std::chrono::milliseconds(20)); // let the whole flood arrive, so no read below has to wait
    loop.spawn(look(received, seen));
    std::array<std::byte, 16> small;
    while (auto n = co_await stream.read_some(small)) received += n;
}

Task<> send_flood(std::uint16_t port) {
    auto stream = co_await connect("127.0.0.1", port);
    const std::string data(flood_size, 'x');
    co_await stream.write_all(std::as_bytes(std::span(data)));
}

bool has_no_delay(int fd) {
    int value = 0;
    socklen_t length = sizeof value;
    return ::getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &value, &length) == 0 && value != 0;
}

// Both ends have Nagle's algorithm off.
Task<> check_no_delay(EventLoop &loop, TcpListener &listener) {
    auto client = co_await connect("127.0.0.1", listener.port());
    auto server = co_await listener.accept();
    CHECK(has_no_delay(client.fd()) && has_no_delay(server.fd()));
    loop.stop();
}

void test_no_delay() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    loop.spawn(check_no_delay(loop, listener));
    loop.run();
}

void test_busy_connection_yields() {
    EventLoop loop;
    TcpListener listener(loop, "127.0.0.1", 0);
    std::size_t received = 0, seen = flood_size;
    loop.spawn(read_flood(loop, listener, received, seen));
    loop.spawn(send_flood(listener.port()));
    loop.run();
    CHECK(received == flood_size);
    CHECK(seen < flood_size); // another task ran while the flood was still being read
}

// A loop that is gone leaves nothing behind that breaks the program's own blocking calls on this thread.
void test_blocking_call_after_loops() {
    for (int i = 0; i < 20; ++i) {
        block_on([]() -> Task<> { // uses the loop for a read and a write
            TcpListener listener(EventLoop::current(), "127.0.0.1", 0);
            TcpStream client = co_await connect("127.0.0.1", listener.port());
            TcpStream server = co_await listener.accept();
            co_await client.write_all(std::as_bytes(std::span("x", 1)));
            std::array<std::byte, 1> got;
            CHECK(co_await server.read_some(got) == 1);
        }());
        int pair[2];
        CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
        const timeval limit{.tv_sec = 0, .tv_usec = 5000};
        ::setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
        char byte;
        CHECK(::recv(pair[0], &byte, 1, 0) == -1 && errno == EAGAIN); // not EINTR
        ::close(pair[0]), ::close(pair[1]);
    }
}

// A read that is pending when its socket is closed or its loop goes away must let go of its buffer (checked by the sanitizers).
Task<> read_forever(TcpStream &stream) {
    std::array<std::byte, 64> buffer;
    co_await stream.read_some(buffer);
    CHECK(false); // nothing is ever sent
}

void test_pending_read_left_behind() {
    for (const bool close : {true, false}) {
        EventLoop loop;
        TcpListener listener(loop, "127.0.0.1", 0);
        const int fd = connect_to(listener.port());
        bool done = false;
        loop.spawn([](EventLoop &loop, TcpListener &listener, bool close, bool &done) -> Task<> {
            TcpStream stream = co_await listener.accept();
            Task<> reading = read_forever(stream);
            reading.await_suspend(std::noop_coroutine()); // runs until it waits
            co_await loop.sleep_for(std::chrono::milliseconds(5)); // the read is in the kernel by now
            done = true;
            if (close) stream.close();
            loop.stop();
            if (!close) co_await loop.sleep_for(std::chrono::seconds(60)); // still pending when the loop is destroyed
        }(loop, listener, close, done));
        loop.run();
        CHECK(done);
        ::close(fd);
    }
}

// A frame that carries N bytes of its own, so that its size is known to be at least that.
template <std::size_t N> Task<int> framed(int seed) {
    std::array<unsigned char, N> bytes;
    for (std::size_t i = 0; i < N; ++i) bytes[i] = static_cast<unsigned char>(seed + i);
    co_await std::suspend_never{};
    int sum = 0;
    for (const auto byte : bytes) sum += byte;
    co_return sum;
}

int run_frame(Task<int> task) {
    task.await_suspend(std::noop_coroutine());
    return task.await_resume();
}

void test_frame_reuse() { // more frames than a thread keeps, sizes on both sides of the limit of 5 KiB, and other threads freeing them
    const auto make = [](std::vector<Task<int>> &tasks) {
        for (int i = 0; i < 100; ++i) tasks.push_back(framed<1>(i)), tasks.push_back(framed<900>(i)), tasks.push_back(framed<4000>(i)), tasks.push_back(framed<9000>(i));
    };
    const auto check = [](std::vector<Task<int>> &tasks) {
        const auto sum = [](int seed, int n) { int total = 0; for (int i = 0; i < n; ++i) total += static_cast<unsigned char>(seed + i); return total; };
        for (int i = 0; i < 400; ++i) CHECK(run_frame(std::move(tasks[static_cast<std::size_t>(i)])) == sum(i / 4, std::array{1, 900, 4000, 9000}[static_cast<std::size_t>(i % 4)]));
        tasks.clear();
    };
    for (int round = 0; round < 3; ++round) {
        std::vector<Task<int>> tasks;
        make(tasks);
        check(tasks);
    }
    std::vector<Task<int>> here, there;
    make(here);
    std::thread([&] { check(here); make(there); }).join();
    check(there); // the thread that made them has ended
    IEUM_NET_TEST_LEAKS(); // the frames kept for reuse must not look lost, also while the thread still runs
}

int main() {
    if (std::getenv("IEUM_NET_EXPECT_IOURING")) CHECK(EventLoop().uses_io_uring());
    test_task();
    test_frame_reuse();
    test_echo();
    test_many_at_once();
    test_eof_after_data();
    test_write_text();
    test_no_spin_after_peer_shutdown();
    test_stop_with_pending_task();
    test_bad_address();
    test_timeout();
    test_pending_read_left_behind();
    test_sleep();
    test_busy_connection_yields();
    test_no_delay();
    test_ipv6();
    test_blocking_call_after_loops();
    std::puts("all tests passed");
}
