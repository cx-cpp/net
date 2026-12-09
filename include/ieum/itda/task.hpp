#pragma once
#include <coroutine>
#include <cstddef>
#include <exception>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace ieum::itda {

template <class T = void> class Task;

namespace detail {

// Coroutine frames are small and short-lived but allocated for every awaited operation, so each thread recycles them in per-size free lists.
// Sanitizer builds skip the pool so that AddressSanitizer still sees every frame as a separate allocation and catches use-after-free.
#if defined(__SANITIZE_ADDRESS__)
#define IEUM_ITDA_NO_FRAME_POOL
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define IEUM_ITDA_NO_FRAME_POOL
#endif
#endif

class FramePool {
public:
    static void *allocate(std::size_t size) {
#ifdef IEUM_ITDA_NO_FRAME_POOL
        return ::operator new(size);
#else
        const auto index = class_of(size);
        if (index < classes && !exited()) {
            auto &pool = local();
            if (Node *node = pool.free_[index]) {
                pool.free_[index] = node->next;
                --pool.cached_[index];
                return node;
            }
        }
        return ::operator new(index < classes ? (index + 1) * granule : size);
#endif
    }

    static void deallocate(void *frame, std::size_t size) noexcept {
#ifdef IEUM_ITDA_NO_FRAME_POOL
        (void)size;
        ::operator delete(frame);
#else
        const auto index = class_of(size);
        if (index < classes && !exited()) {
            auto &pool = local();
            if (pool.cached_[index] < max_cached) {
                auto *node = static_cast<Node *>(frame);
                node->next = pool.free_[index];
                pool.free_[index] = node;
                ++pool.cached_[index];
                return;
            }
        }
        ::operator delete(frame);
#endif
    }

private:
    static constexpr std::size_t granule = 64, classes = 16, max_cached = 64; // frames up to 1 KiB, at most 64 kept per size
    struct Node { Node *next; };
    static constexpr std::size_t class_of(std::size_t size) noexcept { return (size + granule - 1) / granule - 1; }
    static FramePool &local() noexcept { thread_local FramePool pool; return pool; }
    static bool &exited() noexcept { static thread_local bool flag = false; return flag; } // trivially destructible, so safe to read after the pool is gone
    FramePool() = default;
    ~FramePool() {
        exited() = true; // frames freed while the thread is exiting go straight to the heap
        for (auto *list : free_) while (list) { Node *next = list->next; ::operator delete(list); list = next; }
    }
    Node *free_[classes] = {};
    std::size_t cached_[classes] = {};
};

struct PromiseBase {
    static void *operator new(std::size_t size) { return FramePool::allocate(size); }
    static void operator delete(void *frame, std::size_t size) noexcept { FramePool::deallocate(frame, size); }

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

    bool await_ready() const noexcept { return !handle_; }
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
