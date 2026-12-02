// In-app capability probe: what an ordinary HAP may do (JIT, exec, Vulkan).
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <pthread.h>
#include <vulkan/vulkan.h>
#include <hilog/log.h>

static char *g_out;
static size_t g_len, g_cap;

static void outf(const char *fmt, ...) {
    va_list ap;
    char tmp[2048];
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof tmp) n = sizeof tmp - 1;
    if (g_len + n + 1 > g_cap) {
        g_cap = (g_len + n + 1) * 2;
        g_out = realloc(g_out, g_cap);
    }
    memcpy(g_out + g_len, tmp, n);
    g_len += n;
    g_out[g_len] = 0;
    OH_LOG_Print(LOG_APP, LOG_INFO, 0x4844, "HDLIVE", "%{public}s", tmp);
}

#define REPORT(name, ok, fmt, ...) outf("%-30s %s " fmt "\n", name, (ok) ? "OK  " : "FAIL", ##__VA_ARGS__)

static sigjmp_buf jb;
static volatile int got_sig;
static void on_sig(int s) { got_sig = s; siglongjmp(jb, 1); }
static const uint32_t code42[] = {0x52800540, 0xd65f03c0};

static int run_code(void *p) {
    struct sigaction sa = {0}, o1, o2, o3;
    sa.sa_handler = on_sig;
    sigaction(SIGSEGV, &sa, &o1);
    sigaction(SIGBUS, &sa, &o2);
    sigaction(SIGILL, &sa, &o3);
    int r;
    got_sig = 0;
    if (sigsetjmp(jb, 1)) r = -1000 - got_sig;
    else {
        __builtin___clear_cache((char *)p, (char *)p + sizeof(code42));
        r = ((int (*)(void))p)();
    }
    sigaction(SIGSEGV, &o1, 0);
    sigaction(SIGBUS, &o2, 0);
    sigaction(SIGILL, &o3, 0);
    return r;
}

static void run_child(const char *label, char *const argv[]) {
    int pfd[2];
    if (pipe(pfd)) { REPORT(label, 0, "pipe %s", strerror(errno)); return; }
    pid_t pid = fork();
    if (pid < 0) { REPORT(label, 0, "fork %s", strerror(errno)); return; }
    if (pid == 0) {
        dup2(pfd[1], 1);
        dup2(pfd[1], 2);
        close(pfd[0]);
        execv(argv[0], argv);
        dprintf(1, "execv(%s) failed: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    close(pfd[1]);
    char buf[4096];
    outf("---- %s: %s\n", label, argv[0]);
    ssize_t n;
    size_t total = 0;
    while ((n = read(pfd[0], buf, sizeof buf - 1)) > 0) {
        buf[n] = 0;
        if (total < 16384) outf("%s", buf);
        total += n;
    }
    close(pfd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    outf("---- %s status: exited=%d code=%d signaled=%d sig=%d\n", label, WIFEXITED(st), WEXITSTATUS(st), WIFSIGNALED(st), WTERMSIG(st));
}

static void vk_probe(void) {
    VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    VkInstance inst;
    VkResult r = vkCreateInstance(&ci, NULL, &inst);
    if (r) { REPORT("vkCreateInstance", 0, "%d", r); return; }
    uint32_t pc = 0;
    vkEnumeratePhysicalDevices(inst, &pc, NULL);
    VkPhysicalDevice pd[4];
    if (pc > 4) pc = 4;
    vkEnumeratePhysicalDevices(inst, &pc, pd);
    for (uint32_t i = 0; i < pc; i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd[i], &p);
        REPORT("vk physical device", 1, "%s api %u.%u", p.deviceName, VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion));
    }
    vkDestroyInstance(inst, NULL);
}

static void copy_file(const char *from, const char *to) {
    int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    char buf[65536];
    ssize_t n;
    while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof buf)) > 0) write(out, buf, n);
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    chmod(to, 0755);
}


