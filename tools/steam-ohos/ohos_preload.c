#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/futex.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/un.h>
#include <ucontext.h>
#include <unistd.h>

extern char **environ;

__attribute__((visibility("hidden")))
char *const *dd_webhelper_argv(const char *path, char *const argv[], char *const envp[]);

#define DEFAULT_STEAM_TMP "/data/storage/el2/base/files/steam/tmp"
#define DEFAULT_STEAM_SYSROOT "/data/storage/el2/base/files/steam/sysroot_noble"
#define DEFAULT_GLIBC_LD "/data/storage/el2/base/files/steam/sysroot/lib/ld-linux-aarch64.so.1"
#define DEFAULT_PRELOAD_SO "/data/storage/el2/base/files/steam/sysroot/lib/libohos_steam_preload.so"
#define DEFAULT_LIBRARY_PATH \
    "/data/storage/el2/base/files/steam/sysroot/lib:" \
    "/data/storage/el2/base/files/steam/steam_root/steamrtarm64:" \
    "/data/storage/el2/base/files/steam/steam_root/steamrtarm64/libs:" \
    "/data/storage/el2/base/files/steam/sysroot_noble/usr/lib/aarch64-linux-gnu:" \
    "/data/storage/el2/base/files/steam/sysroot_noble/usr/lib/aarch64-linux-gnu/pulseaudio"

static const char *get_cfg(const char *env_name, const char *fallback) {
    const char *v = getenv(env_name);
    return (v && *v) ? v : fallback;
}

static void mkdir_p_real(int (*fn_mkdir)(const char *, mode_t), const char *path) {
    char tmp[PATH_MAX];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return;
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            fn_mkdir(tmp, 0755);
            *p = '/';
        }
    }
    fn_mkdir(tmp, 0755);
}

#define RESOLVE(var, type, name)                                                     \
    do {                                                                             \
        if (__builtin_expect(__atomic_load_n(&(var), __ATOMIC_ACQUIRE) == NULL, 0)) { \
            __typeof__(var) _fn = (__typeof__(var))dlsym(RTLD_NEXT, (name));         \
            __atomic_store_n(&(var), _fn, __ATOMIC_RELEASE);                         \
        }                                                                            \
    } while (0)

static int (*real_open)(const char *, int, ...);
static int (*real_open64)(const char *, int, ...);
static int (*real_openat)(int, const char *, int, ...);
static int (*real_openat64)(int, const char *, int, ...);
static FILE *(*real_fopen)(const char *, const char *);
static FILE *(*real_fopen64)(const char *, const char *);
static FILE *(*real_freopen)(const char *, const char *, FILE *);
static FILE *(*real_freopen64)(const char *, const char *, FILE *);
static int (*real_mkdir)(const char *, mode_t);
static int (*real_mkdirat)(int, const char *, mode_t);
static int (*real_rmdir)(const char *);
static int (*real_unlink)(const char *);
static int (*real_unlinkat)(int, const char *, int);
static int (*real_remove)(const char *);
static int (*real_rename)(const char *, const char *);
static int (*real_renameat)(int, const char *, int, const char *);
static int (*real_renameat2)(int, const char *, int, const char *, unsigned int);
static int (*real_link)(const char *, const char *);
static int (*real_linkat)(int, const char *, int, const char *, int);
static int (*real_symlink)(const char *, const char *);
static int (*real_symlinkat)(const char *, int, const char *);
static ssize_t (*real_readlink)(const char *, char *, size_t);
static ssize_t (*real_readlinkat)(int, const char *, char *, size_t);
static int (*real_fstatat)(int, const char *, struct stat *, int);
static int (*real_statx)(int, const char *, int, unsigned int, struct statx *);
static int (*real_access)(const char *, int);
static int (*real_faccessat)(int, const char *, int, int);
static int (*real_chmod)(const char *, mode_t);
static int (*real_fchmodat)(int, const char *, mode_t, int);
static int (*real_chown)(const char *, uid_t, gid_t);
static int (*real_lchown)(const char *, uid_t, gid_t);
static int (*real_fchownat)(int, const char *, uid_t, gid_t, int);
static int (*real_truncate)(const char *, off_t);
static int (*real_statfs)(const char *, struct statfs *);
static int (*real_statfs64)(const char *, struct statfs64 *);
static int (*real_statvfs)(const char *, struct statvfs *);
static int (*real_statvfs64)(const char *, struct statvfs64 *);
static DIR *(*real_opendir)(const char *);
static int (*real_scandir)(const char *, struct dirent ***, int (*)(const struct dirent *), int (*)(const struct dirent **, const struct dirent **));
static int (*real_mkfifo)(const char *, mode_t);
static int (*real_mkfifoat)(int, const char *, mode_t);
static int (*real_mknod)(const char *, mode_t, dev_t);
static int (*real_mknodat)(int, const char *, mode_t, dev_t);
static int (*real_mkstemp)(char *);
static int (*real_mkstemp64)(char *);
static int (*real_mkostemp)(char *, int);
static int (*real_mkostemp64)(char *, int);
static char *(*real_mkdtemp)(char *);
static char *(*real_realpath)(const char *, char *);
static int (*real_bind)(int, const struct sockaddr *, socklen_t);
static int (*real_listen)(int, int);
static int (*real_connect)(int, const struct sockaddr *, socklen_t);
static int (*real_accept)(int, struct sockaddr *, socklen_t *);
static int (*real_accept4)(int, struct sockaddr *, socklen_t *, int);
static void *(*real_dlopen)(const char *, int);
static void *(*real_dlmopen)(Lmid_t, const char *, int);
static FILE *(*real_popen)(const char *, const char *);
static int (*real_system)(const char *);
static int (*real_execve)(const char *, char *const[], char *const[]);
static int (*real_posix_spawn)(pid_t *, const char *, const posix_spawn_file_actions_t *, const posix_spawnattr_t *, char *const[], char *const[]);

static int has_prefix(const char *path, const char *prefix, const char **rest) {
    size_t plen = strlen(prefix);
    if (strncmp(path, prefix, plen) != 0) return 0;
    if (path[plen] == '\0') {
        *rest = "";
        return 1;
    }
    if (path[plen] == '/') {
        *rest = path + plen;
        return 1;
    }
    return 0;
}

static int is_oom_adj_write(const char *path, int writing) {
    if (!writing || !path || strncmp(path, "/proc/", 6) != 0) return 0;
    const char *slash = strrchr(path, '/');
    if (!slash) return 0;
    return strcmp(slash + 1, "oom_score_adj") == 0 || strcmp(slash + 1, "oom_adj") == 0;
}

static const char *translate_path(const char *path, char *buf, size_t sz) {
    if (!path || path[0] != '/') return path;
    const char *rest = NULL;
    const char *tmp_dir = get_cfg("OHOS_STEAM_TMP", DEFAULT_STEAM_TMP);
    const char *sysroot = get_cfg("OHOS_STEAM_SYSROOT", DEFAULT_STEAM_SYSROOT);

    if (strcmp(path, "/etc/machine-id") == 0 || strcmp(path, "/var/lib/dbus/machine-id") == 0) {
        if (snprintf(buf, sz, "%s/machine-id", tmp_dir) < (int)sz) return buf;
        return path;
    }
    if (strcmp(path, "/etc/ssl/certs/ca-certificates.crt") == 0) {
        return "/etc/ssl/certs/cacert.pem";
    }
    if (has_prefix(path, "/tmp", &rest)) {
        if (snprintf(buf, sz, "%s%s", tmp_dir, rest) < (int)sz) return buf;
        return path;
    }
    if (has_prefix(path, "/var/tmp", &rest)) {
        if (snprintf(buf, sz, "%s/var_tmp%s", tmp_dir, rest) < (int)sz) return buf;
        return path;
    }
    if (has_prefix(path, "/dev/shm", &rest)) {
        if (snprintf(buf, sz, "%s/shm%s", tmp_dir, rest) < (int)sz) return buf;
        return path;
    }
    if (has_prefix(path, "/run", &rest)) {
        if (snprintf(buf, sz, "%s/run%s", tmp_dir, rest) < (int)sz) return buf;
        return path;
    }
    if (has_prefix(path, "/etc/fonts", &rest) ||
        has_prefix(path, "/usr/share/fonts", &rest) ||
        has_prefix(path, "/usr/share/fontconfig", &rest) ||
        has_prefix(path, "/usr/share/X11", &rest) ||
        has_prefix(path, "/usr/share/glib-2.0", &rest) ||
        has_prefix(path, "/usr/share/icons", &rest) ||
        has_prefix(path, "/usr/share/mime", &rest) ||
        has_prefix(path, "/usr/lib/aarch64-linux-gnu", &rest) ||
        strcmp(path, "/usr/bin/xkbcomp") == 0) {
        if (snprintf(buf, sz, "%s%s", sysroot, path) < (int)sz) return buf;
        return path;
    }
    if (has_prefix(path, "/lib/aarch64-linux-gnu", &rest)) {
        if (snprintf(buf, sz, "%s/usr/lib/aarch64-linux-gnu%s", sysroot, rest) < (int)sz) return buf;
        return path;
    }
    if (strcmp(path, "/bin/bash") == 0) {
        return "/bin/sh";
    }
    return path;
}

static const char *translate_shm_name(const char *name, char *buf, size_t sz) {
    const char *tmp_dir = get_cfg("OHOS_STEAM_TMP", DEFAULT_STEAM_TMP);
    while (*name == '/') name++;
    if (snprintf(buf, sz, "%s/shm/%s", tmp_dir, name) < (int)sz) return buf;
    return NULL;
}

static int (*real_sigaction)(int, const struct sigaction *, struct sigaction *);
static void (*(*real_signal)(int, void (*)(int)))(int);
static int (*real_sigprocmask)(int, const sigset_t *, sigset_t *);
static int (*real_pthread_sigmask)(int, const sigset_t *, sigset_t *);
static long (*real_syscall)(long, ...);
static int (*real_pthread_create)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);

static int trace_enabled(void) {
    static int t = -1;
    if (t < 0) {
        const char *v = getenv("OHOS_TRACE");
        t = (v && v[0] == '1') ? 1 : 0;
    }
    return t;
}

static void trace_log(const char *fmt, ...) {
    if (!trace_enabled()) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) (void)write(STDERR_FILENO, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf)));
}

