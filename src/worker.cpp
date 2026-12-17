#include "worker_internal.hpp"
#include "affinity_internal.hpp"
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <algorithm>
#include <sys/eventfd.h>
#include <sys/uio.h>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace ieum::itda::detail {

namespace {

struct Job {
    std::function<void()> work;
    int done_fd;
    std::atomic<bool> done{false};
    Job(std::function<void()> work, int fd) noexcept : work(std::move(work)), done_fd(fd) {}
    Job(const Job &) = delete;
    ~Job() { ::close(done_fd); }
};

struct Queue {
    static constexpr int max_threads = 4;
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<std::shared_ptr<Job>> jobs;
    int threads = 0, idle = 0;

    void add(std::shared_ptr<Job> job) {
        const std::lock_guard lock(mutex);
        jobs.push_back(std::move(job));
        if (idle == 0 && threads < max_threads) {
            std::thread([this] { run(); }).detach();
            ++threads;
        }
        ready.notify_one();
    }
    void run() {
        unpin_helper();
        std::unique_lock lock(mutex);
        while (true) {
            ++idle;
            ready.wait(lock, [this] { return !jobs.empty(); });
            --idle;
            const auto job = std::move(jobs.front());
            jobs.pop_front();
            lock.unlock();
            job->work();
            job->work = nullptr;
            job->done.store(true, std::memory_order_release);
            const std::uint64_t one = 1;
            [[maybe_unused]] const auto n = ::write(job->done_fd, &one, sizeof one);
            lock.lock();
        }
    }
};

// Never destroyed: a thread may still be in a blocking call when the program ends.
Queue &queue(Lane lane) {
    static Queue *const shared = new Queue[3];
    return shared[static_cast<int>(lane)];
}

} // namespace

Task<bool> run_aside(std::function<void()> work, Deadline deadline, Lane lane) {
    const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (fd < 0) throw std::system_error(errno, std::system_category(), "eventfd");
    const auto job = std::make_shared<Job>(std::move(work), fd);
    EventLoop &loop = EventLoop::current();
    struct Watched { EventLoop &loop; int fd; ~Watched() { loop.forget(fd); } } watched{loop, fd}; // before the job closes it
    queue(lane).add(job);
    while (!job->done.load(std::memory_order_acquire))
        if (!co_await loop.readable(fd, deadline)) co_return false;
    co_return true;
}

Task<> warm_file(int fd, off_t at, std::size_t count) {
    const auto cached = [fd](off_t offset) {
        char byte;
        const iovec into{&byte, 1};
        return ::preadv2(fd, &into, 1, offset, RWF_NOWAIT) >= 0 || errno != EAGAIN;
    };
    if (!count || (cached(at) && cached(at + static_cast<off_t>(count) - 1))) co_return;
    const int copy = ::dup(fd); // the response may be given up while the thread still reads
    if (copy < 0) co_return;
    co_await run_aside([copy, at, count] {
        char buffer[16 * 1024];
        for (std::size_t done = 0; done < count;) {
            const auto n = ::pread(copy, buffer, std::min(sizeof buffer, count - done), at + static_cast<off_t>(done));
            if (n <= 0) break;
            done += static_cast<std::size_t>(n);
        }
        ::close(copy);
    });
}

} // namespace ieum::itda::detail