static void jit_variants(void) {
    unsigned long bits[] = {0, 0x40, 0x80, 0x200, 0x400, 0x1000, 0x200000, 0x400000, 0x800000, 0x1000000, 0x2000000, 0x4000000, 0x8000000};
    for (unsigned i = 0; i < sizeof bits / sizeof *bits; i++) {
        errno = 0;
        void *q = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | bits[i], -1, 0);
        int e1 = errno;
        int r = -1;
        if (q != MAP_FAILED) {
            // Execute in a forked child: a fault must not take down the app.
            pid_t pid = fork();
            if (pid == 0) {
                memcpy(q, code42, sizeof code42);
                __builtin___clear_cache((char *)q, (char *)q + sizeof code42);
                _exit(((int (*)(void))q)());
            }
            int st = 0;
            waitpid(pid, &st, 0);
            r = WIFEXITED(st) ? WEXITSTATUS(st) : -1000 - WTERMSIG(st);
            munmap(q, 4096);
        }
        errno = 0;
        void *q2 = mmap(0, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | bits[i], -1, 0);
        int e2 = errno;
        if (q2 != MAP_FAILED) munmap(q2, 4096);
        errno = 0;
        void *q3 = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | bits[i], -1, 0);
        int m3 = -2, e3 = 0;
        if (q3 != MAP_FAILED) { m3 = mprotect(q3, 4096, PROT_READ | PROT_EXEC); e3 = errno; munmap(q3, 4096); }
        outf("jit flag %#9lx: RWX %s(%d) ret=%d | RX %s(%d) | RW->RX %d(%d)\n", bits[i], q == MAP_FAILED ? "fail" : "ok", e1, r, q2 == MAP_FAILED ? "fail" : "ok", e2, m3, e3);
    }
    errno = 0;
    void *s1 = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    REPORT("mmap shared anon RWX", s1 != MAP_FAILED, "%s", strerror(errno));
    // The in-app RW->RX path of probe 1 too, but executed in a child.
    void *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(p, code42, sizeof code42);
    int m = mprotect(p, 4096, PROT_READ | PROT_EXEC);
    outf("plain RW->RX mprotect=%d errno=%d\n", m, m ? errno : 0);
}


