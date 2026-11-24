#define _GNU_SOURCE
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
static void t(const char *n, uintptr_t a, size_t len, int flags) {
    errno = 0;
    void *p = mmap((void *)a, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | flags, -1, 0);
    printf("%-14s %#14lx len=%#lx -> %p %s\n", n, a, len, p, p == MAP_FAILED ? strerror(errno) : (p == (void*)a ? "EXACT" : "moved"));
    if (p != MAP_FAILED) { *(volatile char *)p = 1; }
}
int main(void) {
    uintptr_t addrs[] = {0x10000, 0x110000, 0x400000, 0x10000000, 0x7ffe0000, 0x80000000, 0x100000000, 0x1000000000, 0x7f0000000000, 0x7fff00000000, 0xfff000000000};
    for (unsigned i = 0; i < sizeof addrs / sizeof *addrs; i++) t("hint", addrs[i], 0x10000, 0);
    for (unsigned i = 0; i < sizeof addrs / sizeof *addrs; i++) t("MAP_FIXED", addrs[i], 0x10000, MAP_FIXED);
    t("FIXED 3GB", 0x10000000, 0xb0000000, MAP_FIXED | MAP_NORESERVE);
    t("hint 4G-blk", 0x0, 0x100000000, MAP_NORESERVE);
    FILE *f = fopen("/proc/self/maps", "r"); char l[512]; while (fgets(l, sizeof l, f)) fputs(l, stdout);
    return 0;
}