static void sigsys_diag_handler(int sig, siginfo_t *si, void *uctx) {
    (void)sig;
    int nr = si ? si->si_syscall : -1;
    void *pc = NULL;
#ifdef __aarch64__
    if (uctx) {
        ucontext_t *uc = (ucontext_t *)uctx;
        pc = (void *)uc->uc_mcontext.pc;
        if (pc && *(const uint32_t *)pc == 0xd4000001u) {
            uc->uc_mcontext.pc += 4;
        }
        uc->uc_mcontext.regs[0] = (uint64_t)-38LL; /* -ENOSYS */
    }
#else
    (void)uctx;
#endif
    static volatile int logged_mask = 0;
    if (nr >= 0 && nr < 512) {
        char msg[160];
        if (!__atomic_exchange_n(&logged_mask, 1, __ATOMIC_RELAXED) || trace_enabled()) {
            int len = snprintf(msg, sizeof(msg), "[OHOS_SIGSYS_ENOSYS] pid=%d syscall=%d pc=%p -> -ENOSYS\n",
                               (int)getpid(), nr, pc);
            if (len > 0) (void)write(STDERR_FILENO, msg, (size_t)len);
        }
        return;
    }
    _exit(159);
}

struct thread_trampoline_arg {
    void *(*start)(void *);
    void *arg;
};

static void *thread_trampoline(void *p) {
    struct thread_trampoline_arg ta = *(struct thread_trampoline_arg *)p;
    free(p);
    sigset_t unblk;
    sigemptyset(&unblk);
    sigaddset(&unblk, SIGSYS);
    RESOLVE(real_pthread_sigmask, int (*)(int, const sigset_t *, sigset_t *), "pthread_sigmask");
    if (real_pthread_sigmask) real_pthread_sigmask(SIG_UNBLOCK, &unblk, NULL);
    return ta.start(ta.arg);
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start_routine)(void *), void *arg) {
    RESOLVE(real_pthread_create, int (*)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *), "pthread_create");
    struct thread_trampoline_arg *ta = malloc(sizeof(*ta));
    if (!ta) return real_pthread_create(thread, attr, start_routine, arg);
    ta->start = start_routine;
    ta->arg = arg;
    return real_pthread_create(thread, attr, thread_trampoline, ta);
}

struct ohos_robust_tls {
    void *prev;
    struct robust_list_head head;
};

static __thread struct ohos_robust_tls ohos_robust_tls;
static __thread int ohos_robust_init = 0;
static __thread struct robust_list_head *ohos_robust_ptr = NULL;
static __thread size_t ohos_robust_len = 24;
_Static_assert(sizeof(struct robust_list_head) == 24, "robust_list_head must be 24 bytes");
_Static_assert(offsetof(struct ohos_robust_tls, head) == 8, "prev must immediately precede head");

static struct robust_list_head *get_tls_robust_head(void) {
    if (!ohos_robust_init) {
        ohos_robust_tls.prev = &ohos_robust_tls.head.list;
        ohos_robust_tls.head.list.next = &ohos_robust_tls.head.list;
        ohos_robust_tls.head.futex_offset = -32L;
        ohos_robust_tls.head.list_op_pending = NULL;
        ohos_robust_ptr = &ohos_robust_tls.head;
        ohos_robust_len = sizeof(struct robust_list_head);
        ohos_robust_init = 1;
    }
    return ohos_robust_ptr;
}

long syscall(long number, ...) {
    RESOLVE(real_syscall, long (*)(long, ...), "syscall");
    va_list ap;
    va_start(ap, number);
    long a1 = va_arg(ap, long);
    long a2 = va_arg(ap, long);
    long a3 = va_arg(ap, long);
    long a4 = va_arg(ap, long);
    long a5 = va_arg(ap, long);
    long a6 = va_arg(ap, long);
    va_end(ap);
    if (number != 98 /* futex */ && number != 178 /* gettid */) {
        trace_log("[SYSCALL] pid=%d nr=%ld (0x%lx, 0x%lx, 0x%lx)\n", (int)getpid(), number, a1, a2, a3);
    }
    if (number == 99 /* set_robust_list */) {
        if ((size_t)a2 != sizeof(struct robust_list_head)) {
            errno = EINVAL;
            return -1;
        }
        ohos_robust_ptr = (struct robust_list_head *)a1;
        ohos_robust_len = (size_t)a2;
        ohos_robust_init = 1;
        return 0;
    }
    if (number == 100 /* get_robust_list */) {
        struct robust_list_head **head_out = (struct robust_list_head **)a2;
        size_t *len_out = (size_t *)a3;
        if (!head_out || !len_out) {
            errno = EFAULT;
            return -1;
        }
        *head_out = get_tls_robust_head();
        *len_out = ohos_robust_len;
        return 0;
    }
    if (number == 293 /* rseq */ || number == 435 /* clone3 */) {
        errno = ENOSYS;
        return -1;
    }
    return real_syscall(number, a1, a2, a3, a4, a5, a6);
}

static struct sigaction orig_segv_act;
static int has_orig_segv = 0;

static void sigsegv_diag_handler(int sig, siginfo_t *si, void *uctx) {
    void *pc = NULL, *lr = NULL, *sp = NULL;
    unsigned long fp = 0, x0 = 0;
    void *addr = si ? si->si_addr : NULL;
    int code = si ? si->si_code : 0;
#ifdef __aarch64__
    if (uctx) {
        ucontext_t *uc = (ucontext_t *)uctx;
        pc = (void *)uc->uc_mcontext.pc;
        lr = (void *)uc->uc_mcontext.regs[30];
        fp = (unsigned long)uc->uc_mcontext.regs[29];
        x0 = (unsigned long)uc->uc_mcontext.regs[0];
        sp = (void *)uc->uc_mcontext.sp;
    }
#endif
    Dl_info di = {0}, di_lr = {0};
    if (pc) dladdr(pc, &di);
    if (lr) dladdr(lr, &di_lr);
    char msg[512];
    int len = snprintf(msg, sizeof(msg),
                       "[OHOS_SIGSEGV] pid=%d sig=%d code=%d addr=%p x0=0x%lx pc=%p (%s+0x%lx %s) lr=%p (%s+0x%lx %s) sp=%p\n",
                       (int)getpid(), sig, code, addr, x0,
                       pc, di.dli_fname ? di.dli_fname : "?",
                       (pc && di.dli_fbase) ? (unsigned long)((char *)pc - (char *)di.dli_fbase) : 0UL,
                       di.dli_sname ? di.dli_sname : "",
                       lr, di_lr.dli_fname ? di_lr.dli_fname : "?",
                       (lr && di_lr.dli_fbase) ? (unsigned long)((char *)lr - (char *)di_lr.dli_fbase) : 0UL,
                       di_lr.dli_sname ? di_lr.dli_sname : "",
                       sp);
    if (len > 0) (void)write(STDERR_FILENO, msg, (size_t)(len < (int)sizeof(msg) ? len : (int)sizeof(msg)));
    for (int f = 0; f < 10 && fp > 0x10000 && (fp & 7) == 0; f++) {
        unsigned long next_fp = ((unsigned long *)fp)[0];
        void *ret_pc = (void *)(((unsigned long *)fp)[1] & 0x0000ffffffffffffUL);
        Dl_info df = {0};
        if (ret_pc) dladdr(ret_pc, &df);
        len = snprintf(msg, sizeof(msg), "  #%d %p (%s+0x%lx %s)\n", f, ret_pc,
                       df.dli_fname ? df.dli_fname : "?",
                       (ret_pc && df.dli_fbase) ? (unsigned long)((char *)ret_pc - (char *)df.dli_fbase) : 0UL,
                       df.dli_sname ? df.dli_sname : "");
        if (len > 0) (void)write(STDERR_FILENO, msg, (size_t)(len < (int)sizeof(msg) ? len : (int)sizeof(msg)));
        if (next_fp <= fp || next_fp - fp > 0x100000) break;
        fp = next_fp;
    }
    _exit(139);
}

int sigaction(int signum, const struct sigaction *act, struct sigaction *oldact) {
    RESOLVE(real_sigaction, int (*)(int, const struct sigaction *, struct sigaction *), "sigaction");
    if (signum == SIGSYS && act != NULL) {
        if (oldact) *oldact = *act;
        return 0;
    }
    if (trace_enabled() && (signum == SIGSEGV || signum == SIGABRT || signum == SIGBUS || signum == SIGTRAP) && act != NULL) {
        if (oldact) *oldact = orig_segv_act;
        orig_segv_act = *act;
        has_orig_segv = 1;
        return 0;
    }
    return real_sigaction(signum, act, oldact);
}

void (*signal(int signum, void (*handler)(int)))(int) {
    RESOLVE(real_signal, void (*(*)(int, void (*)(int)))(int), "signal");
    if (signum == SIGSYS) return SIG_DFL;
    return real_signal(signum, handler);
}

int sigprocmask(int how, const sigset_t *set, sigset_t *oldset) {
    RESOLVE(real_sigprocmask, int (*)(int, const sigset_t *, sigset_t *), "sigprocmask");
    if (set && (how == SIG_BLOCK || how == SIG_SETMASK)) {
        sigset_t clean = *set;
        sigdelset(&clean, SIGSYS);
        return real_sigprocmask(how, &clean, oldset);
    }
    return real_sigprocmask(how, set, oldset);
}

int pthread_sigmask(int how, const sigset_t *set, sigset_t *oldset) {
    RESOLVE(real_pthread_sigmask, int (*)(int, const sigset_t *, sigset_t *), "pthread_sigmask");
    if (set && (how == SIG_BLOCK || how == SIG_SETMASK)) {
        sigset_t clean = *set;
        sigdelset(&clean, SIGSYS);
        return real_pthread_sigmask(how, &clean, oldset);
    }
    return real_pthread_sigmask(how, set, oldset);
}