static int exec_in_child(void *q) {
    pid_t pid = fork();
    if (pid == 0) {
        __builtin___clear_cache((char *)q, (char *)q + sizeof code42);
        _exit(((int (*)(void))q)());
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1000 - WTERMSIG(st);
}

static void maps_line(void *addr) {
    FILE *f = fopen("/proc/self/maps", "r");
    char l[512];
    unsigned long a = (unsigned long)addr;
    while (f && fgets(l, sizeof l, f)) {
        unsigned long lo, hi;
        if (sscanf(l, "%lx-%lx", &lo, &hi) == 2 && a >= lo && a < hi) { outf("    maps: %s", l); break; }
    }
    if (f) fclose(f);
}

static void jit_sequences(void) {
    const int MX = 0x1000;
    // a) RW(MX) -> write -> RX
    void *a = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MX, -1, 0);
    memcpy(a, code42, sizeof code42);
    int ma = mprotect(a, 4096, PROT_READ | PROT_EXEC);
    outf("a) RW(MX)->RX mprotect=%d errno=%d exec=%d\n", ma, ma ? errno : 0, ma ? -1 : exec_in_child(a));
    maps_line(a);
    // b) RX(MX) -> RW -> write -> RX
    void *b = mmap(0, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MX, -1, 0);
    int mb1 = mprotect(b, 4096, PROT_READ | PROT_WRITE);
    if (!mb1) memcpy(b, code42, sizeof code42);
    int mb2 = mprotect(b, 4096, PROT_READ | PROT_EXEC);
    outf("b) RX(MX)->RW %d ->RX %d exec=%d\n", mb1, mb2, (mb1 || mb2) ? -1 : exec_in_child(b));
    maps_line(b);
    // c) RWX(MX) -> write -> RX
    void *c = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MX, -1, 0);
    memcpy(c, code42, sizeof code42);
    maps_line(c);
    int mc = mprotect(c, 4096, PROT_READ | PROT_EXEC);
    outf("c) RWX(MX)->RX mprotect=%d exec=%d\n", mc, mc ? -1 : exec_in_child(c));
    maps_line(c);
    // d) RWX(MX) exec directly, but in parent-mapped region executed by child
    void *d = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MX, -1, 0);
    memcpy(d, code42, sizeof code42);
    outf("d) RWX(MX) exec=%d\n", exec_in_child(d));
    // e) write via /proc/self/mem into RX(MX) region
    void *e = mmap(0, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MX, -1, 0);
    int fd = open("/proc/self/mem", O_RDWR);
    ssize_t w = fd >= 0 ? pwrite(fd, code42, sizeof code42, (off_t)(uintptr_t)e) : -1;
    outf("e) /proc/self/mem write into RX(MX): fd=%d w=%zd errno=%d exec=%d\n", fd, w, errno, w == sizeof code42 ? exec_in_child(e) : -1);
    if (fd >= 0) close(fd);
    // f) MX plus MAP_FIXED at a low address (Wine reserves low memory)
    void *f = mmap((void *)0x140000000ULL, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MX, -1, 0);
    outf("f) MX fixed 0x140000000 -> %p\n", f);
    if (f != MAP_FAILED) { memcpy(f, code42, sizeof code42); mprotect(f, 0x10000, PROT_READ | PROT_EXEC); outf("   exec=%d\n", exec_in_child(f)); }
    // g) large MX region (FEX code cache size)
    void *g = mmap(0, 256 << 20, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MX, -1, 0);
    outf("g) 256MB RWX(MX) -> %p errno=%d\n", g, g == MAP_FAILED ? errno : 0);
    // h) the same in a forked child that maps itself
    pid_t pid = fork();
    if (pid == 0) {
        void *h = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MX, -1, 0);
        memcpy(h, code42, sizeof code42);
        if (mprotect(h, 4096, PROT_READ | PROT_EXEC)) _exit(200);
        __builtin___clear_cache((char *)h, (char *)h + sizeof code42);
        _exit(((int (*)(void))h)());
    }
    int st = 0;
    waitpid(pid, &st, 0);
    outf("h) child-own RW(MX)->RX exec: exited=%d code=%d sig=%d\n", WIFEXITED(st), WEXITSTATUS(st), WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}


#include <sys/prctl.h>
#define JF_OPT 0x6a6974
#define JF_INIT 5
#define JF_IN 3
#define JF_OUT 4
#define JF_CPU 7
#define JF_QUERY 'E'

