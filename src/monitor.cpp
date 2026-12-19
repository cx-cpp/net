#include "monitor_internal.hpp"
#include "affinity_internal.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <poll.h>
#include <thread>
#include <unistd.h>

// The access log and the metrics.
namespace ieum::net::http {

namespace {
constexpr std::array<std::pair<long, const char *>, 8> buckets{{{1'000, "0.001"}, {5'000, "0.005"}, {10'000, "0.01"}, {50'000, "0.05"}, {100'000, "0.1"}, {500'000, "0.5"}, {1'000'000, "1"}, {5'000'000, "5"}}}; // microseconds
constexpr std::size_t max_pending = 4 * 1024 * 1024;

// Lines are collected under a lock and written in batches by one thread, which alone may wait for fd.
class LogWriter {
public:
    explicit LogWriter(int fd) : fd_(fd), thread_([this] { net::detail::unpin_helper(); run(); }) {}
    ~LogWriter() {
        { const std::lock_guard lock(mutex_); stop_ = true; }
        ready_.notify_one();
        thread_.join();
    }
    void add(std::string_view line) {
        bool first = false;
        {
            const std::lock_guard lock(mutex_);
            if (pending_.size() + line.size() > max_pending) { ++dropped_; return; }
            first = pending_.empty();
            pending_ += line;
        }
        if (first) ready_.notify_one();
    }

private:
    void run() {
        sigset_t broken_pipe; // a reader that went away must not end the program
        sigemptyset(&broken_pipe);
        sigaddset(&broken_pipe, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &broken_pipe, nullptr);
        std::unique_lock lock(mutex_);
        while (true) {
            ready_.wait(lock, [this] { return stop_ || !pending_.empty(); });
            if (pending_.empty()) return;
            ready_.wait_for(lock, std::chrono::milliseconds(20), [this] { return stop_; }); // gather lines: waking for each costs more than the line
            std::string batch;
            batch.swap(pending_);
            const std::size_t dropped = std::exchange(dropped_, 0);
            lock.unlock();
            write_all(batch);
            if (dropped) std::fprintf(stderr, "net: %zu access log lines dropped: the log is not keeping up\n", dropped);
            lock.lock();
        }
    }
    void write_all(std::string_view text) {
        for (int waited = 0; !text.empty();) {
            pollfd out{fd_, POLLOUT, 0};
            if (::poll(&out, 1, 100) == 0) {
                const std::lock_guard lock(mutex_);
                if (stop_ && ++waited >= 10) return; // nobody reads it: do not hang the exit
                continue;
            }
            const auto n = ::write(fd_, text.data(), std::min<std::size_t>(text.size(), 4096)); // as much as a ready pipe takes at once
            if (n > 0) text.remove_prefix(static_cast<std::size_t>(n));
            else if (errno != EINTR && errno != EAGAIN) return;
        }
    }