__attribute__((constructor))
static void ohos_preload_init(void) {
    RESOLVE(real_sigaction, int (*)(int, const struct sigaction *, struct sigaction *), "sigaction");
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sigsys_diag_handler;
    sa.sa_flags = SA_SIGINFO;
    if (real_sigaction) real_sigaction(SIGSYS, &sa, NULL);
    if (trace_enabled() && real_sigaction) {
        struct sigaction segv_sa;
        memset(&segv_sa, 0, sizeof(segv_sa));
        segv_sa.sa_sigaction = sigsegv_diag_handler;
        segv_sa.sa_flags = SA_SIGINFO;
        real_sigaction(SIGSEGV, &segv_sa, NULL);
        real_sigaction(SIGABRT, &segv_sa, NULL);
        real_sigaction(SIGBUS, &segv_sa, NULL);
        real_sigaction(SIGTRAP, &segv_sa, NULL);
    }
    sigset_t unblk;
    sigemptyset(&unblk);
    sigaddset(&unblk, SIGSYS);
    sigprocmask(SIG_UNBLOCK, &unblk, NULL);

    (void)prctl(PR_SET_CHILD_SUBREAPER, 1);
    RESOLVE(real_mkdir, int (*)(const char *, mode_t), "mkdir");
    RESOLVE(real_open, int (*)(const char *, int, ...), "open");
    if (real_mkdir) {
        const char *tmp_dir = get_cfg("OHOS_STEAM_TMP", DEFAULT_STEAM_TMP);
        char sub[PATH_MAX];
        mkdir_p_real(real_mkdir, tmp_dir);
        snprintf(sub, sizeof(sub), "%s/var_tmp", tmp_dir);
        real_mkdir(sub, 0755);
        snprintf(sub, sizeof(sub), "%s/shm", tmp_dir);
        real_mkdir(sub, 0755);
        snprintf(sub, sizeof(sub), "%s/run", tmp_dir);
        real_mkdir(sub, 0755);
        snprintf(sub, sizeof(sub), "%s/run/dbus", tmp_dir);
        real_mkdir(sub, 0755);
        snprintf(sub, sizeof(sub), "%s/wnsysv", tmp_dir);
        real_mkdir(sub, 0700);
        if (real_open) {
            snprintf(sub, sizeof(sub), "%s/machine-id", tmp_dir);
            int fd = real_open(sub, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
            if (fd >= 0) {
                static const char mid[] = "4f8a9c2e1b3d4a5c6e7f8a9b0c1d2e3f\n";
                (void)write(fd, mid, sizeof(mid) - 1);
                close(fd);
            }
        }
    }
}

/* --- File & Path Hooks --- */

static int is_proc_comm(const char *path) {
    if (!path || strncmp(path, "/proc/", 6) != 0) return 0;
    const char *p = path + 6;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') p++;
    return strcmp(p, "/comm") == 0;
}

static int guard_proc_comm_fd(const char *path, int flags, int fd) {
    if (fd < 0 || (flags & O_ACCMODE) != O_RDONLY || !is_proc_comm(path)) return fd;
    char tmp[8];
    ssize_t n = read(fd, tmp, sizeof(tmp));
    if (n <= 0) {
        close(fd);
        errno = ENOENT;
        return -1;
    }
    lseek(fd, 0, SEEK_SET);
    return fd;
}

int open(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    RESOLVE(real_open, int (*)(const char *, int, ...), "open");
    if (is_oom_adj_write(path, (flags & O_ACCMODE) != O_RDONLY)) {
        return real_open("/dev/null", O_WRONLY | (flags & O_CLOEXEC));
    }
    char buf[PATH_MAX];
    const char *tp = translate_path(path, buf, sizeof(buf));
    int fd = (flags & (O_CREAT | O_TMPFILE)) ? real_open(tp, flags, mode) : real_open(tp, flags);
    return guard_proc_comm_fd(tp, flags, fd);
}

int open64(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    RESOLVE(real_open64, int (*)(const char *, int, ...), "open64");
    if (is_oom_adj_write(path, (flags & O_ACCMODE) != O_RDONLY)) {
        return real_open64("/dev/null", O_WRONLY | (flags & O_CLOEXEC));
    }
    char buf[PATH_MAX];
    const char *tp = translate_path(path, buf, sizeof(buf));
    int fd = (flags & (O_CREAT | O_TMPFILE)) ? real_open64(tp, flags, mode) : real_open64(tp, flags);
    return guard_proc_comm_fd(tp, flags, fd);
}

int openat(int dirfd, const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    RESOLVE(real_openat, int (*)(int, const char *, int, ...), "openat");
    if (is_oom_adj_write(path, (flags & O_ACCMODE) != O_RDONLY)) {
        return real_openat(dirfd, "/dev/null", O_WRONLY | (flags & O_CLOEXEC));
    }
    char buf[PATH_MAX];
    const char *tp = translate_path(path, buf, sizeof(buf));
    int fd = (flags & (O_CREAT | O_TMPFILE)) ? real_openat(dirfd, tp, flags, mode) : real_openat(dirfd, tp, flags);
    return guard_proc_comm_fd(tp, flags, fd);
}

int openat64(int dirfd, const char *path, int flags, ...) {
    mode_t mode = 0;
    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    RESOLVE(real_openat64, int (*)(int, const char *, int, ...), "openat64");
    if (is_oom_adj_write(path, (flags & O_ACCMODE) != O_RDONLY)) {
        return real_openat64(dirfd, "/dev/null", O_WRONLY | (flags & O_CLOEXEC));
    }
    char buf[PATH_MAX];
    const char *tp = translate_path(path, buf, sizeof(buf));
    int fd = (flags & (O_CREAT | O_TMPFILE)) ? real_openat64(dirfd, tp, flags, mode) : real_openat64(dirfd, tp, flags);
    return guard_proc_comm_fd(tp, flags, fd);
}

int __open_2(const char *path, int flags) {
    return open(path, flags);
}

int __open64_2(const char *path, int flags) {
    return open64(path, flags);
}

int __openat_2(int dirfd, const char *path, int flags) {
    return openat(dirfd, path, flags);
}

int __openat64_2(int dirfd, const char *path, int flags) {
    return openat64(dirfd, path, flags);
}

int creat(const char *path, mode_t mode) {
    return open(path, O_CREAT | O_WRONLY | O_TRUNC, mode);
}

int creat64(const char *path, mode_t mode) {
    return open64(path, O_CREAT | O_WRONLY | O_TRUNC, mode);
}

FILE *fopen(const char *path, const char *mode) {
    RESOLVE(real_fopen, FILE *(*)(const char *, const char *), "fopen");
    char buf[PATH_MAX];
    return real_fopen(translate_path(path, buf, sizeof(buf)), mode);
}

FILE *fopen64(const char *path, const char *mode) {
    RESOLVE(real_fopen64, FILE *(*)(const char *, const char *), "fopen64");
    char buf[PATH_MAX];
    return real_fopen64(translate_path(path, buf, sizeof(buf)), mode);
}

FILE *freopen(const char *path, const char *mode, FILE *stream) {
    RESOLVE(real_freopen, FILE *(*)(const char *, const char *, FILE *), "freopen");
    char buf[PATH_MAX];
    return real_freopen(translate_path(path, buf, sizeof(buf)), mode, stream);
}

FILE *freopen64(const char *path, const char *mode, FILE *stream) {
    RESOLVE(real_freopen64, FILE *(*)(const char *, const char *, FILE *), "freopen64");
    char buf[PATH_MAX];
    return real_freopen64(translate_path(path, buf, sizeof(buf)), mode, stream);
}

int mkdir(const char *path, mode_t mode) {
    RESOLVE(real_mkdir, int (*)(const char *, mode_t), "mkdir");
    char buf[PATH_MAX];
    return real_mkdir(translate_path(path, buf, sizeof(buf)), mode);
}

int mkdirat(int dirfd, const char *path, mode_t mode) {
    RESOLVE(real_mkdirat, int (*)(int, const char *, mode_t), "mkdirat");
    char buf[PATH_MAX];
    return real_mkdirat(dirfd, translate_path(path, buf, sizeof(buf)), mode);
}

int rmdir(const char *path) {
    RESOLVE(real_rmdir, int (*)(const char *), "rmdir");
    char buf[PATH_MAX];
    return real_rmdir(translate_path(path, buf, sizeof(buf)));
}

static void copy_temp_suffix(char *orig, const char *translated) {
    size_t olen = strlen(orig);
    size_t tlen = strlen(translated);
    if (olen >= 6 && tlen >= 6) {
        memcpy(orig + olen - 6, translated + tlen - 6, 6);
    }
}

int mkstemp(char *tmpl) {
    RESOLVE(real_mkstemp, int (*)(char *), "mkstemp");
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkstemp(tmpl);
    int fd = real_mkstemp(buf);
    if (fd >= 0) copy_temp_suffix(tmpl, buf);
    return fd;
}

int mkstemp64(char *tmpl) {
    RESOLVE(real_mkstemp64, int (*)(char *), "mkstemp64");
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkstemp64(tmpl);
    int fd = real_mkstemp64(buf);
    if (fd >= 0) copy_temp_suffix(tmpl, buf);
    return fd;
}

int mkostemp(char *tmpl, int flags) {
    RESOLVE(real_mkostemp, int (*)(char *, int), "mkostemp");
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkostemp(tmpl, flags);
    int fd = real_mkostemp(buf, flags);
    if (fd >= 0) copy_temp_suffix(tmpl, buf);
    return fd;
}

int mkostemp64(char *tmpl, int flags) {
    RESOLVE(real_mkostemp64, int (*)(char *, int), "mkostemp64");
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkostemp64(tmpl, flags);
    int fd = real_mkostemp64(buf, flags);
    if (fd >= 0) copy_temp_suffix(tmpl, buf);
    return fd;
}

char *mkdtemp(char *tmpl) {
    RESOLVE(real_mkdtemp, char *(*)(char *), "mkdtemp");
    char buf[PATH_MAX];
    const char *tp = translate_path(tmpl, buf, sizeof(buf));
    if (tp == tmpl) return real_mkdtemp(tmpl);
    char *r = real_mkdtemp(buf);
    if (!r) return NULL;
    copy_temp_suffix(tmpl, buf);
    return tmpl;
}

int unlink(const char *path) {
    RESOLVE(real_unlink, int (*)(const char *), "unlink");
    char buf[PATH_MAX];
    return real_unlink(translate_path(path, buf, sizeof(buf)));
}

int unlinkat(int dirfd, const char *path, int flags) {
    RESOLVE(real_unlinkat, int (*)(int, const char *, int), "unlinkat");
    char buf[PATH_MAX];
    return real_unlinkat(dirfd, translate_path(path, buf, sizeof(buf)), flags);
}

int remove(const char *path) {
    RESOLVE(real_remove, int (*)(const char *), "remove");
    char buf[PATH_MAX];
    return real_remove(translate_path(path, buf, sizeof(buf)));
}

int rename(const char *oldpath, const char *newpath) {
    RESOLVE(real_rename, int (*)(const char *, const char *), "rename");
    char b1[PATH_MAX], b2[PATH_MAX];
    return real_rename(translate_path(oldpath, b1, sizeof(b1)), translate_path(newpath, b2, sizeof(b2)));
}

int renameat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath) {
    RESOLVE(real_renameat, int (*)(int, const char *, int, const char *), "renameat");
    char b1[PATH_MAX], b2[PATH_MAX];
    return real_renameat(olddirfd, translate_path(oldpath, b1, sizeof(b1)),
                         newdirfd, translate_path(newpath, b2, sizeof(b2)));
}

