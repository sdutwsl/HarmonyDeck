#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <elf.h>
#include <errno.h>
#include <string.h>

int main(int argc, char **argv) {
    const char *path = argv[1] ? argv[1] : "/data/storage/el2/base/files/steam/arm64_echo.signed";
    int fd = open(path, O_RDONLY);
    struct stat st;
    fstat(fd, &st);
    printf("[*] Testing file: %s (size=%lu)\n", path, (unsigned long)st.st_size);

    Elf64_Ehdr ehdr;
    read(fd, &ehdr, sizeof(ehdr));
    Elf64_Phdr phdr[32];
    lseek(fd, ehdr.e_phoff, SEEK_SET);
    read(fd, phdr, sizeof(Elf64_Phdr) * ehdr.e_phnum);

    uint64_t max_span = 0;
    for (int i = 0; i < ehdr.e_phnum; i++) {
        if (phdr[i].p_type == PT_LOAD) {
            uint64_t end = phdr[i].p_vaddr + phdr[i].p_memsz;
            if (end > max_span) max_span = end;
        }
    }
    max_span = (max_span + 0xfff) & ~0xfff;

    // Approach 1 (Glibc style): map span with fd and PROT_EXEC
    void *g_base = mmap(NULL, max_span, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
    printf("[Approach 1 - Glibc style] mmap(NULL, span=0x%lx, PROT_EXEC, fd): %p (errno=%d: %s)\n",
           max_span, g_base, errno, strerror(errno));
    if (g_base != MAP_FAILED) munmap(g_base, max_span);

    // Approach 2 (Precise mapping): anon reserve span, then map ONLY filesz for text segment
    void *p_base = mmap(NULL, max_span, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    printf("[Approach 2 - Precise] Anon reserve %p (span=0x%lx)\n", p_base, max_span);

    for (int i = 0; i < ehdr.e_phnum; i++) {
        if (phdr[i].p_type == PT_LOAD) {
            uint64_t vaddr = phdr[i].p_vaddr & ~0xfff;
            uint64_t off = phdr[i].p_offset & ~0xfff;
            uint64_t filesz = (phdr[i].p_vaddr + phdr[i].p_filesz) - vaddr;
            filesz = (filesz + 0xfff) & ~0xfff;

            int prot = 0;
            if (phdr[i].p_flags & PF_R) prot |= PROT_READ;
            if (phdr[i].p_flags & PF_W) prot |= PROT_WRITE;
            if (phdr[i].p_flags & PF_X) prot |= PROT_EXEC;

            void *target = (char*)p_base + vaddr;
            void *ret = mmap(target, filesz, prot, MAP_PRIVATE | MAP_FIXED, fd, off);
            printf("  [LOAD %d] mmap(target=%p, filesz=0x%lx, prot=%d, off=0x%lx): %p (errno=%d: %s)\n",
                   i, target, filesz, prot, off, ret, errno, strerror(errno));
        }
    }

    // Approach 3 (Anonymization fallback): anon reserve, pread, mprotect
    void *a_base = mmap(NULL, max_span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int i = 0; i < ehdr.e_phnum; i++) {
        if (phdr[i].p_type == PT_LOAD) {
            uint64_t vaddr = phdr[i].p_vaddr;
            uint64_t off = phdr[i].p_offset;
            uint64_t filesz = phdr[i].p_filesz;
            pread(fd, (char*)a_base + vaddr, filesz, off);
            if (phdr[i].p_flags & PF_X) {
                uint64_t page_vaddr = vaddr & ~0xfff;
                uint64_t page_len = ((vaddr + filesz) - page_vaddr + 0xfff) & ~0xfff;
                int mp = mprotect((char*)a_base + page_vaddr, page_len, PROT_READ | PROT_EXEC);
                printf("  [Anon text %d] mprotect(%p, 0x%lx, RX): %d (errno=%d)\n", i, (char*)a_base + page_vaddr, page_len, mp, errno);
            }
        }
    }

    close(fd);
    return 42;
}