// Runs fn in a forked child and returns its output lines through a pipe.
static void in_child(const char *label, void (*fn)(int wfd)) {
    int pfd[2];
    pipe(pfd);
    pid_t pid = fork();
    if (pid == 0) { close(pfd[0]); fn(pfd[1]); _exit(0); }
    close(pfd[1]);
    char buf[4096];
    ssize_t n;
    outf("---- %s\n", label);
    while ((n = read(pfd[0], buf, sizeof buf - 1)) > 0) { buf[n] = 0; outf("%s", buf); }
    close(pfd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    outf("---- %s: exited=%d code=%d sig=%d\n", label, WIFEXITED(st), WEXITSTATUS(st), WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}

static void jf_basic(int w) {
    errno = 0; long q = prctl(JF_OPT, JF_QUERY, 0); dprintf(w, "query encaps: %ld errno=%d\n", q, errno);
    errno = 0; long c = prctl(JF_OPT, JF_CPU, 0); dprintf(w, "cpu features: %#lx errno=%d\n", c, errno);
    errno = 0; long i1 = prctl(JF_OPT, JF_INIT, 0); dprintf(w, "init#1: %ld errno=%d\n", i1, errno);
    errno = 0; long i2 = prctl(JF_OPT, JF_INIT, 0); dprintf(w, "init#2: %ld errno=%d (EEXIST=17 means supported)\n", i2, errno);
    void *m = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | 0x1000, -1, 0);
    dprintf(w, "mmap fort: %p errno=%d\n", m, m == MAP_FAILED ? errno : 0);
    if (m == MAP_FAILED) return;
    errno = 0; long in = prctl(JF_OPT, JF_IN, 0); dprintf(w, "switch in: %ld errno=%d\n", in, errno);
    memcpy(m, code42, sizeof code42);
    dprintf(w, "write ok\n");
    errno = 0; long out = prctl(JF_OPT, JF_OUT, 0); dprintf(w, "switch out: %ld errno=%d\n", out, errno);
    __builtin___clear_cache((char *)m, (char *)m + sizeof code42);
    int r = ((int (*)(void))m)();
    dprintf(w, "exec ret=%d\n", r);
}

static void jf_fixed_big(int w) {
    prctl(JF_OPT, JF_INIT, 0);
    void *f = mmap((void *)0x140000000ULL, 0x200000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | 0x1000, -1, 0);
    dprintf(w, "fixed fort 0x140000000: %p errno=%d\n", f, f == MAP_FAILED ? errno : 0);
    if (f != MAP_FAILED) {
        prctl(JF_OPT, JF_IN, 0);
        memcpy((char *)f + 0x1000, code42, sizeof code42);
        prctl(JF_OPT, JF_OUT, 0);
        __builtin___clear_cache((char *)f + 0x1000, (char *)f + 0x1000 + 8);
        dprintf(w, "fixed exec ret=%d\n", ((int (*)(void))((char *)f + 0x1000))());
    }
    size_t sizes[] = {16u << 20, 64u << 20, 256u << 20, 1024u << 20};
    for (int i = 0; i < 4; i++) {
        void *b = mmap(0, sizes[i], PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | 0x1000, -1, 0);
        dprintf(w, "fort %zu MB: %p errno=%d\n", sizes[i] >> 20, b, b == MAP_FAILED ? errno : 0);
        if (b != MAP_FAILED) {
            prctl(JF_OPT, JF_IN, 0);
            char *last = (char *)b + sizes[i] - 4096;
            memcpy(last, code42, sizeof code42);
            prctl(JF_OPT, JF_OUT, 0);
            __builtin___clear_cache(last, last + 8);
            dprintf(w, "   exec last page ret=%d\n", ((int (*)(void))last)());
        }
    }
    // mprotect behaviour on fort pages
    void *m = mmap(0, 8192, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | 0x1000, -1, 0);
    errno = 0; int p1 = mprotect(m, 4096, PROT_READ | PROT_EXEC); dprintf(w, "fort mprotect RX: %d errno=%d\n", p1, errno);
    errno = 0; int p2 = mprotect(m, 4096, PROT_READ | PROT_WRITE | PROT_EXEC); dprintf(w, "fort mprotect RWX: %d errno=%d\n", p2, errno);
    errno = 0; int p3 = mprotect(m, 4096, PROT_NONE); dprintf(w, "fort mprotect NONE: %d errno=%d\n", p3, errno);
    errno = 0; int p4 = mprotect(m, 4096, PROT_READ | PROT_WRITE); dprintf(w, "fort mprotect RW: %d errno=%d\n", p4, errno);
    // non-fort anonymous memory converted to fort by MAP_FIXED over it
    void *a = mmap((void *)0x180000000ULL, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    memset(a, 0x11, 0x10000);
    void *a2 = mmap(a, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | 0x1000, -1, 0);
    dprintf(w, "fort over anon (MAP_FIXED): %p errno=%d\n", a2, a2 == MAP_FAILED ? errno : 0);
}

static void *jf_thread_fn(void *arg) {
    void *m = arg;
    // a second thread that did not switch in: execute works, write must fault
    int r = ((int (*)(void))m)();
    return (void *)(long)r;
}

static void jf_threads(int w) {
    prctl(JF_OPT, JF_INIT, 0);
    void *m = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | 0x1000, -1, 0);
    prctl(JF_OPT, JF_IN, 0);
    memcpy(m, code42, sizeof code42);
    __builtin___clear_cache((char *)m, (char *)m + 8);
    // still switched in: can this thread execute?
    int r_in = ((int (*)(void))m)();
    dprintf(w, "exec while switched in: %d\n", r_in);
    pthread_t t;
    void *ret;
    pthread_create(&t, 0, jf_thread_fn, m);
    pthread_join(t, &ret);
    dprintf(w, "other thread exec: %ld\n", (long)ret);
    prctl(JF_OPT, JF_OUT, 0);
    // fork after fort creation: child executes and writes
    pid_t pid = fork();
    if (pid == 0) {
        prctl(JF_OPT, JF_IN, 0);
        ((uint32_t *)m)[0] = 0x52800560; // mov w0,#43
        prctl(JF_OPT, JF_OUT, 0);
        __builtin___clear_cache((char *)m, (char *)m + 8);
        _exit(((int (*)(void))m)());
    }
    int st;
    waitpid(pid, &st, 0);
    dprintf(w, "forked child patch+exec: exited=%d code=%d sig=%d\n", WIFEXITED(st), WEXITSTATUS(st), WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}

static void ls_z(const char *path) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "ls -laZ %s 2>&1 | head -12", path);
    char *a[] = {"/system/bin/sh", "-c", cmd, NULL};
    run_child("ls -Z", a);
}