int renameat2(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, unsigned int flags) {
    RESOLVE(real_renameat2, int (*)(int, const char *, int, const char *, unsigned int), "renameat2");
    char b1[PATH_MAX], b2[PATH_MAX];
    return real_renameat2(olddirfd, translate_path(oldpath, b1, sizeof(b1)),
                          newdirfd, translate_path(newpath, b2, sizeof(b2)), flags);
}

static int link_fallback_copy(const char *src, const char *dst) {
    RESOLVE(real_open, int (*)(const char *, int, ...), "open");
    int in = real_open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in < 0) return -1;
    struct stat st;
    if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(in);
        errno = EPERM;
        return -1;
    }
    int out = real_open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777);
    if (out < 0) {
        int saved = errno;
        close(in);
        errno = saved;
        return -1;
    }
    char io[4096];
    ssize_t r;
    while ((r = read(in, io, sizeof(io))) > 0) {
        ssize_t off = 0;
        while (off < r) {
            ssize_t w = write(out, io + off, (size_t)(r - off));
            if (w <= 0) {
                close(in);
                close(out);
                RESOLVE(real_unlink, int (*)(const char *), "unlink");
                if (real_unlink) real_unlink(dst);
                errno = EIO;
                return -1;
            }
            off += w;
        }
    }
    close(in);
    close(out);
    return 0;
}

int link(const char *oldpath, const char *newpath) {
    RESOLVE(real_link, int (*)(const char *, const char *), "link");
    char b1[PATH_MAX], b2[PATH_MAX];
    const char *tp1 = translate_path(oldpath, b1, sizeof(b1));
    const char *tp2 = translate_path(newpath, b2, sizeof(b2));
    int r = real_link(tp1, tp2);
    if (r < 0 && (errno == EPERM || errno == EACCES)) {
        return link_fallback_copy(tp1, tp2);
    }
    return r;
}

int linkat(int olddirfd, const char *oldpath, int newdirfd, const char *newpath, int flags) {
    RESOLVE(real_linkat, int (*)(int, const char *, int, const char *, int), "linkat");
    char b1[PATH_MAX], b2[PATH_MAX];
    const char *tp1 = translate_path(oldpath, b1, sizeof(b1));
    const char *tp2 = translate_path(newpath, b2, sizeof(b2));
    int r = real_linkat(olddirfd, tp1, newdirfd, tp2, flags);
    if (r < 0 && (errno == EPERM || errno == EACCES) && olddirfd == AT_FDCWD && newdirfd == AT_FDCWD) {
        return link_fallback_copy(tp1, tp2);
    }
    return r;
}

int symlink(const char *target, const char *linkpath) {
    RESOLVE(real_symlink, int (*)(const char *, const char *), "symlink");
    char b1[PATH_MAX], b2[PATH_MAX];
    return real_symlink(translate_path(target, b1, sizeof(b1)), translate_path(linkpath, b2, sizeof(b2)));
}

int symlinkat(const char *target, int newdirfd, const char *linkpath) {
    RESOLVE(real_symlinkat, int (*)(const char *, int, const char *), "symlinkat");
    char b1[PATH_MAX], b2[PATH_MAX];
    return real_symlinkat(translate_path(target, b1, sizeof(b1)), newdirfd, translate_path(linkpath, b2, sizeof(b2)));
}

static int is_proc_self_exe(const char *path) {
    if (!path) return 0;
    if (strcmp(path, "/proc/self/exe") == 0) return 1;
    char self_exe[64];
    snprintf(self_exe, sizeof(self_exe), "/proc/%d/exe", (int)getpid());
    return strcmp(path, self_exe) == 0;
}

ssize_t readlink(const char *path, char *out, size_t bufsiz) {
    if (is_proc_self_exe(path)) {
        const char *main_exe = getenv("OHOS_MAIN_EXE");
        if (main_exe && *main_exe && bufsiz > 0) {
            size_t len = strlen(main_exe);
            size_t n = len < bufsiz ? len : bufsiz;
            memcpy(out, main_exe, n);
            return (ssize_t)n;
        }
    }
    RESOLVE(real_readlink, ssize_t (*)(const char *, char *, size_t), "readlink");
    char buf[PATH_MAX];
    return real_readlink(translate_path(path, buf, sizeof(buf)), out, bufsiz);
}

ssize_t readlinkat(int dirfd, const char *path, char *out, size_t bufsiz) {
    if (is_proc_self_exe(path)) {
        const char *main_exe = getenv("OHOS_MAIN_EXE");
        if (main_exe && *main_exe && bufsiz > 0) {
            size_t len = strlen(main_exe);
            size_t n = len < bufsiz ? len : bufsiz;
            memcpy(out, main_exe, n);
            return (ssize_t)n;
        }
    }
    RESOLVE(real_readlinkat, ssize_t (*)(int, const char *, char *, size_t), "readlinkat");
    char buf[PATH_MAX];
    return real_readlinkat(dirfd, translate_path(path, buf, sizeof(buf)), out, bufsiz);
}

int fstatat(int dirfd, const char *path, struct stat *st, int flags) {
    RESOLVE(real_fstatat, int (*)(int, const char *, struct stat *, int), "fstatat");
    char buf[PATH_MAX];
    return real_fstatat(dirfd, translate_path(path, buf, sizeof(buf)), st, flags);
}

int fstatat64(int dirfd, const char *path, struct stat64 *st, int flags) {
    return fstatat(dirfd, path, (struct stat *)st, flags);
}

int stat(const char *path, struct stat *st) {
    return fstatat(AT_FDCWD, path, st, 0);
}

int stat64(const char *path, struct stat64 *st) {
    return fstatat(AT_FDCWD, path, (struct stat *)st, 0);
}

int lstat(const char *path, struct stat *st) {
    return fstatat(AT_FDCWD, path, st, AT_SYMLINK_NOFOLLOW);
}

int lstat64(const char *path, struct stat64 *st) {
    return fstatat(AT_FDCWD, path, (struct stat *)st, AT_SYMLINK_NOFOLLOW);
}

int __xstat(int ver, const char *path, struct stat *st) {
    (void)ver;
    return fstatat(AT_FDCWD, path, st, 0);
}

int __xstat64(int ver, const char *path, struct stat64 *st) {
    (void)ver;
    return fstatat(AT_FDCWD, path, (struct stat *)st, 0);
}

int __lxstat(int ver, const char *path, struct stat *st) {
    (void)ver;
    return fstatat(AT_FDCWD, path, st, AT_SYMLINK_NOFOLLOW);
}

int __lxstat64(int ver, const char *path, struct stat64 *st) {
    (void)ver;
    return fstatat(AT_FDCWD, path, (struct stat *)st, AT_SYMLINK_NOFOLLOW);
}

int __fxstatat(int ver, int dirfd, const char *path, struct stat *st, int flags) {
    (void)ver;
    return fstatat(dirfd, path, st, flags);
}

int __fxstatat64(int ver, int dirfd, const char *path, struct stat64 *st, int flags) {
    (void)ver;
    return fstatat(dirfd, path, (struct stat *)st, flags);
}

int statx(int dirfd, const char *path, int flags, unsigned int mask, struct statx *stx) {
    RESOLVE(real_statx, int (*)(int, const char *, int, unsigned int, struct statx *), "statx");
    char buf[PATH_MAX];
    return real_statx(dirfd, translate_path(path, buf, sizeof(buf)), flags, mask, stx);
}

int access(const char *path, int mode) {
    RESOLVE(real_access, int (*)(const char *, int), "access");
    char buf[PATH_MAX];
    return real_access(translate_path(path, buf, sizeof(buf)), mode);
}

int faccessat(int dirfd, const char *path, int mode, int flags) {
    RESOLVE(real_faccessat, int (*)(int, const char *, int, int), "faccessat");
    char buf[PATH_MAX];
    return real_faccessat(dirfd, translate_path(path, buf, sizeof(buf)), mode, flags);
}

int chmod(const char *path, mode_t mode) {
    RESOLVE(real_chmod, int (*)(const char *, mode_t), "chmod");
    char buf[PATH_MAX];
    return real_chmod(translate_path(path, buf, sizeof(buf)), mode);
}

int fchmodat(int dirfd, const char *path, mode_t mode, int flags) {
    RESOLVE(real_fchmodat, int (*)(int, const char *, mode_t, int), "fchmodat");
    char buf[PATH_MAX];
    return real_fchmodat(dirfd, translate_path(path, buf, sizeof(buf)), mode, flags);
}

int chown(const char *path, uid_t owner, gid_t group) {
    RESOLVE(real_chown, int (*)(const char *, uid_t, gid_t), "chown");
    char buf[PATH_MAX];
    return real_chown(translate_path(path, buf, sizeof(buf)), owner, group);
}

int lchown(const char *path, uid_t owner, gid_t group) {
    RESOLVE(real_lchown, int (*)(const char *, uid_t, gid_t), "lchown");
    char buf[PATH_MAX];
    return real_lchown(translate_path(path, buf, sizeof(buf)), owner, group);
}

int fchownat(int dirfd, const char *path, uid_t owner, gid_t group, int flags) {
    RESOLVE(real_fchownat, int (*)(int, const char *, uid_t, gid_t, int), "fchownat");
    char buf[PATH_MAX];
    return real_fchownat(dirfd, translate_path(path, buf, sizeof(buf)), owner, group, flags);
}

int truncate(const char *path, off_t length) {
    RESOLVE(real_truncate, int (*)(const char *, off_t), "truncate");
    char buf[PATH_MAX];
    return real_truncate(translate_path(path, buf, sizeof(buf)), length);
}

int truncate64(const char *path, off64_t length) {
    return truncate(path, (off_t)length);
}

int statfs(const char *path, struct statfs *st) {
    RESOLVE(real_statfs, int (*)(const char *, struct statfs *), "statfs");
    char buf[PATH_MAX];
    return real_statfs(translate_path(path, buf, sizeof(buf)), st);
}

