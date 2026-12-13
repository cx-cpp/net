#pragma once
#include "ieum/itda/http.hpp"
#include <string>
#include <string_view>
#include <utility>

// Reporting responses to the access log and the metrics.
namespace ieum::itda::http::detail {

struct MetricsAccess {
    static void count(const Metrics &metrics, const LogEntry &entry) noexcept;
    static void connection(const Metrics &metrics, int change) noexcept;
    static void rejected(const Metrics &metrics) noexcept;
};

inline bool watched(const Monitor &monitor) noexcept { return monitor.log || monitor.metrics; }

// One response, reported by finish() or at the end of its scope, once it has a status. Does nothing for a server that is not watched.
class Report {
public:
    Report(const Monitor &monitor, const std::string &address, int version, Deadline start = {}) : monitor_(watched(monitor) ? &monitor : nullptr) {
        if (!monitor_) return;
        start_ = start == Deadline{} ? Clock::now() : start;
        entry_.remote_address = address;
        entry_.major_version = version;
    }
    Report(Report &&other) noexcept : monitor_(std::exchange(other.monitor_, nullptr)), entry_(std::move(other.entry_)), start_(other.start_) {}
    ~Report() { finish(); }
    void request(std::string_view method, std::string_view path) {
        if (!monitor_) return;
        if (!method.empty()) entry_.method = method;
        if (!path.empty()) entry_.path = path;
    }
    void status(int status) noexcept { entry_.status = status; }
    void finish() noexcept;

private:
    const Monitor *monitor_;
    LogEntry entry_{};
    Deadline start_{};
};

} // namespace ieum::itda::http::detail
