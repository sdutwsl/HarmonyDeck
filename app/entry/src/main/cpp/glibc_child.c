#define _GNU_SOURCE
#include <AbilityKit/native_child_process.h>
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <hilog/log.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "hd_exec_broker.h"

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "HD_GLIBC"

enum {
    MAX_PHDRS = 64,
    MAX_IMAGE_SIZE = 64 * 1024 * 1024,
    STACK_SIZE = 8 * 1024 * 1024,
};

struct loader_image {
    uintptr_t entry;
    uintptr_t phdr;
    size_t phnum;
};

struct launch_spec {
    char *data;
    const char *loader, *library_path, *preload, *cwd, *log_dir, *program;
    const char *argv, *env;
    size_t argc, envc;
};

__attribute__((noreturn, visibility("hidden")))
void hd_enter_glibc(const void *stack, uintptr_t entry);

static _Noreturn void fail(const char *stage)
{
    int error = errno;
    OH_LOG_ERROR(LOG_APP, "pid=%{public}d %{public}s errno=%{public}d (%{public}s)",
                 getpid(), stage, error, strerror(error));
    dprintf(STDERR_FILENO, "%s errno=%d (%s)\n", stage, error, strerror(error));
    _exit(125);
}

static _Noreturn void bad_image(const char *stage)
{
    errno = ENOEXEC;
    fail(stage);
}

static void read_at(int fd, void *data, size_t size, off_t offset, const char *stage)
{
    unsigned char *out = data;
    while (size != 0) {
        ssize_t count = pread(fd, out, size, offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            if (count == 0)
                errno = EIO;
            fail(stage);
        }
        out += count;
        size -= count;
        offset += count;
    }
}

static const char *spec_field(const char **cursor, const char *end)
{
    const char *value = *cursor;
    const char *nul = memchr(value, '\0', end - value);
    if (!nul) {
        errno = EINVAL;
        fail("unterminated launch spec field");
    }
    *cursor = nul + 1;
    return value;
}

// NUL-terminated fields preserve empty arguments, whitespace, and newlines.
// After the fixed fields, argc counts argv entries including argv[0]. The
// remaining fields through EOF are the complete guest environment.
static struct launch_spec load_spec(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        fail("open launch spec");
    struct stat st;
    if (fstat(fd, &st) < 0)
        fail("stat launch spec");
    if (!S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > HD_EXEC_SPEC_LIMIT) {
        errno = EINVAL;
        fail("launch spec file type or size");
    }

    struct launch_spec spec = {.data = malloc(st.st_size)};
    if (!spec.data)
        fail("allocate launch spec");
    read_at(fd, spec.data, st.st_size, 0, "read launch spec");
    close(fd);
    const char *cursor = spec.data, *end = spec.data + st.st_size;
    if (strcmp(spec_field(&cursor, end), HD_EXEC_SPEC_MAGIC) != 0) {
        errno = EINVAL;
        fail("launch spec version");
    }
    spec.loader = spec_field(&cursor, end);
    spec.library_path = spec_field(&cursor, end);
    spec.preload = spec_field(&cursor, end);
    spec.cwd = spec_field(&cursor, end);
    spec.log_dir = spec_field(&cursor, end);
    spec.program = spec_field(&cursor, end);
    if (spec.loader[0] != '/' || spec.cwd[0] != '/' ||
        spec.log_dir[0] != '/' || spec.program[0] != '/') {
        errno = EINVAL;
        fail("launch spec requires absolute loader, cwd, log directory and program paths");
    }

    const char *count = spec_field(&cursor, end);
    char *after;
    unsigned long argc = strtoul(count, &after, 10);
    if (count[0] < '1' || count[0] > '9' || *after || argc > (size_t)(end - cursor)) {
        errno = EINVAL;
        fail("launch spec argument count");
    }
    spec.argc = argc;
    spec.argv = cursor;
    for (size_t i = 0; i < spec.argc; ++i)
        spec_field(&cursor, end);
    spec.env = cursor;
    while (cursor != end) {
        const char *value = spec_field(&cursor, end);
        const char *equals = strchr(value, '=');
        if (!equals || equals == value) {
            errno = EINVAL;
            fail("launch spec environment field");
        }
        ++spec.envc;
    }
    return spec;
}

