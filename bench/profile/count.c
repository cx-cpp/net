// LD_PRELOAD helper for one single-threaded server: counts libc socket/epoll/allocation calls and samples the program counter.
//   SIGUSR1: write the counters to $COUNT_OUT (absolute values; diff two dumps)
//   SIGUSR2: start sampling (1 ms of CPU time, user + kernel); the next SIGUSR2 stops it and writes the samples to $PROF_OUT
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

extern void *__libc_malloc(size_t), *__libc_calloc(size_t, size_t), *__libc_realloc(void *, size_t), *__libc_memalign(size_t, size_t);

#define CALLS(X) X(recv) X(recvfrom) X(recvmsg) X(read) X(send) X(sendto) X(sendmsg) X(write) X(writev) X(epoll_wait) X(epoll_pwait) X(epoll_ctl) X(accept) X(accept4) X(setsockopt) X(fcntl) X(close) X(shutdown) X(timerfd_settime) X(clock_gettime) X(malloc) X(calloc) X(realloc) X(posix_memalign)
#define ENUM(name) C_##name,
enum { CALLS(ENUM) C_COUNT };
#define NAME(name) #name,
static const char *names[] = {CALLS(NAME)};
static atomic_ulong counts[C_COUNT];
#define MAX_SIZE 4096
static atomic_ulong sizes[MAX_SIZE + 2]; // allocation sizes: sizes[n] for n <= MAX_SIZE, the last slot for anything bigger
static inline void note_size(size_t n) { atomic_fetch_add_explicit(&sizes[n <= MAX_SIZE ? n : MAX_SIZE + 1], 1, memory_order_relaxed); }
#define BUMP(name) atomic_fetch_add_explicit(&counts[C_##name], 1, memory_order_relaxed)

#define REAL(name) static __typeof__(&name) real_##name; if (!real_##name) real_##name = dlsym(RTLD_NEXT, #name)

ssize_t recv(int fd, void *b, size_t n, int f) { REAL(recv); BUMP(recv); return real_recv(fd, b, n, f); }
ssize_t recvfrom(int fd, void *b, size_t n, int f, struct sockaddr *a, socklen_t *l) { REAL(recvfrom); BUMP(recvfrom); return real_recvfrom(fd, b, n, f, a, l); }
ssize_t recvmsg(int fd, struct msghdr *m, int f) { REAL(recvmsg); BUMP(recvmsg); return real_recvmsg(fd, m, f); }
ssize_t read(int fd, void *b, size_t n) { REAL(read); BUMP(read); return real_read(fd, b, n); }
ssize_t send(int fd, const void *b, size_t n, int f) { REAL(send); BUMP(send); return real_send(fd, b, n, f); }
ssize_t sendto(int fd, const void *b, size_t n, int f, const struct sockaddr *a, socklen_t l) { REAL(sendto); BUMP(sendto); return real_sendto(fd, b, n, f, a, l); }
ssize_t sendmsg(int fd, const struct msghdr *m, int f) { REAL(sendmsg); BUMP(sendmsg); return real_sendmsg(fd, m, f); }
ssize_t write(int fd, const void *b, size_t n) { REAL(write); BUMP(write); return real_write(fd, b, n); }
ssize_t writev(int fd, const struct iovec *v, int c) { REAL(writev); BUMP(writev); return real_writev(fd, v, c); }
int epoll_wait(int e, struct epoll_event *ev, int m, int t) { REAL(epoll_wait); BUMP(epoll_wait); return real_epoll_wait(e, ev, m, t); }
int epoll_pwait(int e, struct epoll_event *ev, int m, int t, const sigset_t *s) { REAL(epoll_pwait); BUMP(epoll_pwait); return real_epoll_pwait(e, ev, m, t, s); }
int epoll_ctl(int e, int op, int fd, struct epoll_event *ev) { REAL(epoll_ctl); BUMP(epoll_ctl); return real_epoll_ctl(e, op, fd, ev); }
int accept(int fd, struct sockaddr *a, socklen_t *l) { REAL(accept); BUMP(accept); return real_accept(fd, a, l); }
int accept4(int fd, struct sockaddr *a, socklen_t *l, int f) { REAL(accept4); BUMP(accept4); return real_accept4(fd, a, l, f); }
int setsockopt(int fd, int lv, int o, const void *v, socklen_t l) { REAL(setsockopt); BUMP(setsockopt); return real_setsockopt(fd, lv, o, v, l); }
int close(int fd) { REAL(close); BUMP(close); return real_close(fd); }
int shutdown(int fd, int how) { REAL(shutdown); BUMP(shutdown); return real_shutdown(fd, how); }
int timerfd_settime(int fd, int f, const struct itimerspec *n, struct itimerspec *o) { static int (*real)(int, int, const struct itimerspec *, struct itimerspec *); if (!real) real = dlsym(RTLD_NEXT, "timerfd_settime"); BUMP(timerfd_settime); return real(fd, f, n, o); }
int clock_gettime(clockid_t c, struct timespec *t) { REAL(clock_gettime); BUMP(clock_gettime); return real_clock_gettime(c, t); }
int fcntl(int fd, int cmd, ...) { REAL(fcntl); BUMP(fcntl); va_list ap; va_start(ap, cmd); long arg = va_arg(ap, long); va_end(ap); return real_fcntl(fd, cmd, arg); }
void *malloc(size_t n) { BUMP(malloc); note_size(n); return __libc_malloc(n); }
void *calloc(size_t a, size_t b) { BUMP(calloc); note_size(a * b); return __libc_calloc(a, b); }
void *realloc(void *p, size_t n) { BUMP(realloc); note_size(n); return __libc_realloc(p, n); }
int posix_memalign(void **out, size_t al, size_t n) { BUMP(posix_memalign); note_size(n); void *p = __libc_memalign(al, n); if (!p) return 12; *out = p; return 0; }