const char *hd_run_probes2(const char *files_dir, const char *lib_dir) {
    g_len = 0;
    in_child("jitfort basic", jf_basic);
    in_child("jitfort fixed/big/mprotect", jf_fixed_big);
    in_child("jitfort threads/fork", jf_threads);
    return g_out;
    char path[512], path2[512];
    snprintf(path, sizeof path, "%s/hd_libtest.so", files_dir);
    chmod(path, 0755);
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) REPORT("dlopen self-signed .so", 0, "%s", dlerror());
    else { int (*fn)(void) = (int (*)(void))dlsym(h, "hd_answer"); REPORT("dlopen self-signed .so", fn && fn() == 42, "fn=%p", (void *)fn); }

    snprintf(path, sizeof path, "%s/hd_caps", files_dir);
    char *a1[] = {"/system/lib/ld-musl-aarch64.so.1", path, NULL};
    run_child("ld-musl <self-signed exe>", a1);
    char *a1b[] = {"/lib/ld-musl-aarch64.so.1", path, NULL};
    run_child("ld-musl(lib) <self-signed exe>", a1b);

    const char *dirs[] = {"/data/storage/el2/base/files", "/data/storage/el2/base/cache", "/data/storage/el2/base/temp", "/data/storage/el1/base/files", "/data/storage/el2/base/haps/entry/cache"};
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        mkdir(dirs[i], 0771);
        snprintf(path2, sizeof path2, "%s/hd_caps_copy", dirs[i]);
        copy_file(path, path2);
        char *a2[] = {path2, NULL};
        run_child("exec copy", a2);
    }
    ls_z(files_dir);
    ls_z(lib_dir);
    ls_z("/data/storage/el2/base");
    char *a3[] = {"/system/bin/sh", "-c", "cat /proc/self/attr/current; echo; ls -la /dev/encaps /dev/code_sign /dev/xpm 2>&1; cat /proc/self/status | grep -i -E 'seccomp|nonew'", NULL};
    run_child("child info", a3);
    return g_out;
}