static uintptr_t align_down(uintptr_t value, size_t alignment)
{
    return value & ~(alignment - 1);
}

static uintptr_t align_up(uintptr_t value, size_t alignment)
{
    return align_down(value + alignment - 1, alignment);
}

static bool in_range(uint64_t start, uint64_t length, uint64_t end)
{
    return start <= end && length <= end - start;
}

static struct loader_image map_loader(const char *path, size_t page)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        fail("open loader");
    struct stat st;
    if (fstat(fd, &st) < 0)
        fail("stat loader");
    if (!S_ISREG(st.st_mode) || st.st_size < (off_t)sizeof(Elf64_Ehdr))
        bad_image("loader file type or size");

    Elf64_Ehdr eh;
    read_at(fd, &eh, sizeof(eh), 0, "read loader header");
    const unsigned char ident[] = {ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3,
                                   ELFCLASS64, ELFDATA2LSB, EV_CURRENT};
    size_t phdr_size = eh.e_phnum * sizeof(Elf64_Phdr);
    if (memcmp(eh.e_ident, ident, sizeof(ident)) != 0 || eh.e_type != ET_DYN ||
        eh.e_machine != EM_AARCH64 || eh.e_version != EV_CURRENT ||
        eh.e_ehsize != sizeof(eh) || eh.e_phentsize != sizeof(Elf64_Phdr) ||
        eh.e_phnum == 0 || eh.e_phnum > MAX_PHDRS ||
        !in_range(eh.e_phoff, phdr_size, st.st_size))
        bad_image("loader ELF header");

    Elf64_Phdr phdrs[MAX_PHDRS];
    read_at(fd, phdrs, phdr_size, eh.e_phoff, "read loader program headers");
    size_t alignment = page;
    uintptr_t end = 0;
    uintptr_t phdr = 0;
    bool entry_is_exec = false;
    for (size_t i = 0; i < eh.e_phnum; ++i) {
        const Elf64_Phdr *p = &phdrs[i];
        if (p->p_type != PT_LOAD || p->p_memsz == 0)
            continue;
        if (p->p_filesz > p->p_memsz ||
            !in_range(p->p_offset, p->p_filesz, st.st_size) ||
            !in_range(p->p_vaddr, p->p_memsz, MAX_IMAGE_SIZE) ||
            p->p_align > MAX_IMAGE_SIZE ||
            (p->p_align && ((p->p_align & (p->p_align - 1)) ||
                           (p->p_vaddr - p->p_offset) % p->p_align)) ||
            (p->p_vaddr - p->p_offset) % page ||
            align_down(p->p_vaddr, page) < end)
            bad_image("loader PT_LOAD layout");

        end = align_up(p->p_vaddr + p->p_memsz, page);
        if (p->p_align > alignment)
            alignment = p->p_align;
        if (eh.e_phoff >= p->p_offset &&
            in_range(eh.e_phoff - p->p_offset, phdr_size, p->p_filesz))
            phdr = p->p_vaddr + (eh.e_phoff - p->p_offset);
        if ((p->p_flags & PF_X) && eh.e_entry >= p->p_vaddr &&
            eh.e_entry - p->p_vaddr < p->p_filesz)
            entry_is_exec = true;
    }
    if (!phdr || !entry_is_exec)
        bad_image("loader entry or mapped PHDR");

    void *reserve = mmap(NULL, end + alignment, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (reserve == MAP_FAILED)
        fail("reserve loader image");
    uintptr_t base = align_up((uintptr_t)reserve, alignment);
    for (size_t i = 0; i < eh.e_phnum; ++i) {
        const Elf64_Phdr *p = &phdrs[i];
        if (p->p_type != PT_LOAD || p->p_memsz == 0)
            continue;
        void *segment = (void *)(base + align_down(p->p_vaddr, page));
        size_t length = base + align_up(p->p_vaddr + p->p_memsz, page) - (uintptr_t)segment;
        if (mprotect(segment, length, PROT_READ | PROT_WRITE) < 0)
            fail("make loader segment writable");
        char *data = (char *)(base + p->p_vaddr);
        read_at(fd, data, p->p_filesz, p->p_offset, "read loader segment");

        int prot = 0;
        if (p->p_flags & PF_R) prot |= PROT_READ;
        if (p->p_flags & PF_W) prot |= PROT_WRITE;
        if (p->p_flags & PF_X) {
            prot |= PROT_EXEC;
            __builtin___clear_cache(data, data + p->p_filesz);
        }
        if (mprotect(segment, length, prot) < 0)
            fail("set loader segment protection");
    }
    close(fd);
    return (struct loader_image){base + eh.e_entry, base + phdr, eh.e_phnum};
}

