// Capability probe for HarmonyOS PC: checks what FEX/Wine need from the kernel.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/personality.h>
#include <sys/resource.h>
#include <unistd.h>

static sigjmp_buf jb;
static volatile int got_sig;
static void on_sig(int s, siginfo_t *si, void *uc) { got_sig = s; siglongjmp(jb, 1); }

#define REPORT(name, ok, fmt, ...) printf("%-28s %s " fmt "\n", name, (ok) ? "OK  " : "FAIL", ##__VA_ARGS__)

// aarch64: mov w0,#42 ; ret
static const uint32_t code42[] = {0x52800540, 0xd65f03c0};

static int run_code(void *p) {
    got_sig = 0;
    if (sigsetjmp(jb, 1)) return -1000 - got_sig;
    __builtin___clear_cache((char *)p, (char *)p + sizeof(code42));
    return ((int (*)(void))p)();
}

static void install(void) {
    struct sigaction sa = {0};
    sa.sa_sigaction = on_sig;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, 0);
    sigaction(SIGBUS, &sa, 0);
    sigaction(SIGILL, &sa, 0);
    sigaction(SIGSYS, &sa, 0);
}

int main(void) {
    stack_t ss = {.ss_sp = malloc(65536), .ss_size = 65536};
    REPORT("sigaltstack", sigaltstack(&ss, 0) == 0, "%s", strerror(errno));
    install();

    // 1. anonymous RWX
    void *p = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) REPORT("mmap anon RWX", 0, "%s", strerror(errno));
    else { memcpy(p, code42, sizeof code42); int r = run_code(p); REPORT("mmap anon RWX exec", r == 42, "ret=%d", r); }

    // 2. RW then mprotect RX
    p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(p, code42, sizeof code42);
    int mr = mprotect(p, 4096, PROT_READ | PROT_EXEC);
    if (mr) REPORT("mprotect RW->RX", 0, "%s", strerror(errno));
    else { int r = run_code(p); REPORT("mprotect RW->RX exec", r == 42, "ret=%d", r); }
    // and back to RW, write, then RX again (JIT re-patch)
    mr = mprotect(p, 4096, PROT_READ | PROT_WRITE);
    REPORT("mprotect RX->RW", mr == 0, "%s", mr ? strerror(errno) : "");

    // 3. memfd dual map
    int fd = syscall(SYS_memfd_create, "jit", 0);
    if (fd < 0) REPORT("memfd_create", 0, "%s", strerror(errno));
    else {
        ftruncate(fd, 4096);
        void *w = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        void *x = mmap(0, 4096, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
        if (w == MAP_FAILED || x == MAP_FAILED) REPORT("memfd dual map", 0, "w=%p x=%p %s", w, x, strerror(errno));
        else { memcpy(w, code42, sizeof code42); int r = run_code(x); REPORT("memfd dual map exec", r == 42, "ret=%d", r); }
    }

    // 4. low fixed address mappings (Wine/FEX 32-bit need < 4GB)
    void *lo = mmap((void *)0x10000, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    REPORT("mmap fixed 0x10000", lo == (void *)0x10000, "%p %s", lo, lo == MAP_FAILED ? strerror(errno) : "");
    void *lo2 = mmap((void *)0x100000000ULL, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    REPORT("mmap fixed 4GB", lo2 == (void *)0x100000000ULL, "%p", lo2);
    void *lo3 = mmap((void *)0x7ffe0000, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    REPORT("mmap fixed 0x7ffe0000", lo3 == (void *)0x7ffe0000, "%p", lo3);
    // big reservation
    void *big = mmap(0, 64ULL << 30, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    REPORT("reserve 64GB PROT_NONE", big != MAP_FAILED, "%p", big);
    void *hi = mmap((void *)0x7f0000000000ULL, 0x10000, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    REPORT("mmap fixed 0x7f0000000000", hi == (void *)0x7f0000000000ULL, "%p", hi);
    void *hi47 = mmap((void *)0xfff000000000ULL, 0x10000, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    REPORT("mmap fixed 0xfff000000000", hi47 == (void *)0xfff000000000ULL, "%p (48-bit VA?)", hi47);

    // 5. file-backed exec of an unsigned file
    char path[] = "/data/storage/el2/base/files/probe_code_XXXXXX";
    char path2[] = "/tmp/probe_code_XXXXXX";
    int tf = mkstemp(path);
    char *used = path;
    if (tf < 0) { tf = mkstemp(path2); used = path2; }
    if (tf >= 0) {
        char page[4096] = {0};
        memcpy(page, code42, sizeof code42);
        write(tf, page, sizeof page);
        void *fx = mmap(0, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, tf, 0);
        if (fx == MAP_FAILED) REPORT("mmap unsigned file RX", 0, "%s (%s)", strerror(errno), used);
        else { int r = run_code(fx); REPORT("mmap unsigned file RX exec", r == 42, "ret=%d", r); }
        void *fw = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, tf, 0);
        if (fw != MAP_FAILED) {
            int m2 = mprotect(fw, 4096, PROT_READ | PROT_EXEC);
            if (m2) REPORT("file private RW->RX", 0, "%s", strerror(errno));
            else { int r = run_code(fw); REPORT("file private RW->RX exec", r == 42, "ret=%d", r); }
        }
        unlink(used);
        close(tf);
    } else REPORT("mkstemp", 0, "%s", strerror(errno));

    // 6. fork + exec
    pid_t pid = fork();
    if (pid == 0) { execl("/system/bin/true", "true", (char *)0); execl("/bin/true", "true", (char *)0); _exit(127); }
    int st = 0;
    waitpid(pid, &st, 0);
    REPORT("fork+exec /bin/true", WIFEXITED(st) && WEXITSTATUS(st) == 0, "status=%x", st);
    // vfork / clone
    pid = vfork();
    if (pid == 0) _exit(3);
    waitpid(pid, &st, 0);
    REPORT("vfork", WIFEXITED(st) && WEXITSTATUS(st) == 3, "status=%x", st);

    // 7. ptrace
    errno = 0;
    pid = fork();
    if (pid == 0) { long r = ptrace(PTRACE_TRACEME, 0, 0, 0); _exit(r == 0 ? 0 : 1); }
    waitpid(pid, &st, 0);
    REPORT("ptrace TRACEME", WIFEXITED(st) && WEXITSTATUS(st) == 0, "status=%x", st);

    // 8. misc syscalls
    errno = 0; long u = syscall(282 /* userfaultfd arm64 */, O_CLOEXEC | O_NONBLOCK);
    REPORT("userfaultfd", u >= 0, "%ld %s", u, strerror(errno));
    errno = 0; int pers = personality(0xffffffff);
    REPORT("personality query", pers != -1, "0x%x", pers);
    int sv[2]; REPORT("socketpair unix", socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "");
    REPORT("socketpair seqpacket", socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) == 0, "");
    errno = 0; int ev = syscall(SYS_eventfd2, 0, 0); REPORT("eventfd", ev >= 0, "%s", strerror(errno));
    errno = 0; int ep = syscall(SYS_epoll_create1, 0); REPORT("epoll", ep >= 0, "%s", strerror(errno));
    errno = 0; long pf = syscall(SYS_pidfd_open, getpid(), 0); REPORT("pidfd_open", pf >= 0, "%s", strerror(errno));
    errno = 0; long ns = prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0); REPORT("PR_SET_NO_NEW_PRIVS", ns == 0, "%s", strerror(errno));
    struct rlimit rl; getrlimit(RLIMIT_NOFILE, &rl); printf("%-28s      %lu/%lu\n", "RLIMIT_NOFILE", rl.rlim_cur, rl.rlim_max);
    getrlimit(RLIMIT_AS, &rl); printf("%-28s      %lu/%lu\n", "RLIMIT_AS", rl.rlim_cur, rl.rlim_max);
    getrlimit(RLIMIT_STACK, &rl); printf("%-28s      %lu/%lu\n", "RLIMIT_STACK", rl.rlim_cur, rl.rlim_max);
    // TLS register / TPIDR_EL0 writes are fine; check unaligned atomics through SIGBUS? skip.
    // futex
    int fut = 0; errno = 0; long fr = syscall(SYS_futex, &fut, 1 /*WAKE*/, 1, 0, 0, 0);
    REPORT("futex wake", fr >= 0, "%s", strerror(errno));
    // shm_open equivalent path
    errno = 0; int sh = open("/dev/shm/probe", O_CREAT | O_RDWR, 0600); REPORT("/dev/shm", sh >= 0, "%s", strerror(errno)); if (sh >= 0) unlink("/dev/shm/probe");
    // membarrier, rseq
    errno = 0; long mb = syscall(SYS_membarrier, 0, 0, 0); REPORT("membarrier query", mb >= 0, "0x%lx %s", mb, strerror(errno));
    // seccomp status
    FILE *f = fopen("/proc/self/status", "r"); char line[256];
    while (f && fgets(line, sizeof line, f)) if (!strncmp(line, "Seccomp", 7) || !strncmp(line, "NoNewPrivs", 10)) printf("%-28s      %s", "status", line);
    if (f) fclose(f);
    return 0;
}