int statfs64(const char *path, struct statfs64 *st) {
    RESOLVE(real_statfs64, int (*)(const char *, struct statfs64 *), "statfs64");
    char buf[PATH_MAX];
    return real_statfs64(translate_path(path, buf, sizeof(buf)), st);
}

int statvfs(const char *path, struct statvfs *st) {
    RESOLVE(real_statvfs, int (*)(const char *, struct statvfs *), "statvfs");
    char buf[PATH_MAX];
    return real_statvfs(translate_path(path, buf, sizeof(buf)), st);
}

int statvfs64(const char *path, struct statvfs64 *st) {
    RESOLVE(real_statvfs64, int (*)(const char *, struct statvfs64 *), "statvfs64");
    char buf[PATH_MAX];
    return real_statvfs64(translate_path(path, buf, sizeof(buf)), st);
}

DIR *opendir(const char *name) {
    RESOLVE(real_opendir, DIR *(*)(const char *), "opendir");
    char buf[PATH_MAX];
    return real_opendir(translate_path(name, buf, sizeof(buf)));
}

int scandir(const char *dirp, struct dirent ***namelist,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **)) {
    RESOLVE(real_scandir, int (*)(const char *, struct dirent ***,
            int (*)(const struct dirent *), int (*)(const struct dirent **, const struct dirent **)), "scandir");
    char buf[PATH_MAX];
    return real_scandir(translate_path(dirp, buf, sizeof(buf)), namelist, filter, compar);
}

int mkfifo(const char *pathname, mode_t mode) {
    RESOLVE(real_mkfifo, int (*)(const char *, mode_t), "mkfifo");
    char buf[PATH_MAX];
    return real_mkfifo(translate_path(pathname, buf, sizeof(buf)), mode);
}

int mkfifoat(int dirfd, const char *pathname, mode_t mode) {
    RESOLVE(real_mkfifoat, int (*)(int, const char *, mode_t), "mkfifoat");
    char buf[PATH_MAX];
    return real_mkfifoat(dirfd, translate_path(pathname, buf, sizeof(buf)), mode);
}

int mknod(const char *pathname, mode_t mode, dev_t dev) {
    RESOLVE(real_mknod, int (*)(const char *, mode_t, dev_t), "mknod");
    char buf[PATH_MAX];
    return real_mknod(translate_path(pathname, buf, sizeof(buf)), mode, dev);
}

int mknodat(int dirfd, const char *pathname, mode_t mode, dev_t dev) {
    RESOLVE(real_mknodat, int (*)(int, const char *, mode_t, dev_t), "mknodat");
    char buf[PATH_MAX];
    return real_mknodat(dirfd, translate_path(pathname, buf, sizeof(buf)), mode, dev);
}

char *realpath(const char *path, char *resolved_path) {
    RESOLVE(real_realpath, char *(*)(const char *, char *), "realpath");
    char buf[PATH_MAX];
    return real_realpath(translate_path(path, buf, sizeof(buf)), resolved_path);
}

int shm_open(const char *name, int oflag, mode_t mode) {
    char buf[PATH_MAX];
    const char *p = translate_shm_name(name, buf, sizeof(buf));
    if (!p) { errno = ENAMETOOLONG; return -1; }
    RESOLVE(real_open, int (*)(const char *, int, ...), "open");
    return real_open(p, oflag | O_NOFOLLOW | O_CLOEXEC, mode);
}

int shm_unlink(const char *name) {
    char buf[PATH_MAX];
    const char *p = translate_shm_name(name, buf, sizeof(buf));
    if (!p) { errno = ENAMETOOLONG; return -1; }
    RESOLVE(real_unlink, int (*)(const char *), "unlink");
    return real_unlink(p);
}

static const struct sockaddr *translate_sockaddr_un(const struct sockaddr *addr, socklen_t addrlen,
                                                    struct sockaddr_un *out, socklen_t *outlen) {
    if (!addr || addr->sa_family != AF_UNIX || addrlen <= sizeof(sa_family_t)) return addr;
    const struct sockaddr_un *un = (const struct sockaddr_un *)addr;
    if (un->sun_path[0] != '/') return addr;
    char sp[sizeof(un->sun_path)];
    size_t max_in = addrlen - offsetof(struct sockaddr_un, sun_path);
    if (max_in >= sizeof(sp)) max_in = sizeof(sp) - 1;
    memcpy(sp, un->sun_path, max_in);
    sp[max_in] = '\0';

    char tbuf[PATH_MAX];
    const char *tp = translate_path(sp, tbuf, sizeof(tbuf));
    if (tp == sp) return addr;
    size_t tlen = strlen(tp);
    if (tlen >= sizeof(out->sun_path)) return addr;
    memset(out, 0, sizeof(*out));
    out->sun_family = AF_UNIX;
    memcpy(out->sun_path, tp, tlen + 1);
    *outlen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + tlen + 1);
    return (const struct sockaddr *)out;
}

static const char *ohos_net_dir(void) {
    static char dir[PATH_MAX];
    if (!dir[0]) {
        const char *base = getenv("DD_SYSV_DIR");
        const char *tmp_dir = get_cfg("OHOS_STEAM_TMP", DEFAULT_STEAM_TMP);
        char fallback[PATH_MAX];
        if (!base || !*base) {
            snprintf(fallback, sizeof(fallback), "%s/wnsysv", tmp_dir);
            base = fallback;
        }
        snprintf(dir, sizeof(dir), "%s/net", base);
        RESOLVE(real_mkdir, int (*)(const char *, mode_t), "mkdir");
        if (real_mkdir) mkdir_p_real(real_mkdir, dir);
    }
    return dir;
}

static int ohos_loopback_family(const struct sockaddr *addr, socklen_t len) {
    if (addr && addr->sa_family == AF_INET && len >= sizeof(struct sockaddr_in)) {
        return ((const struct sockaddr_in *)addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK) ? AF_INET : 0;
    }
    if (addr && addr->sa_family == AF_INET6 && len >= sizeof(struct sockaddr_in6)) {
        const struct in6_addr *ip = &((const struct sockaddr_in6 *)addr)->sin6_addr;
        if (IN6_IS_ADDR_LOOPBACK(ip)) return AF_INET6;
        if (IN6_IS_ADDR_V4MAPPED(ip) && ip->s6_addr[12] == 127 && ip->s6_addr[13] == 0 &&
            ip->s6_addr[14] == 0 && ip->s6_addr[15] == 1) return AF_INET;
    }
    return 0;
}

static unsigned ohos_addr_port(const struct sockaddr *addr, socklen_t len) {
    if (addr && addr->sa_family == AF_INET && len >= sizeof(struct sockaddr_in)) {
        return ntohs(((const struct sockaddr_in *)addr)->sin_port);
    }
    if (addr && addr->sa_family == AF_INET6 && len >= sizeof(struct sockaddr_in6)) {
        return ntohs(((const struct sockaddr_in6 *)addr)->sin6_port);
    }
    return 0;
}

static unsigned ohos_peer_port(int fd) {
    struct sockaddr_storage ps;
    socklen_t plen = sizeof(ps);
    if (getpeername(fd, (struct sockaddr *)&ps, &plen) != 0) return 0;
    return ohos_addr_port((struct sockaddr *)&ps, plen);
}

static void ohos_record_port(int fd, unsigned peer) {
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    if (getsockname(fd, (struct sockaddr *)&ss, &len) != 0) return;
    int family = ohos_loopback_family((struct sockaddr *)&ss, len);
    if (!family) return;
    unsigned port = ohos_addr_port((struct sockaddr *)&ss, len);
    if (port == 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0) return;
    RESOLVE(real_open, int (*)(const char *, int, ...), "open");
    RESOLVE(real_rename, int (*)(const char *, const char *), "rename");
    RESOLVE(real_unlink, int (*)(const char *), "unlink");
    if (!real_open || !real_rename || !real_unlink) return;
    char path[PATH_MAX], staged[PATH_MAX], line[128];
    const char *ndir = ohos_net_dir();
    if (snprintf(path, sizeof(path), "%s/p%u", ndir, port) >= (int)sizeof(path)) return;
    if (snprintf(staged, sizeof(staged), "%s.tmp.%d.%d", path, (int)getpid(), fd) >= (int)sizeof(staged)) return;
    int n = snprintf(line, sizeof(line), "%d %d %d %u %d %llu %d\n",
                     (int)getpid(), (int)getppid(), (int)getuid(), peer, fd,
                     (unsigned long long)st.st_ino, family);
    int out = real_open(staged, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out >= 0) {
        int ok = (write(out, line, (size_t)n) == n);
        close(out);
        if (ok) real_rename(staged, path);
        real_unlink(staged);
    }
}

static void ohos_bind_before_loopback_connect(int fd, const struct sockaddr *addr, socklen_t len) {
    if (!ohos_loopback_family(addr, len)) return;
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getsockname(fd, (struct sockaddr *)&ss, &slen) != 0 || ss.ss_family != addr->sa_family ||
        ohos_addr_port((struct sockaddr *)&ss, slen) != 0) {
        return;
    }
    struct sockaddr_storage local;
    if (len > sizeof(local)) return;
    memcpy(&local, addr, len);
    if (addr->sa_family == AF_INET) ((struct sockaddr_in *)&local)->sin_port = 0;
    else ((struct sockaddr_in6 *)&local)->sin6_port = 0;
    int saved = errno;
    if (real_bind && real_bind(fd, (struct sockaddr *)&local, len) == 0) {
        ohos_record_port(fd, 0);
    }
    errno = saved;
}

int bind(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    RESOLVE(real_bind, int (*)(int, const struct sockaddr *, socklen_t), "bind");
    struct sockaddr_un un;
    socklen_t newlen = addrlen;
    const struct sockaddr *ta = translate_sockaddr_un(addr, addrlen, &un, &newlen);
    int r = real_bind(sockfd, ta, newlen);
    if (r == 0 && ta && ta->sa_family != AF_UNIX) ohos_record_port(sockfd, 0);
    return r;
}

int listen(int sockfd, int backlog) {
    RESOLVE(real_listen, int (*)(int, int), "listen");
    int r = real_listen(sockfd, backlog);
    if (r == 0) ohos_record_port(sockfd, 0);
    return r;
}