static uintptr_t push_bytes(char **top, const void *src, size_t size)
{
    *top -= size;
    memcpy(*top, src, size);
    return (uintptr_t)*top;
}

static void *make_stack(struct loader_image image, size_t page, const struct launch_spec *spec)
{
    char *stack = mmap(NULL, page + STACK_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (stack == MAP_FAILED || mprotect(stack + page, STACK_SIZE, PROT_READ | PROT_WRITE) < 0)
        fail("allocate guest stack");

    char *top = stack + page + STACK_SIZE;
    const char *args[8];
    size_t fixed_argc = 0;
    args[fixed_argc++] = spec->loader;
    if (spec->library_path[0]) {
        args[fixed_argc++] = "--library-path";
        args[fixed_argc++] = spec->library_path;
    }
    if (spec->preload[0]) {
        args[fixed_argc++] = "--preload";
        args[fixed_argc++] = spec->preload;
    }
    args[fixed_argc++] = "--argv0";
    args[fixed_argc++] = spec->argv;
    args[fixed_argc++] = spec->program;

    const size_t argc = fixed_argc + spec->argc - 1;
    const char *extra = spec->argv + strlen(spec->argv) + 1;
    const char *env = spec->env;
    // Both strings and pointer tables are bounded by HD_EXEC_SPEC_LIMIT. Keep them
    // in the guest mapping and leave the NCP thread's original stack alone.
    uintptr_t *table = (uintptr_t *)(stack + page);
    uintptr_t *out = table;
    *out++ = argc;
    for (size_t i = 0; i < fixed_argc; ++i)
        *out++ = push_bytes(&top, args[i], strlen(args[i]) + 1);
    for (size_t i = 1; i < spec->argc; ++i) {
        size_t length = strlen(extra) + 1;
        *out++ = push_bytes(&top, extra, length);
        extra += length;
    }
    *out++ = 0;
    for (size_t i = 0; i < spec->envc; ++i) {
        size_t length = strlen(env) + 1;
        *out++ = push_bytes(&top, env, length);
        env += length;
    }
    *out++ = 0;
    const size_t table_size = (out - table) * sizeof(*table);
    const void *random = (const void *)getauxval(AT_RANDOM);
    if (!random)
        fail("read AT_RANDOM");
    uintptr_t random_on_stack = push_bytes(&top, random, 16);
    uintptr_t platform = push_bytes(&top, "aarch64", sizeof("aarch64"));

    const uid_t uid = getuid(), euid = geteuid();
    const gid_t gid = getgid(), egid = getegid();
    // The appspawn auxv predates the switch to app credentials. The guest
    // has the app's current IDs and this handoff applies no file credentials.
    const unsigned int secure = uid != euid || gid != egid;
    dprintf(STDERR_FILENO, "AT_SECURE appspawn=%lu guest=%u\n", getauxval(AT_SECURE), secure);
    const Elf64_auxv_t auxv[] = {
        {AT_PHDR, {image.phdr}},
        {AT_PHENT, {sizeof(Elf64_Phdr)}},
        {AT_PHNUM, {image.phnum}},
        {AT_PAGESZ, {page}},
        {AT_BASE, {0}}, // ld.so is the directly invoked executable.
        {AT_ENTRY, {image.entry}},
        {AT_FLAGS, {0}},
        {AT_UID, {uid}},
        {AT_EUID, {euid}},
        {AT_GID, {gid}},
        {AT_EGID, {egid}},
        {AT_SECURE, {secure}},
        {AT_HWCAP, {getauxval(AT_HWCAP)}},
        {AT_HWCAP2, {getauxval(AT_HWCAP2)}},
        {AT_CLKTCK, {getauxval(AT_CLKTCK)}},
        {AT_PLATFORM, {platform}},
        {AT_RANDOM, {random_on_stack}},
        {AT_EXECFN, {table[1]}},
        {AT_NULL, {0}},
    };
    uintptr_t *sp = (uintptr_t *)align_down((uintptr_t)top - table_size - sizeof(auxv), 16);
    memcpy(sp, table, table_size);
    memcpy((char *)sp + table_size, auxv, sizeof(auxv));
    return sp;
}

static void build_path(char *out, size_t size, const char *dir, const char *name)
{
    int length = snprintf(out, size, "%s/%s", dir, name);
    if (length < 0 || (size_t)length >= size) {
        errno = ENAMETOOLONG;
        fail("construct log path");
    }
}

static void redirect_guest_log(int stream, const char *dir, pid_t pid)
{
    if (stream < 0) {
        errno = EBADF;
        fail("missing NCP log stream");
    }
    char log_name[64], log_path[PATH_MAX];
    snprintf(log_name, sizeof(log_name), "ncp-%d.log", pid);
    build_path(log_path, sizeof(log_path), dir, log_name);
    int fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) fail("open NCP log");
    // Resolve the log path in the child as before, then give the broker sole
    // ownership of the file. Guest stdout/stderr only see the drained stream.
    const char marker = 'L';
    if (hd_exec_send(stream, &marker, sizeof(marker), &fd, 1) != sizeof(marker))
        fail("send NCP log descriptor");
    close(fd);
    if (dup2(stream, STDERR_FILENO) < 0 || dup2(stream, STDOUT_FILENO) < 0)
        fail("redirect NCP output");
    if (stream > STDERR_FILENO) close(stream);
}

