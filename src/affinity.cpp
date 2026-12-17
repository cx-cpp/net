#include "affinity_internal.hpp"
#include "ieum/itda/event_loop.hpp"
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <system_error>

namespace ieum::itda {

namespace {
std::mutex g_mutex;
cpu_set_t g_before; // what the first pinned thread was allowed until then
bool g_pinned = false;
} // namespace

void pin_thread(int cpu) {
    cpu_set_t before, one;
    CPU_ZERO(&one);
    if (cpu < 0 || cpu >= CPU_SETSIZE) throw std::system_error(std::make_error_code(std::errc::invalid_argument), "pin_thread");
    CPU_SET(cpu, &one);
    const std::lock_guard lock(g_mutex);
    int error = ::pthread_getaffinity_np(::pthread_self(), sizeof before, &before);
    if (!error) error = ::pthread_setaffinity_np(::pthread_self(), sizeof one, &one);
    if (error) throw std::system_error(error, std::system_category(), "pin_thread");
    if (!g_pinned) g_before = before, g_pinned = true;
}

void detail::unpin_helper() noexcept {
    const std::lock_guard lock(g_mutex);
    if (g_pinned) ::pthread_setaffinity_np(::pthread_self(), sizeof g_before, &g_before);
}

} // namespace ieum::itda