int connect(int sockfd, const struct sockaddr *addr, socklen_t addrlen) {
    RESOLVE(real_connect, int (*)(int, const struct sockaddr *, socklen_t), "connect");
    RESOLVE(real_bind, int (*)(int, const struct sockaddr *, socklen_t), "bind");
    struct sockaddr_un un;
    socklen_t newlen = addrlen;
    const struct sockaddr *ta = translate_sockaddr_un(addr, addrlen, &un, &newlen);
    unsigned peer = 0;
    if (ta && ta->sa_family != AF_UNIX && ohos_loopback_family(ta, newlen)) {
        ohos_bind_before_loopback_connect(sockfd, ta, newlen);
        peer = ohos_addr_port(ta, newlen);
        if (peer) ohos_record_port(sockfd, peer);
    }
    int r = real_connect(sockfd, ta, newlen);
    if (peer && (r == 0 || errno == EINPROGRESS)) {
        int saved = errno;
        ohos_record_port(sockfd, peer);
        errno = saved;
    }
    return r;
}

int accept4(int sockfd, struct sockaddr *addr, socklen_t *addrlen, int flags) {
    RESOLVE(real_accept4, int (*)(int, struct sockaddr *, socklen_t *, int), "accept4");
    int r = real_accept4(sockfd, addr, addrlen, flags);
    if (r >= 0) {
        int saved = errno;
        ohos_record_port(r, ohos_peer_port(r));
        errno = saved;
    }
    return r;
}

int accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen) {
    RESOLVE(real_accept, int (*)(int, struct sockaddr *, socklen_t *), "accept");
    int r = real_accept(sockfd, addr, addrlen);
    if (r >= 0) {
        int saved = errno;
        ohos_record_port(r, ohos_peer_port(r));
        errno = saved;
    }
    return r;
}

void *dlopen(const char *filename, int flags) {
    RESOLVE(real_dlopen, void *(*)(const char *, int), "dlopen");
    if (!filename) return real_dlopen(filename, flags);
    char buf[PATH_MAX];
    const char *tp = translate_path(filename, buf, sizeof(buf));
    trace_log("[DLOPEN] pid=%d %s\n", (int)getpid(), tp);
    return real_dlopen(tp, flags);
}

void *dlmopen(Lmid_t lmid, const char *filename, int flags) {
    RESOLVE(real_dlmopen, void *(*)(Lmid_t, const char *, int), "dlmopen");
    if (!filename) return real_dlmopen(lmid, filename, flags);
    char buf[PATH_MAX];
    return real_dlmopen(lmid, translate_path(filename, buf, sizeof(buf)), flags);
}

/* --- Exec / Spawn Wrapping --- */

static int ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) return 0;
    size_t sl = strlen(s), xl = strlen(suffix);
    return sl >= xl && strcmp(s + sl - xl, suffix) == 0;
}

static int lookup_in_path(const char *file, char *out, size_t size) {
    if (!file || !*file) return 0;
    if (strchr(file, '/')) return snprintf(out, size, "%s", file) < (int)size;
    const char *paths = getenv("PATH");
    if (!paths) paths = "/bin:/usr/bin";
    for (const char *p = paths;;) {
        const char *end = strchrnul(p, ':');
        int n = (end > p) ? snprintf(out, size, "%.*s/%s", (int)(end - p), p, file)
                          : snprintf(out, size, "%s", file);
        if (n > 0 && n < (int)size) {
            char tbuf[PATH_MAX];
            const char *tp = translate_path(out, tbuf, sizeof(tbuf));
            struct stat st;
            if (stat(tp, &st) == 0 && S_ISREG(st.st_mode)) {
                snprintf(out, size, "%s", tp);
                return 1;
            }
        }
        if (!*end) return 0;
        p = end + 1;
    }
}

static int inspect_target(const char *path, int *is_arm64_glibc, int *is_bash_script) {
    *is_arm64_glibc = 0;
    *is_bash_script = 0;
    RESOLVE(real_open, int (*)(const char *, int, ...), "open");
    int fd = real_open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n < 4) return 0;
    if (buf[0] == '#' && buf[1] == '!') {
        if ((n > 11 && strncmp((char *)buf, "#!/bin/bash", 11) == 0) ||
            (n > 19 && strncmp((char *)buf, "#!/usr/bin/env bash", 19) == 0)) {
            *is_bash_script = 1;
        }
        return 0;
    }
    if (n >= (ssize_t)sizeof(Elf64_Ehdr) && memcmp(buf, ELFMAG, SELFMAG) == 0 &&
        buf[EI_CLASS] == ELFCLASS64) {
        Elf64_Ehdr *eh = (Elf64_Ehdr *)buf;
        if (eh->e_machine == EM_AARCH64 && eh->e_phoff + eh->e_phnum * sizeof(Elf64_Phdr) <= (size_t)n) {
            Elf64_Phdr *ph = (Elf64_Phdr *)(buf + eh->e_phoff);
            for (int i = 0; i < eh->e_phnum; i++) {
                if (ph[i].p_type == PT_INTERP && ph[i].p_offset + ph[i].p_filesz <= (size_t)n) {
                    const char *interp = (const char *)(buf + ph[i].p_offset);
                    if (strstr(interp, "ld-linux-aarch64.so.1") != NULL) {
                        *is_arm64_glibc = 1;
                    }
                    break;
                }
            }
        }
    }
    return 0;
}

static char *const *build_env_with_defaults(char *const envp[], int add_kopper, const char *main_exe, int strip_for_musl) {
    static const char *const keep_keys[] = {
        "LD_PRELOAD=", "GLIBC_TUNABLES=", "DD_SYSV_DIR=",
        "OHOS_STEAM_TMP=", "OHOS_STEAM_SYSROOT=", "OHOS_GLIBC_LD=",
        "OHOS_PRELOAD_SO=", "OHOS_LIBRARY_PATH=", "TMPDIR="
    };
    int count = 0;
    while (envp && envp[count]) count++;
    int max_out = count + 16;
    char **out = calloc((size_t)max_out, sizeof(char *));
    if (!out) return envp;
    int n = 0;
    int has_kopper = 0;
    int seen_key[9] = {0};
    for (int i = 0; i < count; i++) {
        if (main_exe && strncmp(envp[i], "OHOS_MAIN_EXE=", 14) == 0) continue;
        if (strip_for_musl &&
            (strncmp(envp[i], "LD_PRELOAD=", 11) == 0 ||
             strncmp(envp[i], "LD_LIBRARY_PATH=", 16) == 0 ||
             strncmp(envp[i], "LD_AUDIT=", 9) == 0)) {
            continue;
        }
        if (strncmp(envp[i], "LIBGL_KOPPER_DISABLE=", 21) == 0) has_kopper = 1;
        for (int k = 0; k < 9; k++) {
            if (strncmp(envp[i], keep_keys[k], strlen(keep_keys[k])) == 0) seen_key[k] = 1;
        }
        out[n++] = envp[i];
    }
    if (main_exe && *main_exe) {
        char *kv = malloc(15 + strlen(main_exe));
        if (kv) {
            sprintf(kv, "OHOS_MAIN_EXE=%s", main_exe);
            out[n++] = kv;
        }
    }
    if (add_kopper && !has_kopper) {
        out[n++] = "LIBGL_KOPPER_DISABLE=true";
    }
    for (int k = 0; k < 9; k++) {
        if (strip_for_musl && k == 0) continue; /* never propagate glibc LD_PRELOAD into OHOS musl binaries */
        if (!seen_key[k]) {
            size_t kl = strlen(keep_keys[k]) - 1;
            char name[64];
            memcpy(name, keep_keys[k], kl);
            name[kl] = '\0';
            const char *val = getenv(name);
            if (val && *val) {
                char *kv = malloc(kl + 2 + strlen(val));
                if (kv) {
                    sprintf(kv, "%s=%s", name, val);
                    out[n++] = kv;
                }
            }
        }
    }
    out[n] = NULL;
    return out;
}

static char *format_lsof_printf_cmd(const char *tcp_spec, unsigned port) {
    if (port == 0) return NULL;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/p%u", ohos_net_dir(), port);
    RESOLVE(real_fopen, FILE *(*)(const char *, const char *), "fopen");
    FILE *f = real_fopen ? real_fopen(path, "r") : NULL;
    if (!f) {
        return strdup("false");
    }
    int pid = 0, ppid = 0, uid = 0, fd = 0, family = AF_INET;
    unsigned peer = 0;
    unsigned long long ino = 0;
    int got = fscanf(f, "%d %d %d %u %d %llu %d", &pid, &ppid, &uid, &peer, &fd, &ino, &family);
    fclose(f);
    if (got < 4 || pid <= 0) {
        return strdup("false");
    }
    int is_v6 = (tcp_spec && strchr(tcp_spec, '[') != NULL) || (family == AF_INET6 && (!tcp_spec || !strstr(tcp_spec, "127.0.0.1")));
    const char *host = is_v6 ? "[::1]" : "127.0.0.1";
    char *out = malloc(256);
    if (!out) return NULL;
    if (peer > 0) {
        snprintf(out, 256, "printf 'p%d\\nR%d\\nu%d\\nn%s:%u->%s:%u\\n'",
                 pid, ppid, uid, host, port, host, peer);
    } else {
        snprintf(out, 256, "printf 'p%d\\nR%d\\nu%d\\nn%s:%u\\n'",
                 pid, ppid, uid, host, port);
    }
    trace_log("[LSOF] pid=%d port=%u -> %s\n", (int)getpid(), port, out);
    return out;
}

static unsigned parse_lsof_port_arg(const char *s, const char **tcp_spec_out) {
    if (!s) return 0;
    const char *tcp = strstr(s, "TCP@");
    const char *scan = tcp ? tcp + 4 : s;
    const char *colon = strrchr(scan, ':');
    if (!colon || !colon[1]) return 0;
    char *end = NULL;
    unsigned long p = strtoul(colon + 1, &end, 10);
    if (end == colon + 1 || p == 0 || p > 65535) return 0;
    if (tcp_spec_out) *tcp_spec_out = tcp ? tcp : scan;
    return (unsigned)p;
}