const char *hd_run_probes(const char *files_dir, const char *lib_dir) {
    g_len = 0;
    outf("pid=%d uid=%d files=%s libs=%s\n", getpid(), getuid(), files_dir, lib_dir);
    char ctx[128] = {0};
    int cf = open("/proc/self/attr/current", O_RDONLY);
    if (cf >= 0) { read(cf, ctx, sizeof ctx - 1); close(cf); }
    outf("selinux=%s\n", ctx);
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, "Seccomp", 7) || !strncmp(line, "NoNewPrivs", 10) || !strncmp(line, "Cap", 3)) outf("  %s", line);
    if (f) fclose(f);

    void *p = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) REPORT("mmap anon RWX", 0, "%s", strerror(errno));
    else { memcpy(p, code42, sizeof code42); int r = run_code(p); REPORT("mmap anon RWX exec", r == 42, "ret=%d", r); }

    p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(p, code42, sizeof code42);
    if (mprotect(p, 4096, PROT_READ | PROT_EXEC)) REPORT("mprotect RW->RX", 0, "%s", strerror(errno));
    else { int r = run_code(p); REPORT("mprotect RW->RX exec", r == 42, "ret=%d", r); }

    void *lo = mmap((void *)0x10000, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    REPORT("mmap hint 0x10000", lo == (void *)0x10000, "%p", lo);
    void *lo2 = mmap((void *)0x7ffe0000, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    REPORT("mmap fixed 0x7ffe0000", lo2 == (void *)0x7ffe0000, "%p", lo2);

    vk_probe();

    char path[512], path2[512];
    snprintf(path, sizeof path, "%s/hd_caps", files_dir);
    chmod(path, 0755);
    char *a1[] = {path, NULL};
    run_child("exec self-signed in filesDir", a1);

    snprintf(path2, sizeof path2, "%s/hd_vkinfo", files_dir);
    chmod(path2, 0755);
    char *a2[] = {path2, NULL};
    run_child("exec vkinfo in filesDir", a2);

    char *a3[] = {"/system/bin/sh", "-c", "id; ls -la /data/storage/el1/bundle/libs/arm64 | head; echo PATH=$PATH; ls /data/service/hnp 2>&1 | head", NULL};
    run_child("exec system sh", a3);

    snprintf(path, sizeof path, "%s/libhdcaps.so", lib_dir);
    char *a4[] = {path, NULL};
    run_child("exec from bundle libs", a4);

    // dlopen a self-signed .so staged into filesDir (copy of our own lib).
    snprintf(path, sizeof path, "%s/libharmonydeck.so", lib_dir);
    snprintf(path2, sizeof path2, "%s/libcopy.so", files_dir);
    copy_file(path, path2);
    void *h = dlopen(path2, RTLD_NOW | RTLD_LOCAL);
    REPORT("dlopen copy of app lib", h != NULL, "%s", h ? "" : dlerror());
    return g_out;
}

/* ===== M0: can this HAP run a JIT (anonymous writable+executable code) in-process? ===== */
struct m0_thread_arg { void *code; int ret; };
static void *m0_thread(void *a) {
    struct m0_thread_arg *t = a;
    t->ret = run_code(t->code);
    return NULL;
}

static int m0_write_and_run(void *p) {
    memcpy(p, code42, sizeof code42);
    return run_code(p);
}

const char *hd_run_m0(void) {
    g_len = 0;
    int pass = 0, total = 0;
#define M0(name, ok, fmt, ...) do { total++; if (ok) pass++; REPORT(name, ok, fmt, ##__VA_ARGS__); } while (0)
    char ctx[128] = {0};
    int cf = open("/proc/self/attr/current", O_RDONLY);
    if (cf >= 0) { read(cf, ctx, sizeof ctx - 1); close(cf); }
    outf("M0 pid=%d uid=%d selinux=%s\n", getpid(), getuid(), ctx);

    /* 1. anonymous RWX, write then execute (FEX / box64 code cache) */
    errno = 0;
    void *a = mmap(0, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int ra = a == MAP_FAILED ? -1 : m0_write_and_run(a);
    M0("anon RWX write+exec", ra == 42, "map=%s ret=%d", a == MAP_FAILED ? strerror(errno) : "ok", ra);

    /* 2. anonymous RW -> mprotect RX -> execute */
    void *b = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memcpy(b, code42, sizeof code42);
    errno = 0;
    int mb = mprotect(b, 4096, PROT_READ | PROT_EXEC);
    int rb = mb ? -1 : run_code(b);
    M0("anon RW->RX exec", mb == 0 && rb == 42, "mprotect=%d(%s) ret=%d", mb, mb ? strerror(errno) : "", rb);

    /* 3. W^X toggling on one page: RX -> RW, rewrite -> RX, execute again */
    int mc1 = mb ? -1 : mprotect(b, 4096, PROT_READ | PROT_WRITE);
    int mc2 = -1, rc = -1;
    if (mc1 == 0) {
        memcpy(b, code42, sizeof code42);
        mc2 = mprotect(b, 4096, PROT_READ | PROT_EXEC);
        rc = mc2 ? -1 : run_code(b);
    }
    M0("RX->RW->RX rewrite+exec", rc == 42, "rw=%d rx=%d ret=%d", mc1, mc2, rc);

    /* 4. anonymous RW -> mprotect RWX */
    void *d = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    errno = 0;
    int md = mprotect(d, 4096, PROT_READ | PROT_WRITE | PROT_EXEC);
    int rd = md ? -1 : m0_write_and_run(d);
    M0("anon RW->RWX write+exec", rd == 42, "mprotect=%d(%s) ret=%d", md, md ? strerror(errno) : "", rd);

    /* 5. large code cache: 256 MB RWX reserve, run code at its last page */
    size_t big = 256u << 20;
    errno = 0;
    uint8_t *e = mmap(0, big, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    int re = e == MAP_FAILED ? -1 : m0_write_and_run(e + big - 4096);
    M0("256MB RWX reserve+exec", re == 42, "map=%s ret=%d", e == MAP_FAILED ? strerror(errno) : "ok", re);
    if (e != MAP_FAILED) munmap(e, big);

    /* 6. fixed-address RWX (translators place code at chosen addresses) */
    errno = 0;
    void *f = mmap((void *)0x140000000ULL, 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    int rf = f == MAP_FAILED ? -1 : m0_write_and_run(f);
    M0("MAP_FIXED RWX exec", rf == 42, "map=%s ret=%d", f == MAP_FAILED ? strerror(errno) : "ok", rf);
    if (f != MAP_FAILED) munmap(f, 0x10000);

    /* 7. code written by one thread, executed by another */
    struct m0_thread_arg t = { a == MAP_FAILED ? NULL : a, -1 };
    if (t.code) {
        pthread_t th;
        pthread_create(&th, NULL, m0_thread, &t);
        pthread_join(th, NULL);
    }
    M0("exec from second thread", t.ret == 42, "ret=%d", t.ret);

    /* 8. file-backed executable mapping (expected to stay forbidden even with the ACL) */
    int mfd = (int)syscall(SYS_memfd_create, "m0", 0);
    int file_x_errno = -1;
    if (mfd >= 0 && ftruncate(mfd, 4096) == 0) {
        errno = 0;
        void *g = mmap(0, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, mfd, 0);
        file_x_errno = g == MAP_FAILED ? errno : 0;
        if (g != MAP_FAILED) munmap(g, 4096);
    }
    if (mfd >= 0) close(mfd);
    outf("info: file-backed RX mmap errno=%d (%s)\n", file_x_errno, file_x_errno > 0 ? strerror(file_x_errno) : "allowed");

    outf("M0 RESULT: %d/%d %s\n", pass, total, pass == total ? "PASS" : "FAIL");
#undef M0
    return g_out;
}