    int fd_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::string pending_;
    std::size_t dropped_ = 0;
    bool stop_ = false;
    std::thread thread_; // last: it uses the others
};

void append_number(std::string &out, long value) {
    char digits[24];
    out.append(digits, std::to_chars(digits, digits + sizeof digits, value).ptr);
}
void append_millis(std::string &out, long thousandths) { // three digits, with leading zeros
    out += static_cast<char>('0' + thousandths / 100 % 10);
    out += static_cast<char>('0' + thousandths / 10 % 10);
    out += static_cast<char>('0' + thousandths % 10);
}

// One line, in a buffer that the thread keeps: this runs for every request.
std::string_view format(const LogEntry &entry) {
    thread_local std::string line;
    thread_local std::time_t stamped = -1;
    thread_local char stamp[40];
    const long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    if (const std::time_t seconds = now / 1000; seconds != stamped) { // the date and time change once a second
        std::tm utc{};
        ::gmtime_r(&seconds, &utc);
        std::strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%S", &utc);
        stamped = seconds;
    }
    line = stamp;
    line += '.';
    append_millis(line, now % 1000);
    line += 'Z';
    for (const std::string_view field : {entry.remote_address.empty() ? std::string_view("-") : std::string_view(entry.remote_address), std::string_view(entry.method), std::string_view(entry.path)}) {
        line += ' ';
        for (const char c : field.substr(0, 2000)) line += static_cast<unsigned char>(c) <= 0x20 || c == 0x7f ? '?' : c; // one field, one line
    }
    line += ' ';
    append_number(line, entry.status);
    line += ' ';
    append_number(line, entry.duration.count() / 1000);
    line += '.';
    append_millis(line, entry.duration.count() % 1000);
    line += entry.major_version == 2 ? "ms HTTP/2\n" : "ms HTTP/1.1\n";
    return line;
}
} // namespace

std::function<void(const LogEntry &)> access_log(int fd) {
    return [writer = std::make_shared<LogWriter>(fd)](const LogEntry &entry) { writer->add(format(entry)); };
}

struct Metrics::Store {
    std::array<std::atomic<std::uint64_t>, 500> status{}; // 100 to 599
    std::array<std::atomic<std::uint64_t>, buckets.size() + 1> time{}; // the last one: slower than every bucket
    std::atomic<std::uint64_t> microseconds{0}, rejected{0};
    std::atomic<std::int64_t> connections{0};
};

Metrics::Metrics() : store_(std::make_shared<Store>()) {}

std::string Metrics::text() const {
    std::string out = "# TYPE ieum_net_requests_total counter\n";
    for (std::size_t i = 0; i < store_->status.size(); ++i)
        if (const auto n = store_->status[i].load(std::memory_order_relaxed)) out += "ieum_net_requests_total{status=\"" + std::to_string(i + 100) + "\"} " + std::to_string(n) + "\n";
    out += "# TYPE ieum_net_request_duration_seconds histogram\n";
    std::uint64_t total = 0;
    for (std::size_t i = 0; i <= buckets.size(); ++i) {
        total += store_->time[i].load(std::memory_order_relaxed);
        out += "ieum_net_request_duration_seconds_bucket{le=\"" + std::string(i < buckets.size() ? buckets[i].second : "+Inf") + "\"} " + std::to_string(total) + "\n";
    }
    char sum[32];
    std::snprintf(sum, sizeof sum, "%.6f", static_cast<double>(store_->microseconds.load(std::memory_order_relaxed)) / 1e6);
    out += "ieum_net_request_duration_seconds_sum " + std::string(sum) + "\nieum_net_request_duration_seconds_count " + std::to_string(total) + "\n";
    out += "# TYPE ieum_net_connections gauge\nieum_net_connections " + std::to_string(store_->connections.load(std::memory_order_relaxed)) + "\n";
    out += "# TYPE ieum_net_connections_rejected_total counter\nieum_net_connections_rejected_total " + std::to_string(store_->rejected.load(std::memory_order_relaxed)) + "\n";
    return out;
}

Response Metrics::operator()() const { return {.status = 200, .headers = {{"Content-Type", "text/plain; version=0.0.4; charset=utf-8"}}, .body = text()}; }

namespace detail {
void MetricsAccess::count(const Metrics &metrics, const LogEntry &entry) noexcept {
    Metrics::Store &store = *metrics.store_;
    if (entry.status >= 100 && entry.status < 600) store.status[static_cast<std::size_t>(entry.status - 100)].fetch_add(1, std::memory_order_relaxed);
    const long took = entry.duration.count();
    std::size_t bucket = 0;
    while (bucket < buckets.size() && took > buckets[bucket].first) ++bucket;
    store.time[bucket].fetch_add(1, std::memory_order_relaxed);
    store.microseconds.fetch_add(static_cast<std::uint64_t>(took), std::memory_order_relaxed);
}
void MetricsAccess::connection(const Metrics &metrics, int change) noexcept { metrics.store_->connections.fetch_add(change, std::memory_order_relaxed); }
void MetricsAccess::rejected(const Metrics &metrics) noexcept { metrics.store_->rejected.fetch_add(1, std::memory_order_relaxed); }

void Report::finish() noexcept {
    const Monitor *monitor = std::exchange(monitor_, nullptr);
    if (!monitor || !entry_.status) return;
    entry_.duration = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start_);
    if (monitor->metrics) MetricsAccess::count(*monitor->metrics, entry_);
    try { if (monitor->log) monitor->log(entry_); }
    catch (const std::exception &e) { std::fprintf(stderr, "net: the log function threw: %s\n", e.what()); }
}
} // namespace detail

} // namespace ieum::net::http