static char *rewrite_lsof_cmd(const char *cmd) {
    if (!cmd) return NULL;
    if (strncmp(cmd, "which lsof", 10) == 0) {
        return strdup("true");
    }
    const char *p = cmd;
    while (*p == ' ' || *p == '\t') p++;
    const char *tok_end = p;
    while (*tok_end && *tok_end != ' ' && *tok_end != '\t') tok_end++;
    size_t tok_len = (size_t)(tok_end - p);
    int is_lsof = (tok_len == 4 && memcmp(p, "lsof", 4) == 0) ||
                  (tok_len > 5 && memcmp(tok_end - 5, "/lsof", 5) == 0);
    if (!is_lsof) return NULL;
    const char *tcp = strstr(cmd, "TCP@");
    if (!tcp) return NULL;
    const char *spec = NULL;
    unsigned port = parse_lsof_port_arg(tcp, &spec);
    if (port == 0) return strdup("false");
    return format_lsof_printf_cmd(spec, port);
}

static char *rewrite_shell_cmd(const char *cmd) {
    if (!cmd) return NULL;
    char *lsof_cmd = rewrite_lsof_cmd(cmd);
    if (lsof_cmd) return lsof_cmd;
    const char *ld_so = get_cfg("OHOS_GLIBC_LD", DEFAULT_GLIBC_LD);
    const char *preload_so = get_cfg("OHOS_PRELOAD_SO", DEFAULT_PRELOAD_SO);
    const char *lib_path = get_cfg("OHOS_LIBRARY_PATH", DEFAULT_LIBRARY_PATH);
    const char *sysroot = get_cfg("OHOS_STEAM_SYSROOT", DEFAULT_STEAM_SYSROOT);

    /* 1. /usr/bin/xkbcomp */
    const char *needle = "/usr/bin/xkbcomp";
    const char *p = strstr(cmd, needle);
    if (p) {
        size_t prefix_len = (size_t)(p - cmd);
        const char *rest = p + strlen(needle);
        size_t out_sz = strlen(cmd) + strlen(ld_so) + strlen(preload_so) + strlen(lib_path) + strlen(sysroot) + 128;
        char *out = malloc(out_sz);
        if (!out) return NULL;
        if (prefix_len > 0 && (cmd[prefix_len - 1] == '"' || cmd[prefix_len - 1] == '\'')) {
            char q = cmd[prefix_len - 1];
            if (*rest == q) rest++;
            snprintf(out, out_sz, "%.*s%s --preload %s --library-path %s %s/usr/bin/xkbcomp%s",
                     (int)(prefix_len - 1), cmd, ld_so, preload_so, lib_path, sysroot, rest);
        } else {
            snprintf(out, out_sz, "%.*s%s --preload %s --library-path %s %s/usr/bin/xkbcomp%s",
                     (int)prefix_len, cmd, ld_so, preload_so, lib_path, sysroot, rest);
        }
        return out;
    }

    /* 2. steamwebhelper.sh */
    const char *wh_sh = strstr(cmd, "/steamwebhelper.sh");
    if (wh_sh) {
        const char *start = wh_sh;
        while (start > cmd && start[-1] != ' ' && start[-1] != '\t' && start[-1] != '"' && start[-1] != '\'') {
            start--;
        }
        size_t dir_len = (size_t)(wh_sh - start);
        const char *rest = wh_sh + strlen("/steamwebhelper.sh");
        if (*rest == '"' || *rest == '\'') rest++;
        const char *wh_flags = getenv("OHOS_WEBHELPER_FLAGS");
        if (!wh_flags || !*wh_flags) {
            wh_flags = "--no-sandbox --no-zygote --in-process-gpu -AudioServiceOutOfProcess";
        }
        size_t out_sz = strlen(cmd) + dir_len + strlen(ld_so) + strlen(preload_so) + strlen(lib_path) + strlen(wh_flags) + 256;
        char *out = malloc(out_sz);
        if (!out) return NULL;
        snprintf(out, out_sz,
                 "LIBGL_KOPPER_DISABLE=true %s --preload %s --library-path %s %.*s/steamwebhelper %s%s",
                 ld_so, preload_so, lib_path, (int)dir_len, start, wh_flags, rest);
        return out;
    }

    /* 3. Other steamrtarm64 ELF tools invoked via sh -c (e.g. steamsysinfo, vulkandriverquery, gldriverquery)
          Never wrap compatibilitytools.d/proton scripts or Windows .exe paths! */
    const char *rt = strstr(cmd, "/steamrtarm64/");
    if (rt &&
        strstr(cmd, "ld-linux-aarch64.so.1") == NULL &&
        strstr(cmd, "/compatibilitytools.d/") == NULL &&
        strstr(cmd, ".exe") == NULL &&
        strstr(cmd, ".EXE") == NULL) {
        const char *start = rt;
        while (start > cmd && start[-1] != ' ' && start[-1] != '\t') {
            start--;
        }
        size_t prefix_len = (size_t)(start - cmd);
        size_t out_sz = strlen(cmd) + strlen(ld_so) + strlen(preload_so) + strlen(lib_path) + 128;
        char *out = malloc(out_sz);
        if (!out) return NULL;
        snprintf(out, out_sz, "%.*s%s --preload %s --library-path %s %s",
                 (int)prefix_len, cmd, ld_so, preload_so, lib_path, start);
        return out;
    }
    return NULL;
}

static void prepare_exec(const char *orig_path, char *const orig_argv[], char *const orig_envp[],
                         const char **out_exec_path, char *const **out_argv, char *const **out_envp,
                         char *resolved_buf, size_t resolved_sz) {
    if (is_proc_self_exe(orig_path)) {
        const char *main_exe = getenv("OHOS_MAIN_EXE");
        if (main_exe && *main_exe) orig_path = main_exe;
    }
    char tbuf[PATH_MAX];
    const char *tp = translate_path(orig_path, tbuf, sizeof(tbuf));
    snprintf(resolved_buf, resolved_sz, "%s", tp);

    char *const *argv_use = orig_argv;
    int add_kopper = 0;

    if (strcmp(resolved_buf, "lsof") == 0 || ends_with(resolved_buf, "/lsof")) {
        const char *spec = NULL;
        unsigned port = 0;
        for (int i = 1; orig_argv && orig_argv[i]; i++) {
            port = parse_lsof_port_arg(orig_argv[i], &spec);
            if (port) break;
        }
        char *lsof_sh = format_lsof_printf_cmd(spec, port);
        if (lsof_sh) {
            char **sh_argv = calloc(4, sizeof(char *));
            if (sh_argv) {
                sh_argv[0] = "/bin/sh";
                sh_argv[1] = "-c";
                sh_argv[2] = lsof_sh;
                sh_argv[3] = NULL;
                *out_exec_path = "/bin/sh";
                *out_argv = sh_argv;
                *out_envp = build_env_with_defaults(orig_envp, 0, NULL, 1);
                return;
            }
            free(lsof_sh);
        }
    }

    if ((strcmp(resolved_buf, "/bin/sh") == 0 || ends_with(resolved_buf, "/sh") || ends_with(resolved_buf, "/bash")) &&
        orig_argv && orig_argv[1] && strcmp(orig_argv[1], "-c") == 0 && orig_argv[2]) {
        char *rewritten = rewrite_shell_cmd(orig_argv[2]);
        if (rewritten) {
            int ac = 0;
            while (orig_argv[ac]) ac++;
            char **new_args = calloc((size_t)(ac + 1), sizeof(char *));
            if (new_args) {
                for (int i = 0; i < ac; i++) new_args[i] = orig_argv[i];
                new_args[2] = rewritten;
                new_args[ac] = NULL;
                argv_use = new_args;
            }
        }
    }

    /* Check for steamwebhelper.sh direct invocation or sh/bash wrapper */
    const char *webhelper_sh_path = NULL;
    int arg_start = 1;
    if (ends_with(resolved_buf, "/steamwebhelper.sh")) {
        webhelper_sh_path = resolved_buf;
        arg_start = 1;
    } else if ((strcmp(resolved_buf, "/bin/sh") == 0 || ends_with(resolved_buf, "/sh") || ends_with(resolved_buf, "/bash")) &&
               orig_argv && orig_argv[1] && ends_with(orig_argv[1], "/steamwebhelper.sh")) {
        webhelper_sh_path = orig_argv[1];
        arg_start = 2;
    }

    if (webhelper_sh_path) {
        const char *slash = strrchr(webhelper_sh_path, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - webhelper_sh_path);
            char helper_path[PATH_MAX];
            if (dlen + sizeof("/steamwebhelper") < sizeof(helper_path)) {
                memcpy(helper_path, webhelper_sh_path, dlen);
                strcpy(helper_path + dlen, "/steamwebhelper");
                snprintf(resolved_buf, resolved_sz, "%s", helper_path);
                int ac = 0;
                while (orig_argv && orig_argv[ac]) ac++;
                char **new_args = calloc((size_t)(ac + 2), sizeof(char *));
                if (new_args) {
                    new_args[0] = strdup(helper_path);
                    int k = 1;
                    for (int i = arg_start; i < ac; i++) new_args[k++] = orig_argv[i];
                    new_args[k] = NULL;
                    argv_use = new_args;
                    add_kopper = 1;
                }
            }
        }
    }

    int is_arm64_glibc = 0, is_bash_script = 0;
    inspect_target(resolved_buf, &is_arm64_glibc, &is_bash_script);

    if (is_arm64_glibc) {
        char *const *env_use = build_env_with_defaults(orig_envp, add_kopper, resolved_buf, 0);
        char *const *web_argv = dd_webhelper_argv(resolved_buf, argv_use, env_use);
        const char *ld_so = get_cfg("OHOS_GLIBC_LD", DEFAULT_GLIBC_LD);
        const char *preload_so = get_cfg("OHOS_PRELOAD_SO", DEFAULT_PRELOAD_SO);
        const char *lib_path = get_cfg("OHOS_LIBRARY_PATH", DEFAULT_LIBRARY_PATH);

        int wc = 0;
        while (web_argv && web_argv[wc]) wc++;
        /* [ld_so, "--argv0", orig0, "--preload", preload_so, "--library-path", lib_path, target, web_argv[1..]] */
        char **wrapped = calloc((size_t)(wc + 9), sizeof(char *));
        if (wrapped) {
            int n = 0;
            wrapped[n++] = (char *)ld_so;
            wrapped[n++] = "--argv0";
            wrapped[n++] = (web_argv && web_argv[0]) ? web_argv[0] : resolved_buf;
            wrapped[n++] = "--preload";
            wrapped[n++] = (char *)preload_so;
            wrapped[n++] = "--library-path";
            wrapped[n++] = (char *)lib_path;
            wrapped[n++] = resolved_buf;
            for (int i = 1; i < wc; i++) wrapped[n++] = web_argv[i];
            wrapped[n] = NULL;
            *out_exec_path = ld_so;
            *out_argv = wrapped;
            *out_envp = env_use;
            return;
        }
    }

    if (is_bash_script) {
        int ac = 0;
        while (argv_use && argv_use[ac]) ac++;
        char **sh_argv = calloc((size_t)(ac + 2), sizeof(char *));
        if (sh_argv) {
            sh_argv[0] = "/bin/sh";
            sh_argv[1] = resolved_buf;
            for (int i = 1; i < ac; i++) sh_argv[i + 1] = argv_use[i];
            sh_argv[ac + 1] = NULL;
            *out_exec_path = "/bin/sh";
            *out_argv = sh_argv;
            *out_envp = build_env_with_defaults(orig_envp, add_kopper, NULL, 1);
            return;
        }
    }

    *out_exec_path = resolved_buf;
    *out_argv = argv_use;
    *out_envp = build_env_with_defaults(orig_envp, add_kopper, NULL, 1);
}

