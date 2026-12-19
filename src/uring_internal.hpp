#pragma once
#include "ieum/net/event_loop.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <deque>
#include <linux/io_uring.h>
#include <linux/time_types.h>
#include <memory>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>
#include <vector>

// The io_uring side of EventLoop (IEUM_NET_IOURING): the kernel interface and the recv and send operations. No liburing.
namespace ieum::net::detail {

// One recv or send in flight. The kernel uses the buffer until the operation is done, so it is never left behind:
// a deadline, a cancellation and the destructor all cancel it and wait for the kernel to let go.
struct RingOp {
    EventLoop &loop;
    int fd;
    EventLoop::Event side; // write: send, read: recv
    void *data;
    std::size_t size;
    Deadline deadline;
    int flags = 0;          // of send(2)
    bool poll_first = false; // nothing is there yet: do not try before waiting
    std::coroutine_handle<> handle{};
    std::multimap<Deadline, RingOp *>::iterator timer{};
    int result = -ECANCELED; // what recv or send returned, or -errno
    bool active = false;     // started and not taken back
    bool done = false;       // the kernel is finished with the buffer
    bool timed_out = false;
    CancelState *cancel = nullptr;

    bool await_ready() const noexcept { return false; }
    template <class P> bool await_suspend(std::coroutine_handle<P> h) {
        cancel = cancel_of(h);
        if (cancel && cancel->cancelled) return false;
        handle = h;
        start();
        if (cancel) cancel->arm([](void *self) { static_cast<RingOp *>(self)->interrupt(); }, this);
        return true;
    }
    int await_resume() const { // what was already transferred is handed over even when the task was cancelled
        if (cancel) {
            cancel->disarm();
            if (cancel->cancelled && result <= 0) throw Cancelled();
        }
        return result;
    }
    void start();
    void interrupt();
    ~RingOp();
};

// A submission and completion queue shared with the kernel.
class Ring {
public:
    static constexpr std::uint64_t ignored = 0, poll_tag = 1; // other user_data values are a RingOp

    std::deque<RingOp *> completed; // done, not yet resumed
    bool poll_armed = false;        // waiting for the epoll fd
    bool poll_fired = false;

    // Null when the kernel has no io_uring or does not allow it (io_uring_disabled, a seccomp filter): the loop then uses epoll.
    static std::unique_ptr<Ring> make() noexcept {
        if (auto *kept = spares(); kept && !kept->empty()) {
            auto ring = std::move(kept->back());
            kept->pop_back();
            return ring;
        }
        std::unique_ptr<Ring> ring(new Ring);
        return ring->open(IORING_SETUP_COOP_TASKRUN) ? std::move(ring) : nullptr; // the flag also means Linux 5.19: POLL_FIRST
    }

    // Keeps the ring of a finished loop for the next one on this thread. Closing one makes the kernel signal the thread that
    // made it some time later, and a blocking call of the program there, a recv with a timeout for one, then fails with EINTR.
    // All operations must be over; the wait for the epoll fd is cancelled here.
    static void keep(std::unique_ptr<Ring> ring) noexcept {
        try {
            if (ring->poll_armed) {
                io_uring_sqe *sqe = ring->entry();
                sqe->opcode = IORING_OP_ASYNC_CANCEL;
                sqe->addr = poll_tag;
                sqe->user_data = ignored;
                do {
                    ring->enter(1, nullptr);
                    ring->reap();
                } while (ring->poll_armed);
            }
            ring->poll_fired = false;
            if (auto *kept = spares()) kept->push_back(std::move(ring));
        } catch (...) {} // then it is closed
    }
    Ring(const Ring &) = delete;
    ~Ring() { close(); }

    // The next free entry, zeroed; the queued ones are submitted first when there is none.
    io_uring_sqe *entry() {
        while (tail_ - load(sq_head_) >= sq_entries_) enter(0, nullptr), reap(); // taking what is done keeps the completion queue from overflowing
        io_uring_sqe *sqe = &sqes_[tail_++ & sq_mask_];
        *sqe = {};
        return sqe;
    }

    // Submits what is queued and waits for wait completions, or until the time is up.
    void enter(unsigned wait, const __kernel_timespec *timeout) {
        store(sq_tail_, tail_);
        io_uring_getevents_arg arg{};
        unsigned flags = IORING_ENTER_GETEVENTS;
        if (timeout) arg.ts = reinterpret_cast<std::uintptr_t>(timeout), flags |= IORING_ENTER_EXT_ARG;
        const long got = ::syscall(__NR_io_uring_enter, fd_, tail_ - load(sq_head_), wait, flags, timeout ? &arg : nullptr, timeout ? sizeof arg : 0);
        if (got < 0 && errno != EINTR && errno != ETIME && errno != EBUSY && errno != EAGAIN) throw std::system_error(errno, std::system_category(), "io_uring_enter");
    }

