#pragma once
// Built with IEUM_NET_TRACE: where the loop spends its time. Without it the macros below are empty.
#ifdef IEUM_NET_TRACE
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <mutex>

namespace ieum::net::detail::trace {

inline std::uint64_t now() noexcept { timespec t; ::clock_gettime(CLOCK_MONOTONIC, &t); return static_cast<std::uint64_t>(t.tv_sec) * 1'000'000'000u + static_cast<std::uint64_t>(t.tv_nsec); }

// Times go into power-of-two buckets (bucket b: below 2^b ns), counts such as a batch size into one bucket each up to 64.
struct Hist {
    std::uint64_t count = 0, sum = 0, bucket[65] = {};
    void add(std::uint64_t value, unsigned at) noexcept { ++count, sum += value, ++bucket[at]; }
    void time(std::uint64_t ns) noexcept { add(ns, static_cast<unsigned>(std::bit_width(ns))); }
    void number(std::uint64_t n) noexcept { add(n, static_cast<unsigned>(std::min<std::uint64_t>(n, 64))); }
    void merge(const Hist &other) noexcept { count += other.count, sum += other.sum; for (int i = 0; i < 65; ++i) bucket[i] += other.bucket[i]; }
    void print(const char *name) const noexcept {
        std::fprintf(stderr, "\"%s\": {\"count\": %llu, \"sum\": %llu, \"bucket\": [", name, static_cast<unsigned long long>(count), static_cast<unsigned long long>(sum));
        for (int i = 0; i < 65; ++i) std::fprintf(stderr, "%s%llu", i ? "," : "", static_cast<unsigned long long>(bucket[i]));
        std::fprintf(stderr, "]}, ");
    }
};

struct Totals {
    Hist wait, batch, resume, lookup; // wait: of the polls that returned events
    void merge(const Totals &o) noexcept { wait.merge(o.wait), batch.merge(o.batch), resume.merge(o.resume), lookup.merge(o.lookup); }
};

// Printed as one line on stderr when the program ends.
struct Report {
    std::mutex mutex;
    Totals all;
    ~Report() {
        const std::uint64_t start = now();
        for (int i = 0; i < 100'000; ++i) (void)now();
        std::fprintf(stderr, "IEUM_NET_TRACE {");
        all.wait.print("wait"), all.batch.print("batch"), all.resume.print("resume"), all.lookup.print("lookup");
        std::fprintf(stderr, "\"clock_ns\": %llu}\n", static_cast<unsigned long long>((now() - start) / 100'000));
    }
};
inline Report &report() { static Report r; return r; }

inline Totals &local() noexcept {
    struct Local : Totals {
        Local() { report(); } // the report is made first, so it is destroyed last
        ~Local() { const std::lock_guard lock(report().mutex); report().all.merge(*this); }
    };
    static thread_local Local totals;
    return totals;
}

inline void polled(std::uint64_t since, int events) noexcept {
    local().batch.number(static_cast<std::uint64_t>(std::max(events, 0)));
    if (events > 0) local().wait.time(now() - since);
}

} // namespace ieum::net::detail::trace

#define IEUM_NET_STAMP(name) const std::uint64_t name = ::ieum::net::detail::trace::now()
#define IEUM_NET_SINCE(hist, name) ::ieum::net::detail::trace::local().hist.time(::ieum::net::detail::trace::now() - name)
#define IEUM_NET_POLLED(name, events) ::ieum::net::detail::trace::polled(name, events)
#else
#define IEUM_NET_STAMP(name)
#define IEUM_NET_SINCE(hist, name)
#define IEUM_NET_POLLED(name, events)
#endif