int execve(const char *path, char *const argv[], char *const envp[]) {
    RESOLVE(real_execve, int (*)(const char *, char *const[], char *const[]), "execve");
    const char *exec_path = NULL;
    char *const *exec_argv = NULL;
    char *const *exec_envp = NULL;
    char resolved[PATH_MAX];
    prepare_exec(path, argv, envp, &exec_path, &exec_argv, &exec_envp, resolved, sizeof(resolved));
    trace_log("[EXECVE] pid=%d path=%s -> %s argv0=%s argv1=%s argv2=%s\n",
              (int)getpid(), path, exec_path,
              (exec_argv && exec_argv[0]) ? exec_argv[0] : "(null)",
              (exec_argv && exec_argv[0] && exec_argv[1]) ? exec_argv[1] : "",
              (exec_argv && exec_argv[0] && exec_argv[1] && exec_argv[2]) ? exec_argv[2] : "");
    return real_execve(exec_path, exec_argv, exec_envp);
}

int execv(const char *path, char *const argv[]) {
    return execve(path, argv, environ);
}

int execvpe(const char *file, char *const argv[], char *const envp[]) {
    char found[PATH_MAX];
    if (!lookup_in_path(file, found, sizeof(found))) {
        errno = ENOENT;
        return -1;
    }
    return execve(found, argv, envp);
}

int execvp(const char *file, char *const argv[]) {
    return execvpe(file, argv, environ);
}

int execl(const char *path, const char *arg, ...) {
    va_list ap;
    int argc = 1;
    va_start(ap, arg);
    while (va_arg(ap, char *) != NULL) argc++;
    va_end(ap);
    char **argv = calloc((size_t)(argc + 1), sizeof(char *));
    if (!argv) { errno = ENOMEM; return -1; }
    argv[0] = (char *)arg;
    va_start(ap, arg);
    for (int i = 1; i <= argc; i++) argv[i] = va_arg(ap, char *);
    va_end(ap);
    int r = execve(path, argv, environ);
    free(argv);
    return r;
}

int execlp(const char *file, const char *arg, ...) {
    va_list ap;
    int argc = 1;
    va_start(ap, arg);
    while (va_arg(ap, char *) != NULL) argc++;
    va_end(ap);
    char **argv = calloc((size_t)(argc + 1), sizeof(char *));
    if (!argv) { errno = ENOMEM; return -1; }
    argv[0] = (char *)arg;
    va_start(ap, arg);
    for (int i = 1; i <= argc; i++) argv[i] = va_arg(ap, char *);
    va_end(ap);
    int r = execvp(file, argv);
    free(argv);
    return r;
}

int execle(const char *path, const char *arg, ...) {
    va_list ap;
    int argc = 1;
    va_start(ap, arg);
    while (va_arg(ap, char *) != NULL) argc++;
    char *const *envp = va_arg(ap, char *const *);
    va_end(ap);
    char **argv = calloc((size_t)(argc + 1), sizeof(char *));
    if (!argv) { errno = ENOMEM; return -1; }
    argv[0] = (char *)arg;
    va_start(ap, arg);
    for (int i = 1; i <= argc; i++) argv[i] = va_arg(ap, char *);
    va_end(ap);
    int r = execve(path, argv, envp);
    free(argv);
    return r;
}

int posix_spawn(pid_t *pid, const char *path,
                const posix_spawn_file_actions_t *file_actions,
                const posix_spawnattr_t *attrp,
                char *const argv[], char *const envp[]) {
    RESOLVE(real_posix_spawn,
            int (*)(pid_t *, const char *, const posix_spawn_file_actions_t *,
                    const posix_spawnattr_t *, char *const[], char *const[]),
            "posix_spawn");
    const char *exec_path = NULL;
    char *const *exec_argv = NULL;
    char *const *exec_envp = NULL;
    char resolved[PATH_MAX];
    prepare_exec(path, argv, envp ? envp : environ, &exec_path, &exec_argv, &exec_envp, resolved, sizeof(resolved));
    return real_posix_spawn(pid, exec_path, file_actions, attrp, exec_argv, exec_envp);
}

int posix_spawnp(pid_t *pid, const char *file,
                 const posix_spawn_file_actions_t *file_actions,
                 const posix_spawnattr_t *attrp,
                 char *const argv[], char *const envp[]) {
    char found[PATH_MAX];
    if (!lookup_in_path(file, found, sizeof(found))) {
        return ENOENT;
    }
    return posix_spawn(pid, found, file_actions, attrp, argv, envp);
}

FILE *popen(const char *command, const char *type) {
    RESOLVE(real_popen, FILE *(*)(const char *, const char *), "popen");
    char *rewritten = rewrite_shell_cmd(command);
    if (rewritten) {
        FILE *f = real_popen(rewritten, type);
        free(rewritten);
        return f;
    }
    return real_popen(command, type);
}

int system(const char *command) {
    RESOLVE(real_system, int (*)(const char *), "system");
    char *rewritten = rewrite_shell_cmd(command);
    if (rewritten) {
        int r = real_system(rewritten);
        free(rewritten);
        return r;
    }
    return real_system(command);
}

/* ------------------------------------------------------------------------- *
 * xcb_put_image: bounce large uploads out of GPU-shared memory.
 *
 * Mesa's software X11 WSI hands the mapped blit buffer straight to
 * xcb_put_image(). Under Venus that buffer is Maleoon HOST_COHERENT memory,
 * mapped Normal-NC; the kernel's copy_from_user() reads it at ~0.24 GB/s, so a
 * 1080p frame blocks in writev() for ~34 ms. LDNP pulls the same bytes into
 * cached memory in ~2 ms and the socket write then takes ~1.4 ms.
 * ------------------------------------------------------------------------- */
#define HD_PUT_IMAGE_BOUNCE_MIN (64u * 1024u)

typedef struct { unsigned int sequence; } hd_xcb_void_cookie_t;
typedef hd_xcb_void_cookie_t (*hd_xcb_put_image_fn)(
    void *, uint8_t, uint32_t, uint32_t, uint16_t, uint16_t, int16_t, int16_t,
    uint8_t, uint8_t, uint32_t, const uint8_t *);

struct hd_bounce {
    size_t cap;
    uint8_t *data;
};

static pthread_key_t g_bounce_key;
static pthread_once_t g_bounce_once = PTHREAD_ONCE_INIT;

static void hd_bounce_free(void *p) {
    struct hd_bounce *b = p;
    if (b) {
        free(b->data);
        free(b);
    }
}

static void hd_bounce_key_init(void) {
    pthread_key_create(&g_bounce_key, hd_bounce_free);
}

static uint8_t *hd_bounce_get(size_t len) {
    pthread_once(&g_bounce_once, hd_bounce_key_init);
    struct hd_bounce *b = pthread_getspecific(g_bounce_key);
    if (!b) {
        b = calloc(1, sizeof(*b));
        if (!b) return NULL;
        pthread_setspecific(g_bounce_key, b);
    }
    if (b->cap < len) {
        void *p = NULL;
        size_t cap = (len + 4095) & ~(size_t)4095;
        if (posix_memalign(&p, 64, cap) != 0) return NULL;
        free(b->data);
        b->data = p;
        b->cap = cap;
    }
    return b->data;
}

static void hd_copy_from_nc(uint8_t *dst, const uint8_t *src, size_t len) {
    size_t blocks = len / 64;
    size_t tail = len % 64;
    if (blocks) {
        __asm__ volatile(
            "1:\n"
            "ldnp q0, q1, [%1]\n"
            "ldnp q2, q3, [%1, #32]\n"
            "add %1, %1, #64\n"
            "stp q0, q1, [%0]\n"
            "stp q2, q3, [%0, #32]\n"
            "add %0, %0, #64\n"
            "subs %2, %2, #1\n"
            "b.ne 1b\n"
            : "+r"(dst), "+r"(src), "+r"(blocks)
            :
            : "v0", "v1", "v2", "v3", "memory", "cc");
    }
    if (tail) memcpy(dst, src, tail);
}

__attribute__((visibility("default")))
hd_xcb_void_cookie_t xcb_put_image(void *c, uint8_t format, uint32_t drawable, uint32_t gc,
                                   uint16_t width, uint16_t height, int16_t dst_x, int16_t dst_y,
                                   uint8_t left_pad, uint8_t depth, uint32_t data_len,
                                   const uint8_t *data) {
    static hd_xcb_put_image_fn real_fn;
    hd_xcb_put_image_fn fn = __atomic_load_n(&real_fn, __ATOMIC_ACQUIRE);
    if (!fn) {
        fn = (hd_xcb_put_image_fn)dlsym(RTLD_NEXT, "xcb_put_image");
        if (!fn) {
            void *lib = dlopen("libxcb.so.1", RTLD_NOW | RTLD_LOCAL);
            if (lib) fn = (hd_xcb_put_image_fn)dlsym(lib, "xcb_put_image");
        }
        if (!fn) {
            hd_xcb_void_cookie_t none = { 0 };
            return none;
        }
        __atomic_store_n(&real_fn, fn, __ATOMIC_RELEASE);
    }
    if (data && data_len >= HD_PUT_IMAGE_BOUNCE_MIN) {
        uint8_t *bounce = hd_bounce_get(data_len);
        if (bounce) {
            hd_copy_from_nc(bounce, data, data_len);
            data = bounce;
        }
    }
    return fn(c, format, drawable, gc, width, height, dst_x, dst_y, left_pad, depth, data_len, data);
}