static void append_hex(char *end, size_t digits, uintptr_t value)
{
    static const char hex[] = "0123456789abcdef";
    while (digits-- != 0) {
        *--end = hex[value & 15];
        value >>= 4;
    }
}

// ld.so may have replaced the musl thread pointer by the time a syscall traps.
static __attribute__((no_stack_protector)) void log_sigsys(int sig, siginfo_t *info, void *context)
{
    (void)context;
    struct {
        char label[sizeof("SIGSYS syscall=0x") - 1];
        char nr[8];
        char pc_label[sizeof(" pc=0x") - 1];
        char pc[16];
        char newline;
    } line = {"SIGSYS syscall=0x", {0}, " pc=0x", {0}, '\n'};
    append_hex(line.nr + sizeof(line.nr), sizeof(line.nr), (unsigned int)info->si_syscall);
    append_hex(line.pc + sizeof(line.pc), sizeof(line.pc), (uintptr_t)info->si_call_addr);

    register long x0 __asm__("x0") = STDERR_FILENO;
    register const void *x1 __asm__("x1") = &line;
    register size_t x2 __asm__("x2") = sizeof(line);
    register long x8 __asm__("x8") = SYS_write;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    x0 = 128 + sig;
    x8 = SYS_exit_group;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
}

static void install_sigsys_log(void)
{
    struct sigaction action = {.sa_sigaction = log_sigsys, .sa_flags = SA_SIGINFO};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGSYS, &action, NULL) < 0)
        fail("install SIGSYS logger");
}

