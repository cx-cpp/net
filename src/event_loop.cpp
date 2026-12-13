#include "ieum/itda/event_loop.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <stdexcept>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace ieum::itda {

namespace {
[[noreturn]] void fail(const char *what) { throw std::system_error(errno, std::system_category(), what); }
} // namespace

// Root coroutine that frees itself and removes itself from the loop.
struct EventLoop::Detached {
    struct promise_type {
        EventLoop *loop = nullptr;
        Detached get_return_object() noexcept { return {std::coroutine_handle<promise_type>::from_promise(*this)}; }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { std::terminate(); }
        ~promise_type() { if (loop) loop->roots_.erase(std::coroutine_handle<promise_type>::from_promise(*this).address()); }
    };
    std::coroutine_handle<promise_type> handle;
};

EventLoop::Detached EventLoop::detach(Task<> task) {
    try { co_await task; }
    catch (const std::exception &e) { std::fprintf(stderr, "itda: task failed: %s\n", e.what()); }
    catch (...) { std::fprintf(stderr, "itda: task failed with unknown exception\n"); }
}

EventLoop::EventLoop() {
    epoll_fd_ = ::epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd_ < 0) fail("epoll_create1");
    wake_fd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    epoll_event ev{.events = EPOLLIN, .data = {.fd = wake_fd_}};
    if (wake_fd_ < 0 || ::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, wake_fd_, &ev) < 0) { close_fds(); fail("eventfd"); }
    inbox_ = std::make_shared<Inbox>();
    inbox_->wake_fd = wake_fd_;
}

EventLoop::~EventLoop() {
    while (!roots_.empty()) std::coroutine_handle<>::from_address(*roots_.begin()).destroy();
    std::vector<std::function<void()>> dropped; // destroyed outside the lock
    { const std::lock_guard lock(inbox_->mutex); inbox_->wake_fd = -1; dropped.swap(inbox_->calls); } // before the fd is closed and reused
    close_fds();
}

void EventLoop::close_fds() noexcept {
    if (wake_fd_ >= 0) ::close(wake_fd_);
    if (epoll_fd_ >= 0) ::close(epoll_fd_);
}

namespace {
thread_local EventLoop *t_current = nullptr;
struct CurrentGuard { // makes a loop current for the duration of a scope
    EventLoop *previous;
    explicit CurrentGuard(EventLoop *loop) noexcept : previous(std::exchange(t_current, loop)) {}
    ~CurrentGuard() { t_current = previous; }
};
} // namespace

EventLoop &EventLoop::current() {
    if (!t_current) throw std::logic_error("itda: no EventLoop is running on this thread");
    return *t_current;
}

void EventLoop::spawn(Task<> task) {
    const CurrentGuard guard(this);
    auto handle = detach(std::move(task)).handle;
    handle.promise().loop = this;
    roots_.insert(handle.address());
    handle.resume();
}

void EventLoop::ExternalAwaiter::suspend(std::coroutine_handle<> h) {
    EventLoop &owner = loop; // start() may finish on another thread before it returns
    ++owner.pending_;
    try {
        start([inbox = owner.inbox_, h] {
            const std::lock_guard lock(inbox->mutex);
            if (inbox->wake_fd < 0) return;
            inbox->ready.push_back(h);
            const std::uint64_t one = 1;
            [[maybe_unused]] auto n = ::write(inbox->wake_fd, &one, sizeof one);
        });
    } catch (...) { --owner.pending_; throw; }
}

bool EventLoop::Remote::call(std::function<void()> work) const {
    const std::lock_guard lock(inbox_->mutex);
    if (inbox_->wake_fd < 0) return false;
    inbox_->calls.push_back(std::move(work));
    const std::uint64_t one = 1;
    [[maybe_unused]] auto n = ::write(inbox_->wake_fd, &one, sizeof one);
    return true;
}

void EventLoop::watch(IoAwaiter &waiter) {
    Watch &w = watches_[waiter.fd];
    Slot &slot = waiter.event == Event::read ? w.reader : w.writer;
    if (slot.waiter) throw std::logic_error("itda: fd already awaited for this event");
    slot.timed = waiter.deadline != no_deadline;
    if (slot.timed) slot.timer = timers_.emplace(waiter.deadline, &waiter);
    slot.waiter = &waiter;
    ++pending_;
    if (!w.registered) {
        epoll_event ev{.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET, .data = {.fd = waiter.fd}};
        if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, waiter.fd, &ev) < 0) { const int error = errno; release(slot); throw std::system_error(error, std::system_category(), "epoll_ctl"); }
        w.registered = true;
    }
}