    // Takes what has completed: operations are marked done and queued in completed.
    void reap() {
        unsigned head = *cq_head_;
        for (const unsigned tail = load(cq_tail_); head != tail; ++head) {
            const io_uring_cqe &cqe = cqes_[head & cq_mask_];
            if (cqe.user_data == poll_tag) poll_armed = false, poll_fired = true;
            else if (cqe.user_data != ignored) {
                auto *op = reinterpret_cast<RingOp *>(cqe.user_data);
                op->result = cqe.res, op->done = true;
                completed.push_back(op);
            }
        }
        store(cq_head_, head);
    }

    // Ends an operation now. It may have finished first, and then keeps its result.
    void cancel_now(RingOp &op) {
        reap();
        if (!op.done) {
            io_uring_sqe *sqe = entry();
            sqe->opcode = IORING_OP_ASYNC_CANCEL;
            sqe->addr = reinterpret_cast<std::uintptr_t>(&op);
            sqe->user_data = ignored;
            do {
                enter(1, nullptr);
                reap();
            } while (!op.done);
        }
        std::erase(completed, &op);
    }

private:
    Ring() = default;

    // The rings kept by this thread; null once the thread is ending.
    static std::vector<std::unique_ptr<Ring>> *spares() noexcept {
        static thread_local bool gone = false;
        struct Spares {
            std::vector<std::unique_ptr<Ring>> rings;
            ~Spares() { gone = true; }
        };
        if (gone) return nullptr;
        static thread_local Spares spares;
        return &spares.rings;
    }

    static unsigned load(const unsigned *at) noexcept { return __atomic_load_n(at, __ATOMIC_ACQUIRE); }
    static void store(unsigned *at, unsigned value) noexcept { __atomic_store_n(at, value, __ATOMIC_RELEASE); }

    bool open(unsigned setup) noexcept {
        io_uring_params params{};
        params.flags = setup | IORING_SETUP_CQSIZE;
        params.cq_entries = 4096;
        fd_ = static_cast<int>(::syscall(__NR_io_uring_setup, 256, &params));
        if (fd_ < 0) return false;
        constexpr unsigned needed = IORING_FEAT_SINGLE_MMAP | IORING_FEAT_NODROP | IORING_FEAT_EXT_ARG;
        if ((params.features & needed) != needed) return close();
        ring_size_ = std::max<std::size_t>(params.sq_off.array + params.sq_entries * sizeof(unsigned), params.cq_off.cqes + params.cq_entries * sizeof(io_uring_cqe));
        sqes_size_ = params.sq_entries * sizeof(io_uring_sqe);
        ring_ = ::mmap(nullptr, ring_size_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd_, IORING_OFF_SQ_RING);
        void *const sqes = ::mmap(nullptr, sqes_size_, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd_, IORING_OFF_SQES);
        if (ring_ == MAP_FAILED) ring_ = nullptr;
        if (sqes != MAP_FAILED) sqes_ = static_cast<io_uring_sqe *>(sqes);
        if (!ring_ || !sqes_) return close();
        const auto at = [this](unsigned offset) { return reinterpret_cast<unsigned *>(static_cast<char *>(ring_) + offset); };
        sq_head_ = at(params.sq_off.head), sq_tail_ = at(params.sq_off.tail), cq_head_ = at(params.cq_off.head), cq_tail_ = at(params.cq_off.tail);
        sq_mask_ = *at(params.sq_off.ring_mask), cq_mask_ = *at(params.cq_off.ring_mask), sq_entries_ = params.sq_entries;
        cqes_ = reinterpret_cast<io_uring_cqe *>(at(params.cq_off.cqes));
        unsigned *const array = at(params.sq_off.array);
        for (unsigned i = 0; i < params.sq_entries; ++i) array[i] = i; // entry i is always in slot i
        tail_ = *sq_tail_;
        return true;
    }

    bool close() noexcept {
        if (sqes_) ::munmap(sqes_, sqes_size_);
        if (ring_) ::munmap(ring_, ring_size_);
        if (fd_ >= 0) ::close(fd_);
        sqes_ = nullptr, ring_ = nullptr, fd_ = -1;
        return false;
    }

    int fd_ = -1;
    void *ring_ = nullptr;
    std::size_t ring_size_ = 0, sqes_size_ = 0;
    io_uring_sqe *sqes_ = nullptr;
    io_uring_cqe *cqes_ = nullptr;
    unsigned *sq_head_ = nullptr, *sq_tail_ = nullptr, *cq_head_ = nullptr, *cq_tail_ = nullptr;
    unsigned sq_mask_ = 0, cq_mask_ = 0, sq_entries_ = 0, tail_ = 0;
};

} // namespace ieum::net::detail
