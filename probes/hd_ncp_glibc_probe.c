#define _GNU_SOURCE
#include <errno.h>
#include <gnu/libc-version.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char payload[] = "data from a glibc pthread";

static void *fill_buffer(void *buffer)
{
    memcpy(buffer, payload, sizeof(payload));
    return buffer;
}

static int check_file_io(const char *buffer)
{
    char path[] = "hd-ncp-io-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) {
        perror("mkstemp");
        return -1;
    }
    char readback[sizeof(payload)];
    int rc = -1;
    if (write(fd, buffer, sizeof(payload)) != sizeof(payload) ||
        lseek(fd, 0, SEEK_SET) != 0 || read(fd, readback, sizeof(readback)) != sizeof(readback)) {
        perror("probe file I/O");
    } else if (memcmp(buffer, readback, sizeof(readback)) != 0) {
        fprintf(stderr, "probe file contents differ\n");
    } else {
        rc = 0;
    }
    close(fd);
    unlink(path);
    return rc;
}

static int report_code_mapping(uintptr_t pc, const char *name)
{
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps) {
        perror("open /proc/self/maps");
        return -1;
    }
    int rc = -1;
    char line[1024];
    while (fgets(line, sizeof(line), maps)) {
        unsigned long start, end, inode;
        char perms[5];
        if (sscanf(line, "%lx-%lx %4s %*s %*s %lu", &start, &end, perms, &inode) == 4 &&
            start <= pc && pc < end) {
            printf("%s pc=%#lx maps: %s", name, (unsigned long)pc, line);
            rc = perms[2] == 'x' && inode == 0 ? 0 : -1;
            break;
        }
    }
    fclose(maps);
    if (rc != 0)
        fprintf(stderr, "no anonymous executable mapping for %s\n", name);
    return rc;
}

int main(void)
{
    printf("glibc %s main pid=%d\n", gnu_get_libc_version(), getpid());
    fflush(stdout);

    char *buffer = malloc(sizeof(payload));
    if (!buffer) {
        perror("malloc");
        return 1;
    }
    pthread_t thread;
    void *result = NULL;
    int error = pthread_create(&thread, NULL, fill_buffer, buffer);
    if (!error)
        error = pthread_join(thread, &result);
    if (error) {
        fprintf(stderr, "pthread: %s (%d)\n", strerror(error), error);
        return 2;
    }
    if (result != buffer || check_file_io(buffer) != 0)
        return 3;
    free(buffer);
    printf("malloc, pthread_create/join, file write/read verified\n");

    if (report_code_mapping((uintptr_t)main, "program") != 0 ||
        report_code_mapping((uintptr_t)gnu_get_libc_version, "libc") != 0)
        return 4;
    printf("GLIBC-IN-HAP-OK\n");
    return 42;
}
