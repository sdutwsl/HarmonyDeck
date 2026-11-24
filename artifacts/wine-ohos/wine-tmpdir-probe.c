#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>

static inline long raw_syscall0(long nr) {
    long ret;
    __asm__ volatile ("syscall" : "=a"(ret) : "a"(nr) : "rcx", "r11", "memory");
    return ret;
}

static inline long raw_syscall2(long nr, long a1, long a2) {
    long ret;
    __asm__ volatile ("syscall" : "=a"(ret) : "a"(nr), "D"(a1), "S"(a2) : "rcx", "r11", "memory");
    return ret;
}

static inline long raw_syscall4(long nr, long a1, long a2, long a3, long a4) {
    long ret;
    register long r10 __asm__("r10") = a4;
    __asm__ volatile (
        "syscall"
        : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2), "d"(a3), "r"(r10)
        : "rcx", "r11", "memory"
    );
    return ret;
}

static inline long raw_syscall5(long nr, long a1, long a2, long a3, long a4, long a5) {
    long ret;
    register long r10 __asm__("r10") = a4;
    register long r8  __asm__("r8")  = a5;
    __asm__ volatile (
        "syscall"
        : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8)
        : "rcx", "r11", "memory"
    );
    return ret;
}

/* The Ubuntu Wine package frees the TMPDIR value in its server path code. */
char *secure_getenv(const char *name) {
    char *(*original)(const char *) = dlsym(RTLD_NEXT, "secure_getenv");
    char *value = original ? original(name) : NULL;
    if (!value || strcmp(name, "TMPDIR"))
        return value;

    Dl_info caller;
    if (!dladdr(__builtin_return_address(0), &caller) || !caller.dli_fname)
        return value;
    const char *base = strrchr(caller.dli_fname, '/');
    base = base ? base + 1 : caller.dli_fname;
    if (!strcmp(base, "ntdll.so") || !strncmp(base, "wineserver", 10))
        return strdup(value);
    return value;
}

int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timeval *timeout) {
    if (nfds == 0 && !readfds && !writefds && !exceptfds && timeout) {
        struct timespec req;
        req.tv_sec = timeout->tv_sec;
        req.tv_nsec = timeout->tv_usec * 1000L;
        long ret = raw_syscall4(230 /* __NR_clock_nanosleep */, 0 /* CLOCK_REALTIME */, 0 /* relative */, (long)&req, 0);
        return (ret < 0) ? -1 : 0;
    }
    long ret = raw_syscall5(__NR_select, (long)nfds, (long)readfds, (long)writefds, (long)exceptfds, (long)timeout);
    return (ret < 0) ? -1 : (int)ret;
}

int clock_gettime(clockid_t clk_id, struct timespec *tp) {
    long ret = raw_syscall2(__NR_clock_gettime, (long)clk_id, (long)tp);
    return (ret < 0) ? -1 : 0;
}

int sched_yield(void) {
    long ret = raw_syscall0(__NR_sched_yield);
    return (ret < 0) ? -1 : 0;
}

int nanosleep(const struct timespec *req, struct timespec *rem) {
    long ret = raw_syscall2(__NR_nanosleep, (long)req, (long)rem);
    return (ret < 0) ? -1 : 0;
}

int usleep(useconds_t usec) {
    struct timespec req;
    req.tv_sec = usec / 1000000L;
    req.tv_nsec = (usec % 1000000L) * 1000L;
    long ret = raw_syscall2(__NR_nanosleep, (long)&req, 0);
    return (ret < 0) ? -1 : 0;
}
