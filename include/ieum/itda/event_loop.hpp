#pragma once
#include "ieum/itda/task.hpp"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ieum::itda {

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;
inline constexpr Deadline no_deadline = Deadline::max();

// Single-threaded epoll loop; only stop() may be called from another thread.
class EventLoop {
public:
    enum class Event { read, write };

    struct IoAwaiter {
        EventLoop &loop;
        int fd;
        Event event;
        Deadline deadline;
        std::coroutine_handle<> handle{};
        bool timed_out = false;
        bool await_ready() noexcept { return loop.consume(fd, event); } // an edge arrived while nobody waited
        void await_suspend(std::coroutine_handle<> h) { handle = h; loop.watch(*this); }
        bool await_resume() const noexcept { return !timed_out; } // false means the deadline passed
    };

    struct SleepAwaiter {
        EventLoop &loop;
        Deadline deadline;
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> h) { loop.sleepers_.emplace(deadline, h); }
        void await_resume() const noexcept {}
    };

    // Resumed by a call from any thread; see suspend_until().
    struct ExternalAwaiter {
        EventLoop &loop;
        std::function<void(std::function<void()>)> start;
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> h);
        void await_resume() const noexcept {}
    };

    using Sleepers = std::multimap<Deadline, std::coroutine_handle<>>;
    // A timer that can be taken back: resumes h at the deadline unless cancel_wake() is called before that.
    Sleepers::iterator wake_at(Deadline deadline, std::coroutine_handle<> h) { return sleepers_.emplace(deadline, h); }
    void cancel_wake(Sleepers::iterator timer) noexcept { sleepers_.erase(timer); }

    // What one connection has done since the loop last polled. After turn_limit operations it must let the others run.
    struct Budget {
        std::uint64_t poll = 0;
        unsigned used = 0;
    };
    static constexpr unsigned turn_limit = 32;

    struct TurnAwaiter {
        EventLoop &loop;
        Budget &budget;
        bool await_ready() noexcept {
            if (budget.poll != loop.polls_) budget = {loop.polls_, 0};
            return ++budget.used <= turn_limit;
        }
        void await_suspend(std::coroutine_handle<> h) { budget.used = 0; loop.yielded_.push_back(h); }
        void await_resume() const noexcept {}
    };

    EventLoop();
    ~EventLoop();
    EventLoop(const EventLoop &) = delete;
    EventLoop &operator=(const EventLoop &) = delete;

    IoAwaiter readable(int fd, Deadline deadline = no_deadline) noexcept { return {*this, fd, Event::read, deadline}; }
    SleepAwaiter sleep_for(std::chrono::milliseconds duration) noexcept { return {*this, Clock::now() + duration}; } // needs no fd
    IoAwaiter writable(int fd, Deadline deadline = no_deadline) noexcept { return {*this, fd, Event::write, deadline}; }

    TurnAwaiter turn(Budget &budget) noexcept { return {*this, budget}; } // co_await before an operation that may not wait

    // The loop that is running (or spawning) on this thread; throws std::logic_error when there is none.
    static EventLoop &current();

    class Remote; // runs functions on this loop from any thread
    Remote remote() noexcept;

    void resume_later(std::coroutine_handle<> h) { yielded_.push_back(h); } // after the next poll; for coroutines of this loop

    void spawn(Task<> task); // starts the task now and owns it until it finishes
    void run();              // returns on stop() or when nothing is waiting
    void stop() noexcept;
    void forget(int fd) noexcept; // call before closing a watched fd

private:
    struct Inbox { // outlives the loop, so a late completion from another thread is dropped safely
        std::mutex mutex;
        std::vector<std::coroutine_handle<>> ready;
        std::vector<std::function<void()>> calls;
        int wake_fd = -1; // -1 once the loop is gone
    };
    struct Detached;
    using Timers = std::multimap<Deadline, IoAwaiter *>;
    struct Slot {
        IoAwaiter *waiter = nullptr;
        Timers::iterator timer{}; // valid only when timed
        bool timed = false; // kept here because the awaiter may already be destroyed when the slot is released
    };
    struct Watch {
        Slot reader, writer;
        bool registered = false;
        bool read_ready = false, write_ready = false; // edges seen and not yet consumed
        bool read_closed = false, write_closed = false; // peer shutdown or error: stays ready, no new edge will come
    };

    static Detached detach(Task<> task);
    void watch(IoAwaiter &waiter);
    bool consume(int fd, Event event) noexcept;
    IoAwaiter *release(Slot &slot) noexcept;
    int next_timeout() const noexcept;
    void expire();
    void close_fds() noexcept;

    int epoll_fd_ = -1;
    int wake_fd_ = -1;
    std::atomic<bool> stopped_{false};
    std::unordered_map<int, Watch> watches_;
    Timers timers_;
    Sleepers sleepers_;
    std::size_t pending_ = 0;
    std::vector<std::coroutine_handle<>> yielded_; // resumed after the next poll
    std::uint64_t polls_ = 0;
    std::shared_ptr<Inbox> inbox_;
    std::unordered_set<void *> roots_;
};

// A copyable handle that outlives the loop.
class EventLoop::Remote {
public:
    // Queues work for the loop's thread; false when the loop is gone. Work that never runs is destroyed with the loop.
    bool call(std::function<void()> work) const;

private:
    friend class EventLoop;
    explicit Remote(std::shared_ptr<Inbox> inbox) noexcept : inbox_(std::move(inbox)) {}
    std::shared_ptr<Inbox> inbox_;
};

inline EventLoop::Remote EventLoop::remote() noexcept { return Remote{inbox_}; }

// Waits without blocking other tasks, on the loop running this thread: co_await ieum::itda::sleep_for(200ms).
inline EventLoop::SleepAwaiter sleep_for(std::chrono::milliseconds duration) { return EventLoop::current().sleep_for(duration); }

// Suspends the coroutine, calls start(done) and resumes it on this loop once done() is called, from any thread.
// done must be called exactly once; the loop keeps running until then.
inline EventLoop::ExternalAwaiter suspend_until(std::function<void(std::function<void()>)> start) { return {EventLoop::current(), std::move(start)}; }

namespace detail {
template <class T> Task<> block_on_task(Task<T> task, EventLoop &loop, std::optional<T> &value, std::exception_ptr &error) {
    try { value.emplace(co_await std::move(task)); } catch (...) { error = std::current_exception(); }
    loop.stop();
}
inline Task<> block_on_task(Task<> task, EventLoop &loop, std::optional<char> &, std::exception_ptr &error) {
    try { co_await std::move(task); } catch (...) { error = std::current_exception(); }
    loop.stop();
}
} // namespace detail

// Runs a task on a fresh loop until it finishes and returns its result (or rethrows its exception). Blocks the calling thread:
// handy in main() and scripts, e.g. auto response = ieum::itda::block_on(ieum::itda::http::get(url)).
template <class T> T block_on(Task<T> task) {
    EventLoop loop;
    std::optional<std::conditional_t<std::is_void_v<T>, char, T>> value;
    std::exception_ptr error;
    loop.spawn(detail::block_on_task(std::move(task), loop, value, error));
    loop.run();
    if (error) std::rethrow_exception(error);
    if constexpr (!std::is_void_v<T>) return std::move(*value);
}

} // namespace ieum::itda
