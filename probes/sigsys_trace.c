typedef struct {
    int si_signo;
    int si_errno;
    int si_code;
    void *si_addr;
    int si_syscall;
    unsigned int si_arch;
} my_siginfo_t;

typedef struct {
    void (*sa_sigaction)(int, my_siginfo_t *, void *);
    unsigned long sa_flags;
    void (*sa_restorer)(void);
    unsigned long sa_mask;
} my_sigaction_t;

static inline long my_write(int fd, const void *buf, unsigned long count) {
    register long x8 __asm__("x8") = 64; // __NR_write
    register long x0 __asm__("x0") = fd;
    register long x1 __asm__("x1") = (long)buf;
    register long x2 __asm__("x2") = count;
    __asm__ __volatile__("svc #0" : "=r"(x0) : "r"(x8), "r"(x0), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static inline void my_exit(int status) {
    register long x8 __asm__("x8") = 94; // __NR_exit_group
    register long x0 __asm__("x0") = status;
    __asm__ __volatile__("svc #0" : : "r"(x8), "r"(x0));
}

static void print_num(int n) {
    char buf[16];
    int i = 0;
    if (n == 0) buf[i++] = '0';
    else {
        char tmp[16];
        int ti = 0;
        while (n > 0) {
            tmp[ti++] = '0' + (n % 10);
            n /= 10;
        }
        while (ti > 0) buf[i++] = tmp[--ti];
    }
    buf[i++] = '\n';
    my_write(2, buf, i);
}

static void sigsys_handler(int sig, my_siginfo_t *si, void *ucontext) {
    const char msg[] = "[!] SIGSYS caught! Syscall number: ";
    my_write(2, msg, sizeof(msg) - 1);
    print_num(si->si_syscall);
    my_exit(42);
}

__attribute__((constructor))
void init() {
    my_sigaction_t sa = {0};
    sa.sa_sigaction = sigsys_handler;
    sa.sa_flags = 4; // SA_SIGINFO

    register long x8 __asm__("x8") = 134; // __NR_rt_sigaction
    register long x0 __asm__("x0") = 31;  // SIGSYS
    register long x1 __asm__("x1") = (long)&sa;
    register long x2 __asm__("x2") = 0;
    register long x3 __asm__("x3") = 8;
    __asm__ __volatile__("svc #0" : : "r"(x8), "r"(x0), "r"(x1), "r"(x2), "r"(x3) : "memory");

    const char start_msg[] = "[+] SIGSYS tracer constructor loaded\n";
    my_write(2, start_msg, sizeof(start_msg) - 1);
}
