#pragma once
#include <coroutine>
#include <cstddef>
#include <exception>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace ieum::itda {

template <class T = void> class Task;
template <class T = void> using Async = Task<T>; // the name used in examples: Async<Response>, Async<>

// Thrown by a wait of a task that was cancelled: an HTTP handler whose time limit passed, or whose HTTP/2 request was reset.
class Cancelled : public std::runtime_error {
public:
    Cancelled() : std::runtime_error("itda: cancelled") {}
};

namespace detail {

// Shared by a task and everything it co_awaits; a spawned task starts without one.
struct CancelState {
    bool cancelled = false;
    void (*interrupt)(void *) = nullptr; // ends the wait that is pending, if one is
    void *waiting = nullptr;

    void arm(void (*end)(void *), void *wait) noexcept { interrupt = end, waiting = wait; }
    void disarm() noexcept { interrupt = nullptr; }
    void cancel() {
        cancelled = true;
        if (auto end = std::exchange(interrupt, nullptr)) end(waiting);
    }
};

void *allocate_frame(std::size_t size); // of a task's coroutine; small ones are reused by the thread
void free_frame(void *frame, std::size_t size) noexcept;

struct PromiseBase {
    static void *operator new(std::size_t size) { return allocate_frame(size); }
    static void operator delete(void *frame, std::size_t size) noexcept { free_frame(frame, size); }

    CancelState *cancel = nullptr;
    std::coroutine_handle<> continuation = std::noop_coroutine();
    std::exception_ptr error;

    struct FinalAwaiter {
        bool await_ready() noexcept { return false; }
        template <class P> std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept { return h.promise().continuation; }
        void await_resume() noexcept {}
    };

    std::suspend_always initial_suspend() noexcept { return {}; }
    FinalAwaiter final_suspend() noexcept { return {}; }
    void unhandled_exception() noexcept { error = std::current_exception(); }
    void rethrow() { if (error) std::rethrow_exception(error); }
};

template <class T> struct Promise : PromiseBase {
    std::optional<T> value;
    Task<T> get_return_object() noexcept;
    template <class U> void return_value(U &&v) { value.emplace(std::forward<U>(v)); }
    T result() { rethrow(); return std::move(*value); }
};

template <> struct Promise<void> : PromiseBase {
    Task<void> get_return_object() noexcept;
    void return_void() noexcept {}
    void result() { rethrow(); }
};

template <class P> CancelState *cancel_of(std::coroutine_handle<P> h) noexcept {
    if constexpr (std::is_base_of_v<PromiseBase, P>) return h.promise().cancel;
    else return nullptr;
}

} // namespace detail

// Lazy coroutine: starts when awaited and resumes the awaiter when done.
template <class T> class [[nodiscard]] Task {
public:
    using promise_type = detail::Promise<T>;
    using Handle = std::coroutine_handle<promise_type>;

    explicit Task(Handle h) noexcept : handle_(h) {}
    // An already finished task that owns no coroutine frame, so returning a value from a plain function costs no allocation.
    template <class U = T> requires(!std::is_void_v<T>) static Task ready(U value) { Task task{Handle{}}; task.ready_.emplace(std::move(value)); return task; }
    Task(Task &&other) noexcept : handle_(std::exchange(other.handle_, {})), ready_(std::move(other.ready_)) {}
    Task &operator=(Task &&) = delete;
    ~Task() { if (handle_) handle_.destroy(); }

    bool await_ready() const noexcept { return !handle_ || handle_.done(); }
    // For a started task that has not finished: who is resumed when it does (std::noop_coroutine() for nobody).
    void resume_on_finish(std::coroutine_handle<> waiter) noexcept { handle_.promise().continuation = waiter; }
    // Resume the child here so synchronous completion never grows the stack, even at -O0 (single-threaded only).
    template <class P> bool await_suspend(std::coroutine_handle<P> caller) noexcept {
        if constexpr (std::is_base_of_v<detail::PromiseBase, P>) handle_.promise().cancel = caller.promise().cancel;
        handle_.resume();
        if (handle_.done()) return false;
        handle_.promise().continuation = caller;
        return true;
    }
    void cancel_with(detail::CancelState *state) noexcept { if (handle_) handle_.promise().cancel = state; } // before it starts
    T await_resume() {
        if constexpr (!std::is_void_v<T>) if (!handle_) return std::move(*ready_);
        return handle_.promise().result();
    }

private:
    struct Empty {};
    Handle handle_;
    [[no_unique_address]] std::conditional_t<std::is_void_v<T>, Empty, std::optional<T>> ready_{};
};

namespace detail {
template <class T> Task<T> Promise<T>::get_return_object() noexcept { return Task<T>{std::coroutine_handle<Promise<T>>::from_promise(*this)}; }
inline Task<void> Promise<void>::get_return_object() noexcept { return Task<void>{std::coroutine_handle<Promise<void>>::from_promise(*this)}; }
} // namespace detail

} // namespace ieum::itda
