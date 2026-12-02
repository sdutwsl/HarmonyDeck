#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <errno.h>
#include <string.h>

#define PR_SET_JIT 0x6a6974

int main(int argc, char **argv) {
    const char *target = "/data/storage/el2/base/files/steam/steam_root/steamrtarm64_steam";
    int fd = open(target, O_RDONLY);

    // [A] Before prctl(PR_SET_JIT)
    void *p_before = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
    printf("[A] BEFORE prctl: mmap(PROT_READ|PROT_EXEC) result=%p, errno=%d (%s)\n",
           p_before, errno, strerror(errno));

    // [B] Call prctl(PR_SET_JIT)
    int pr_ret = prctl(PR_SET_JIT, 0, 0);
    printf("[B] prctl(0x6a6974) returned %d\n", pr_ret);

    // [C] After prctl(PR_SET_JIT)
    void *p_after = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
    printf("[C] AFTER prctl: mmap(PROT_READ|PROT_EXEC) result=%p, errno=%d (%s)\n",
           p_after, errno, strerror(errno));

    if (p_after != MAP_FAILED) munmap(p_after, 4096);
    close(fd);
    return 42;
}