static void dump_counts(int) {
    const char *path = getenv("COUNT_OUT");
    if (!path) return;
    static char text[1 << 16];
    int len = 0;
    for (int i = 0; i < C_COUNT; ++i) len += snprintf(text + len, sizeof text - len, "%s %lu\n", names[i], atomic_load(&counts[i]));
    for (int n = 0; n <= MAX_SIZE; ++n) if (atomic_load(&sizes[n])) len += snprintf(text + len, sizeof text - len, "size_%d %lu\n", n, atomic_load(&sizes[n]));
    if (atomic_load(&sizes[MAX_SIZE + 1])) len += snprintf(text + len, sizeof text - len, "size_big %lu\n", atomic_load(&sizes[MAX_SIZE + 1]));
    long fd = syscall(SYS_openat, AT_FDCWD, path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    syscall(SYS_write, fd, text, len);
    syscall(SYS_close, fd);
}

#define MAX_SAMPLES (4 << 20)
static void *samples[MAX_SAMPLES];
static atomic_ulong sample_count;
static int sampling;

static void on_prof(int, siginfo_t *, void *context) {
    unsigned long i = atomic_fetch_add(&sample_count, 1);
    if (i < MAX_SAMPLES) samples[i] = (void *)((ucontext_t *)context)->uc_mcontext.gregs[REG_RIP];
}

static void toggle_sampling(int) {
    if (!sampling) {
        sampling = 1; atomic_store(&sample_count, 0);
        struct itimerval t = {{0, 1000}, {0, 1000}};
        setitimer(ITIMER_PROF, &t, 0);
        return;
    }
    struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_PROF, &off, 0);
    sampling = 0;
    const char *path = getenv("PROF_OUT");
    if (!path) return;
    FILE *f = fopen(path, "w");
    unsigned long n = atomic_load(&sample_count); if (n > MAX_SAMPLES) n = MAX_SAMPLES;
    for (unsigned long i = 0; i < n; ++i) {
        Dl_info info;
        if (dladdr(samples[i], &info)) fprintf(f, "%s %lx %s\n", info.dli_fname, (unsigned long)((char *)samples[i] - (char *)info.dli_fbase), info.dli_sname ? info.dli_sname : "-");
        else fprintf(f, "? %lx -\n", (unsigned long)samples[i]);
    }
    fclose(f);
}

__attribute__((constructor)) static void init(void) {
    struct sigaction prof = {.sa_sigaction = on_prof, .sa_flags = SA_SIGINFO | SA_RESTART};
    sigaction(SIGPROF, &prof, 0);
    signal(SIGUSR1, dump_counts);
    signal(SIGUSR2, toggle_sampling);
}