static void mark_bootstrap_fds(void)
{
    DIR *open_fds = opendir("/proc/self/fd");
    if (!open_fds) fail("list NCP bootstrap descriptors");
    struct dirent *entry;
    while ((entry = readdir(open_fds))) {
        char *end;
        long fd = strtol(entry->d_name, &end, 10);
        if (!*end && fd > STDERR_FILENO && fd != dirfd(open_fds))
            fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    closedir(open_fds);
}

static void restore_guest_fds(int handoff)
{
    struct hd_exec_fd_table table;
    int received[HD_EXEC_FD_LIMIT], copies[HD_EXEC_FD_LIMIT];
    size_t count;
    if (hd_exec_recv(handoff, &table, sizeof(table), received, &count) != sizeof(table) ||
        count != table.count) {
        errno = EINVAL;
        fail("receive NCP descriptor handoff");
    }
    close(handoff);
    int next = STDERR_FILENO + 1;
    unsigned int stdio = 0;
    for (size_t i = 0; i < count; ++i) {
        const int fd = table.target[i];
        if (fd < 0 || fd == INT_MAX) {
            errno = EINVAL;
            fail("validate NCP descriptor number");
        }
        if (fd >= next) next = fd + 1;
        if (fd <= STDERR_FILENO) stdio |= 1u << fd;
    }
    // Move every source out of the target range before overwriting any fd.
    for (size_t i = 0; i < count; ++i) {
        copies[i] = fcntl(received[i], F_DUPFD_CLOEXEC, next);
        if (copies[i] < 0) fail("duplicate NCP descriptor for remapping");
        close(received[i]);
    }
    for (size_t i = 0; i < count; ++i) {
        if (dup2(copies[i], table.target[i]) < 0) fail("restore guest descriptor number");
        close(copies[i]);
    }
    for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd) {
        if (!(stdio & (1u << fd))) close(fd);
    }
    OH_LOG_INFO(LOG_APP, "restored %{public}zu guest descriptors in pid=%{public}d", count, getpid());
}

__attribute__((visibility("default")))
void Main(NativeChildProcess_Args args)
{
    const char *path = args.entryParams;
    if (!path || path[0] != '/') {
        errno = EINVAL;
        fail("expected absolute launch spec path in entryParams");
    }

    pid_t pid = getpid();
    OH_LOG_INFO(LOG_APP, "NCP Main pid=%{public}d ppid=%{public}d spec=%{public}s",
                pid, getppid(), path);
    struct launch_spec spec = load_spec(path);
    mark_bootstrap_fds();
    NativeChildProcess_Fd *handoff = args.fdList.head;
    if (handoff && strcmp(handoff->fdName, HD_EXEC_HANDOFF_FD) == 0) {
        restore_guest_fds(handoff->fd);
    } else {
        int log_fd = -1;
        for (NativeChildProcess_Fd *item = handoff; item; item = item->next) {
            if (strcmp(item->fdName, HD_NCP_LOG_FD) == 0) log_fd = item->fd;
        }
        redirect_guest_log(log_fd, spec.log_dir, pid);
    }
    if (chdir(spec.cwd) < 0)
        fail("enter guest working directory");

    const size_t page = getauxval(AT_PAGESZ);
    if (!page || page > STACK_SIZE || (page & (page - 1))) {
        errno = EINVAL;
        fail("read page size");
    }
    dprintf(STDERR_FILENO, "NCP program=%s cwd=%s\n", spec.program, spec.cwd);
    const char *name = strrchr(spec.program, '/');
    prctl(PR_SET_NAME, name + 1, 0, 0, 0);
    struct loader_image image = map_loader(spec.loader, page);
    void *stack = make_stack(image, page, &spec);
    free(spec.data);
    install_sigsys_log();
    dprintf(STDERR_FILENO, "NCP pid=%d entering ld.so entry=%#lx phdr=%#lx phnum=%zu page=%zu sp=%p\n",
            pid, (unsigned long)image.entry, (unsigned long)image.phdr, image.phnum, page, stack);
    hd_enter_glibc(stack, image.entry);
}
