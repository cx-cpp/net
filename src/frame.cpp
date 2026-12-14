#include "ieum/itda/task.hpp"
#include <algorithm>
#include <new>
#if __has_include(<sanitizer/asan_interface.h>)
#include <sanitizer/asan_interface.h> // the macros do nothing without ASan
#else
#define ASAN_POISON_MEMORY_REGION(p, n) ((void)(p), (void)(n))
#define ASAN_UNPOISON_MEMORY_REGION(p, n) ((void)(p), (void)(n))
#endif

// Freed coroutine frames are kept by the thread and reused, so that a request costs no heap call for them.
namespace ieum::itda::detail {
namespace {

// Frames up to 5 KiB (a read buffer of 4 KiB fits); of each size at most 32 frames or 32 KiB.
constexpr std::size_t step = 64, classes = 80;
constexpr unsigned kept(std::size_t at) { return static_cast<unsigned>(std::min<std::size_t>(32, 32 * 1024 / ((at + 1) * step))); }

// The pointers are kept here and not in the free blocks: LeakSanitizer does not follow a pointer inside poisoned memory.
// Trivially destructible, so that a frame freed while the thread ends can still look.
struct Cache {
    void *block[classes][32];
    unsigned count[classes];
    bool closed;
};
thread_local constinit Cache cache{};

void *take(std::size_t at) noexcept {
    void *const p = cache.block[at][--cache.count[at]];
    ASAN_UNPOISON_MEMORY_REGION(p, (at + 1) * step);
    return p;
}

// Returns the kept blocks to the heap when the thread ends.
struct Drain {
    ~Drain() {
        cache.closed = true;
        for (std::size_t at = 0; at < classes; ++at)
            while (cache.count[at]) ::operator delete(take(at));
    }
};

} // namespace

void *allocate_frame(std::size_t size) {
    const std::size_t at = (size - 1) / step;
    if (at >= classes) return ::operator new(size);
    void *const p = cache.count[at] ? take(at) : ::operator new((at + 1) * step);
    ASAN_POISON_MEMORY_REGION(static_cast<char *>(p) + size, (at + 1) * step - size); // an overrun into the rounding is still caught
    return p;
}

void free_frame(void *p, std::size_t size) noexcept {
    const std::size_t at = (size - 1) / step;
    if (at < classes) {
        ASAN_UNPOISON_MEMORY_REGION(p, (at + 1) * step);
        if (!cache.closed && cache.count[at] < kept(at)) {
            static thread_local Drain drain;
            cache.block[at][cache.count[at]++] = p;
            ASAN_POISON_MEMORY_REGION(p, (at + 1) * step);
            return;
        }
    }
    ::operator delete(p);
}

} // namespace ieum::itda::detail
