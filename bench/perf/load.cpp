// Load generator: open loop at a fixed rate (latency counts from the intended send time) or closed loop. One JSON line.
#include <algorithm>
#include <arpa/inet.h>
#include <barrier>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

struct Config {
    bool http = false;
    std::uint16_t port = 0;
    std::size_t conns = 1, threads = 3, size = 64;
    std::string path = "/";
    bool gzip = false; // ask for a compressed response
    double rate = 0, warmup = 2, duration = 8, idle = 0; // rate 0: closed loop
    int signal_pid = 0;                                  // gets SIGUSR1 when the measured window starts and ends
};

struct Conn {
    int fd = -1;
    std::string out, head; // request being sent; response header collected so far
    std::size_t sent = 0, got = 0, body_left = 0;
    std::uint64_t intended = 0, sequence = 0;
    bool busy = false, in_body = false, dead = false;
};

struct Result {
    std::vector<std::uint32_t> samples; // ns, saturated
    std::uint64_t completed = 0, errors = 0, unsent = 0, late = 0;
};

static std::uint64_t now() { timespec t; clock_gettime(CLOCK_MONOTONIC_RAW, &t); return static_cast<std::uint64_t>(t.tv_sec) * 1'000'000'000u + static_cast<std::uint64_t>(t.tv_nsec); }

static int open_connection(std::uint16_t port) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    sockaddr_in address{};
    address.sin_family = AF_INET, address.sin_port = htons(port), address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (fd < 0 || connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) < 0) { if (fd >= 0) close(fd); return -1; }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    fcntl(fd, F_SETFL, O_NONBLOCK);
    return fd;
}

// The request with sequence number n; an echo message carries it in its first bytes.
static void fill(const Config &config, Conn &c, std::uint64_t n) {
    c.sequence = n;
    if (config.http) { if (c.out.empty()) c.out = "GET " + config.path + (config.gzip ? " HTTP/1.1\r\nHost: x\r\nAccept-Encoding: gzip\r\n\r\n" : " HTTP/1.1\r\nHost: x\r\n\r\n"); }
    else {
        c.out.assign(config.size, static_cast<char>('a' + n % 26));
        std::memcpy(c.out.data(), &n, std::min(config.size, sizeof n));
    }
    c.sent = c.got = c.body_left = 0, c.head.clear(), c.in_body = false, c.busy = true;
}

static bool push(Conn &c) {
    while (c.sent < c.out.size()) {
        const ssize_t n = send(c.fd, c.out.data() + c.sent, c.out.size() - c.sent, MSG_NOSIGNAL);
        if (n < 0) return errno == EAGAIN;
        c.sent += static_cast<std::size_t>(n);
    }
    return true;
}

// Takes what has arrived. 1: the response is complete, 0: not yet, -1: broken or wrong.
static int take(const Config &config, Conn &c, char *buffer, std::size_t capacity) {
    while (true) {
        const ssize_t n = recv(c.fd, buffer, capacity, 0);
        if (n < 0) return errno == EAGAIN ? 0 : -1;
        if (n == 0) return -1;
        const auto size = static_cast<std::size_t>(n);
        if (!config.http) {
            if (c.got + size > c.out.size() || std::memcmp(c.out.data() + c.got, buffer, size) != 0) return -1;
            if ((c.got += size) == c.out.size()) return 1;
            continue;
        }
        if (c.in_body) {
            if (size > c.body_left) return -1;
            if (!(c.body_left -= size)) return 1;
            continue;
        }
        c.head.append(buffer, size);
        const auto end = c.head.find("\r\n\r\n");
        if (end == std::string::npos) continue;
        auto length = c.head.find("Content-Length: ");
        if (length == std::string::npos) length = c.head.find("content-length: "); // hyper
        if (c.head.compare(0, 12, "HTTP/1.1 200") != 0 || length == std::string::npos || length > end) return -1;
        const std::size_t body = std::strtoull(c.head.c_str() + length + 16, nullptr, 10), have = c.head.size() - end - 4;
        if (have > body) return -1;
        c.in_body = true, c.body_left = body - have;
        if (!c.body_left) return 1;
    }
}

