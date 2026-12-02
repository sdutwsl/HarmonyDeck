#include <stddef.h>
#include <stdint.h>

#define SYS_mmap 222
#define SYS_mprotect 226
#define SYS_pread64 67

static inline long my_syscall6(long n, long a1, long a2, long a3, long a4, long a5, long a6) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a1;
    register long x1 __asm__("x1") = a2;
    register long x2 __asm__("x2") = a3;
    register long x3 __asm__("x3") = a4;
    register long x4 __asm__("x4") = a5;
    register long x5 __asm__("x5") = a6;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "r"(x8), "r"(x0), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                         : "memory", "cc");
    return x0;
}

static inline long my_syscall4(long n, long a1, long a2, long a3, long a4) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a1;
    register long x1 __asm__("x1") = a2;
    register long x2 __asm__("x2") = a3;
    register long x3 __asm__("x3") = a4;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "r"(x8), "r"(x0), "r"(x1), "r"(x2), "r"(x3)
                         : "memory", "cc");
    return x0;
}

static inline long my_syscall3(long n, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a1;
    register long x1 __asm__("x1") = a2;
    register long x2 __asm__("x2") = a3;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "r"(x8), "r"(x0), "r"(x1), "r"(x2)
                         : "memory", "cc");
    return x0;
}

void *ohos_mmap(void *addr, size_t len, int prot, int flags, int fd, int64_t offset) {
    // Check offset alignment
    if (offset & 0xfff) {
        return (void*)-22L; // -EINVAL
    }

    long ret = my_syscall6(SYS_mmap, (long)addr, (long)len, prot, flags, fd, offset);
    if ((unsigned long)ret < (unsigned long)-4096L) {
        return (void*)ret;
    }

    // If EACCES (-13) on file-backed executable mapping
    if (ret == -13 && fd >= 0 && (prot & 4)) {
        // Fallback: anonymous allocation
        // MAP_PRIVATE = 0x02, MAP_FIXED = 0x10, MAP_ANONYMOUS = 0x20
        int anon_flags = (flags & 0x10) | 0x22;
        long p = my_syscall6(SYS_mmap, (long)addr, (long)len, 3 /* PROT_READ|PROT_WRITE */, anon_flags, -1, 0);
        if ((unsigned long)p < (unsigned long)-4096L) {
            my_syscall4(SYS_pread64, fd, p, (long)len, offset);
            my_syscall3(SYS_mprotect, p, (long)len, prot);
            return (void*)p;
        }
    }

    return (void*)ret;
}