EventLoop::IoAwaiter *EventLoop::release(Slot &slot) noexcept {
    IoAwaiter *waiter = std::exchange(slot.waiter, nullptr);
    if (!waiter) return nullptr;
    if (std::exchange(slot.timed, false)) timers_.erase(slot.timer);
    --pending_;
    return waiter;
}

bool EventLoop::consume(int fd, Event event) noexcept {
    auto it = watches_.find(fd);
    if (it == watches_.end()) return false;
    Watch &w = it->second;
    return event == Event::read ? w.read_closed || std::exchange(w.read_ready, false) : w.write_closed || std::exchange(w.write_ready, false);
}

void EventLoop::unwatch(int fd, Event event) noexcept {
    if (auto it = watches_.find(fd); it != watches_.end()) release(event == Event::read ? it->second.reader : it->second.writer);
}

void EventLoop::forget(int fd) noexcept {
    if (auto it = watches_.find(fd); it != watches_.end()) {
        if (it->second.registered) ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
        release(it->second.reader);
        release(it->second.writer);
        watches_.erase(it);
    }
}

int EventLoop::next_timeout() const noexcept {
    if (timers_.empty() && sleepers_.empty()) return -1;
    const auto first = std::min(timers_.empty() ? no_deadline : timers_.begin()->first, sleepers_.empty() ? no_deadline : sleepers_.begin()->first);
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(first - Clock::now()).count();
    return static_cast<int>(std::clamp<decltype(left)>(left, 0, INT_MAX));
}

void EventLoop::expire() {
    const auto now = Clock::now();
    while (!timers_.empty() && timers_.begin()->first <= now) {
        IoAwaiter *waiter = timers_.begin()->second;
        Watch &w = watches_.at(waiter->fd);
        release(waiter->event == Event::read ? w.reader : w.writer);
        waiter->timed_out = true;
        waiter->handle.resume();
    }
    while (!sleepers_.empty() && sleepers_.begin()->first <= now) {
        const auto handle = sleepers_.begin()->second;
        sleepers_.erase(sleepers_.begin());
        handle.resume();
    }
}

void EventLoop::stop() noexcept {
    stopped_ = true;
    const std::uint64_t one = 1;
    [[maybe_unused]] auto n = ::write(wake_fd_, &one, sizeof one);
}

void EventLoop::run() {
    const CurrentGuard guard(this);
    std::array<epoll_event, 64> events;
    std::vector<std::coroutine_handle<>> turns;
    while (!stopped_ && (pending_ > 0 || !sleepers_.empty() || !yielded_.empty())) {
        turns.clear();
        turns.swap(yielded_); // those that yield from here on wait for the poll after this one
        const int count = ::epoll_wait(epoll_fd_, events.data(), static_cast<int>(events.size()), turns.empty() ? next_timeout() : 0);
        if (count < 0 && errno != EINTR) fail("epoll_wait");
        for (int i = 0; i < count; ++i) {
            const int fd = events[i].data.fd;
            const std::uint32_t got = events[i].events;
            if (fd == wake_fd_) {
                std::uint64_t value;
                [[maybe_unused]] auto n = ::read(wake_fd_, &value, sizeof value);
                std::vector<std::coroutine_handle<>> ready;
                std::vector<std::function<void()>> calls;
                { const std::lock_guard lock(inbox_->mutex); ready.swap(inbox_->ready); calls.swap(inbox_->calls); }
                for (const auto handle : ready) { --pending_; handle.resume(); }
                for (const auto &work : calls) work();
                continue;
            }
            auto it = watches_.find(fd);
            if (it == watches_.end()) continue;
            Watch &w = it->second;
            const bool broken = got & (EPOLLERR | EPOLLHUP);
            if (broken || (got & EPOLLRDHUP)) w.read_closed = true;
            if (broken) w.write_closed = true;
            if (broken || (got & (EPOLLIN | EPOLLRDHUP))) w.read_ready = true;
            if (broken || (got & EPOLLOUT)) w.write_ready = true;
            IoAwaiter *reader = w.read_ready ? release(w.reader) : nullptr;
            IoAwaiter *writer = w.write_ready ? release(w.writer) : nullptr;
            if (reader) w.read_ready = false;
            if (writer) w.write_ready = false;
            // resume() may invalidate w and either awaiter, so copy the handles first
            const auto first = reader ? reader->handle : std::coroutine_handle<>{};
            const auto second = writer ? writer->handle : std::coroutine_handle<>{};
            if (first) first.resume();
            if (second) second.resume();
        }
        ++polls_;
        expire();
        for (const auto handle : turns) handle.resume();
    }
    stopped_ = false;
}

} // namespace ieum::itda