int main(int argc, char **argv) {
    Config config;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string key = argv[i], value = argv[i + 1];
        if (key == "--proto") config.http = value == "http";
        else if (key == "--port") config.port = static_cast<std::uint16_t>(std::stoi(value));
        else if (key == "--conns") config.conns = std::stoul(value);
        else if (key == "--threads") config.threads = std::stoul(value);
        else if (key == "--size") config.size = std::stoul(value);
        else if (key == "--path") config.path = value;
        else if (key == "--gzip") config.gzip = value == "1";
        else if (key == "--rate") config.rate = std::stod(value);
        else if (key == "--warmup") config.warmup = std::stod(value);
        else if (key == "--duration") config.duration = std::stod(value);
        else if (key == "--idle") config.idle = std::stod(value);
        else if (key == "--signal") config.signal_pid = std::stoi(value);
        else return std::fprintf(stderr, "unknown option %s\n", key.c_str()), 2;
    }
    config.threads = std::max<std::size_t>(1, std::min(config.threads, config.conns));

    std::vector<std::vector<Conn>> conns(config.threads);
    std::size_t failed = 0;
    for (std::size_t i = 0; i < config.conns; ++i) {
        Conn c;
        if ((c.fd = open_connection(config.port)) < 0) ++failed;
        else conns[i % config.threads].push_back(std::move(c));
    }

    if (config.idle > 0) { // one request on each connection, then leave them alone
        std::vector<char> buffer(1 << 16);
        std::size_t errors = 0;
        for (auto &list : conns)
            for (auto &c : list) {
                fill(config, c, 1);
                int state = push(c) ? 0 : -1;
                const auto until = now() + 2'000'000'000u;
                while (!state && now() < until) state = take(config, c, buffer.data(), buffer.size());
                if (state != 1) ++errors;
            }
        std::printf("{\"connected\": %zu, \"connect_failures\": %zu, \"errors\": %zu}\n", config.conns - failed, failed, errors);
        std::fflush(stdout);
        timespec left{static_cast<time_t>(config.idle), 0};
        nanosleep(&left, nullptr);
        return 0;
    }

    std::vector<Result> results(config.threads);
    std::uint64_t start = 0;
    std::barrier ready(static_cast<std::ptrdiff_t>(config.threads), [&]() noexcept { start = now() + 1'000'000, std::fputs("running\n", stderr); });
    const auto run = [&](std::size_t index) {
        auto &list = conns[index];
        Result &result = results[index];
        std::vector<char> buffer(1 << 16);
        const int poller = epoll_create1(0);
        std::vector<Conn *> free;
        for (auto &c : list) {
            epoll_event ev{.events = EPOLLIN | EPOLLOUT | EPOLLET, .data = {.ptr = &c}};
            epoll_ctl(poller, EPOLL_CTL_ADD, c.fd, &ev);
            free.push_back(&c);
        }
        const double interval = config.rate > 0 ? 1e9 * static_cast<double>(config.threads) / config.rate : 0;
        result.samples.reserve(20'000'000 / config.threads);
        std::deque<std::uint64_t> waiting; // intended times of requests with no free connection
        ready.arrive_and_wait();
        const auto window = start + static_cast<std::uint64_t>(config.warmup * 1e9);
        const auto end = window + static_cast<std::uint64_t>(config.duration * 1e9);
        const double offset = interval * static_cast<double>(index) / static_cast<double>(config.threads);
        std::uint64_t scheduled = 0, busy = 0, sequence = index << 48;
        bool opened = false, closed = false;
        epoll_event events[256];
        const auto lose = [&](Conn &c) { ++result.errors, c.dead = true, c.busy = false, --busy, close(c.fd); };
        while (true) {
            const auto time = now();
            if (index == 0 && config.signal_pid && !opened && time >= window) opened = true, kill(config.signal_pid, SIGUSR1);
            if (index == 0 && config.signal_pid && !closed && time >= end) closed = true, kill(config.signal_pid, SIGUSR1);
            if (time >= end && ((!busy && waiting.empty()) || time >= end + 2'000'000'000u)) break;
            if (interval > 0) {
                for (std::uint64_t due; (due = start + static_cast<std::uint64_t>(offset + interval * static_cast<double>(scheduled))) <= time && due < end; ++scheduled) {
                    if (time - due > 50'000) ++result.late; // the generator itself fell behind
                    waiting.push_back(due);
                }
            }
            while (!free.empty() && (interval > 0 ? !waiting.empty() : time < end)) {
                Conn &c = *free.back();
                free.pop_back();
                fill(config, c, ++sequence);
                ++busy;
                if (interval > 0) c.intended = waiting.front(), waiting.pop_front();
                else c.intended = now();
                if (!push(c)) lose(c);
            }
            const int count = epoll_wait(poller, events, 256, 0);
            for (int i = 0; i < count; ++i) {
                Conn &c = *static_cast<Conn *>(events[i].data.ptr);
                if (c.dead) continue;
                if (!c.busy) { // nothing expected: an end or an error
                    char byte;
                    if (recv(c.fd, &byte, 1, 0) >= 0 || errno != EAGAIN) ++result.errors, c.dead = true, close(c.fd), std::erase(free, &c);
                    continue;
                }
                if ((events[i].events & EPOLLOUT) && !push(c)) { lose(c); continue; }
                const int state = take(config, c, buffer.data(), buffer.size());
                if (state < 0) lose(c);
                else if (state == 1) {
                    const auto done = now();
                    if (done >= window && done < end) ++result.completed;
                    if (c.intended >= window && c.intended < end) result.samples.push_back(static_cast<std::uint32_t>(std::min<std::uint64_t>(done - c.intended, UINT32_MAX)));
                    c.busy = false, --busy, free.push_back(&c);
                }
            }
        }
        result.unsent = waiting.size();
        close(poller);
    };
    std::vector<std::thread> threads;
    for (std::size_t i = 1; i < config.threads; ++i) threads.emplace_back(run, i);
    run(0);
    for (auto &thread : threads) thread.join();

    Result all;
    for (auto &r : results) {
        all.samples.insert(all.samples.end(), r.samples.begin(), r.samples.end());
        all.completed += r.completed, all.errors += r.errors, all.unsent += r.unsent, all.late += r.late;
    }
    std::sort(all.samples.begin(), all.samples.end());
    const auto n = static_cast<std::uint64_t>(all.samples.size());
    // Nearest rank: rank = ceil(p/100 * n), index = rank - 1; p in thousandths of a percent.
    const auto pick = [&](std::uint64_t p) { return n ? all.samples[(n * p + 99'999) / 100'000 - 1] : 0u; };
    double sum = 0;
    for (auto v : all.samples) sum += v;
    std::printf("{\"rps\": %.1f, \"samples\": %llu, \"mean_ns\": %.0f, \"p50_ns\": %u, \"p90_ns\": %u, \"p99_ns\": %u, \"p999_ns\": %u, \"max_ns\": %u, "
                "\"errors\": %llu, \"connect_failures\": %zu, \"unsent\": %llu, \"late\": %llu}\n",
                static_cast<double>(all.completed) / config.duration, static_cast<unsigned long long>(n), n ? sum / static_cast<double>(n) : 0.0, pick(50'000), pick(90'000), pick(99'000),
                pick(99'900), n ? all.samples.back() : 0u, static_cast<unsigned long long>(all.errors), failed, static_cast<unsigned long long>(all.unsent), static_cast<unsigned long long>(all.late));
}
