#pragma once
#include <coroutine>
#include <exception>
#include <optional>
#include <type_traits>
#include <utility>

namespace ieum::itda {

template <class T = void> class Task;
template <class T = void> using Async = Task<T>; // the name used in examples: Async<Response>, Async<>

namespace detail {

struct PromiseBase {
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
    bool await_suspend(std::coroutine_handle<> caller) noexcept {
        handle_.resume();
        if (handle_.done()) return false;
        handle_.promise().continuation = caller;
        return true;
    }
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
