#pragma once
#include "ieum/itda/event_loop.hpp"
#include "ieum/itda/task.hpp"
#include <coroutine>
#include <optional>
#include <vector>

// Ways for a coroutine to wait on other coroutines, shared by the HTTP/1.1, HTTP/2 and WebSocket code.
namespace ieum::itda::http::detail {

// Coroutines waiting for a change; they check their condition again when resumed.
struct Signal {
    std::vector<std::coroutine_handle<>> waiters{};
    struct Awaiter {
        Signal &signal;
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<> h) { signal.waiters.push_back(h); }
        void await_resume() const noexcept {}
    };
    Awaiter wait() noexcept { return {*this}; }
    void notify(EventLoop &loop) {
        for (const auto h : waiters) loop.resume_later(h);
        waiters.clear();
    }
};

// Runs the task until it first waits.
template <class T> struct Start {
    Task<T> &task;
    bool await_ready() const noexcept { return false; }
    bool await_suspend(std::coroutine_handle<>) noexcept { task.await_suspend(std::noop_coroutine()); return false; }
    void await_resume() const noexcept {}
};
template <class T> Start(Task<T> &) -> Start<T>;

// Waits until a started task finishes; its result or exception is dropped.
template <class T> struct Joined {
    Task<T> &task;
    bool await_ready() const noexcept { return task.await_ready(); }
    void await_suspend(std::coroutine_handle<> h) noexcept { task.resume_on_finish(h); }
    void await_resume() const noexcept {}
};
template <class T> Joined(Task<T> &) -> Joined<T>;

// Waits until a started task finishes or the deadline passes.
template <class T> struct Within {
    EventLoop &loop;
    Task<T> &task;
    Deadline deadline;
    std::optional<EventLoop::Sleepers::iterator> timer{};

    bool await_ready() const noexcept { return task.await_ready(); }
    void await_suspend(std::coroutine_handle<> h) {
        task.resume_on_finish(h);
        timer = loop.wake_at(deadline, h);
    }
    void await_resume() noexcept {
        if (!timer) return;
        if (task.await_ready()) loop.cancel_wake(*timer);
        else task.resume_on_finish(std::noop_coroutine()); // the timer fired
    }
};
template <class T> Within(EventLoop &, Task<T> &, Deadline) -> Within<T>;

// Starts the task and waits until it finishes or the deadline passes; false means it is still running.
template <class T> struct TimeLimit {
    EventLoop &loop;
    Task<T> &task;
    Deadline deadline;
    std::optional<EventLoop::Sleepers::iterator> timer{};

    bool await_ready() const noexcept { return false; }
    bool await_suspend(std::coroutine_handle<> h) {
        if (!task.await_suspend(h)) return false; // finished without suspending, so no timer
        timer = loop.wake_at(deadline, h);
        return true;
    }
    bool await_resume() noexcept {
        if (!task.await_ready()) { task.resume_on_finish(std::noop_coroutine()); return false; } // the timer fired
        if (timer) loop.cancel_wake(*timer);
        return true;
    }
};
template <class T> TimeLimit(EventLoop &, Task<T> &, Deadline) -> TimeLimit<T>;

} // namespace ieum::itda::http::detail
