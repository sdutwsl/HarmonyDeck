#define _GNU_SOURCE
#include "hd_exec_broker.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>

static volatile sig_atomic_t relay_socket = -1;

static void relay_signal(int signum)
{
    int saved = errno;
    const struct hd_exec_reply signal = {HD_EXEC_SIGNAL, signum};
    send(relay_socket, &signal, sizeof(signal), MSG_NOSIGNAL | MSG_DONTWAIT);
    errno = saved;
}

static void install_relay_signals(int fd)
{
    relay_socket = fd;
    struct sigaction action = {.sa_handler = relay_signal};
    sigemptyset(&action.sa_mask);
    for (int signum = 1; signum < NSIG; ++signum) {
        if (hd_exec_forwardable(signum)) sigaction(signum, &action, NULL);
    }
}

static int copy_field(char **out, char *end, const char *field)
{
    size_t length = strlen(field) + 1;
    if (length > (size_t)(end - *out)) {
        errno = E2BIG;
        return -1;
    }
    memcpy(*out, field, length);
    *out += length;
    return 0;
}

static ssize_t make_spec(char *spec, const char *logs, char *const args[], char *const env[])
{
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) return -1;
    size_t argc = 1;
    while (args[7 + argc]) ++argc;
    char count[24];
    snprintf(count, sizeof(count), "%zu", argc);
    const char *header[] = {HD_EXEC_SPEC_MAGIC, args[0], args[6], args[4], cwd,
                            logs, args[7], count, args[2]};
    char *out = spec;
    char *end = spec + HD_EXEC_SPEC_LIMIT;
    for (size_t i = 0; i < sizeof(header) / sizeof(header[0]); ++i) {
        if (copy_field(&out, end, header[i]) < 0) return -1;
    }
    for (size_t i = 1; i < argc; ++i) {
        if (copy_field(&out, end, args[7 + i]) < 0) return -1;
    }
    for (size_t i = 0; env && env[i]; ++i) {
        if (strncmp(env[i], "HD_EXEC_PARENT_PID=", sizeof("HD_EXEC_PARENT_PID=") - 1) == 0) continue;
        if (strncmp(env[i], "HD_EXEC_PROXY_PID=", sizeof("HD_EXEC_PROXY_PID=") - 1) == 0) continue;
        if (copy_field(&out, end, env[i]) < 0) return -1;
    }
    return out - spec;
}

static int collect_fds(struct hd_exec_fd_table *table, int *fds)
{
    DIR *dir = opendir("/proc/self/fd");
    if (!dir) return -1;
    int dir_fd = dirfd(dir);
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        char *end;
        long fd = strtol(entry->d_name, &end, 10);
        if (*end || fd < 0 || fd >= INT_MAX || fd == dir_fd) continue;
        int flags = fcntl(fd, F_GETFD);
        if (flags < 0 || (flags & FD_CLOEXEC)) continue;
        if (table->count == HD_EXEC_FD_LIMIT) {
            closedir(dir);
            errno = EMFILE;
            return -1;
        }
        table->target[table->count] = fd;
        fds[table->count++] = fd;
    }
    closedir(dir);
    return 0;
}

static void close_proxy_descriptors(int socket)
{
    DIR *dir = opendir("/proc/self/fd");
    if (!dir) return;
    int dir_fd = dirfd(dir);
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        char *end;
        long fd = strtol(entry->d_name, &end, 10);
        if (!*end && fd >= 0 && fd < INT_MAX && fd != dir_fd && fd != socket) close(fd);
    }
    closedir(dir);
}

static int read_reply(int socket, int kind, int *value)
{
    struct hd_exec_reply reply;
    ssize_t count;
    do count = recv(socket, &reply, sizeof(reply), MSG_TRUNC); while (count < 0 && errno == EINTR);
    if (count != sizeof(reply) || reply.kind != kind) {
        if (count >= 0) errno = EPROTO;
        return -1;
    }
    if (reply.value < 0) {
        errno = -reply.value;
        return -1;
    }
    *value = reply.value;
    return 0;
}

static ssize_t make_proton_spec(char *spec, const char *logs, char *const args[], char *const env[])
{
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) return -1;
    size_t argc = 0;
    while (args && args[argc]) ++argc;
    if (argc == 0) {
        errno = EINVAL;
        return -1;
    }
    char count[24];
    snprintf(count, sizeof(count), "%zu", argc);
    const char *header[] = {HD_PROTON_EXEC_MAGIC, cwd, logs, count};
    char *out = spec;
    char *end = spec + HD_EXEC_SPEC_LIMIT;
    for (size_t i = 0; i < sizeof(header) / sizeof(header[0]); ++i) {
        if (copy_field(&out, end, header[i]) < 0) return -1;
    }
    for (size_t i = 0; i < argc; ++i) {
        if (copy_field(&out, end, args[i]) < 0) return -1;
    }
    for (size_t i = 0; env && env[i]; ++i) {
        if (strncmp(env[i], "HD_EXEC_PARENT_PID=", sizeof("HD_EXEC_PARENT_PID=") - 1) == 0) continue;
        if (strncmp(env[i], "HD_EXEC_PROXY_PID=", sizeof("HD_EXEC_PROXY_PID=") - 1) == 0) continue;
        if (copy_field(&out, end, env[i]) < 0) return -1;
    }
    return out - spec;
}

static int relay_request_via_broker(const char *socket_path, struct hd_exec_request *request,
                                    ssize_t spec_size, const char *proc_name, int notify_fd)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    size_t length = strlen(socket_path);
    if (length >= sizeof(addr.sun_path)) {
        errno = EINVAL;
        return -1;
    }
    memcpy(addr.sun_path, socket_path, length + 1);
    int fds[HD_EXEC_FD_LIMIT];
    if (spec_size < 0 || collect_fds(&request->files, fds) < 0) return -1;

    int socket_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (socket_fd < 0) return -1;
    int guest;
    if (connect(socket_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        hd_exec_send(socket_fd, request, sizeof(request->files) + spec_size, fds, request->files.count) < 0 ||
        read_reply(socket_fd, HD_EXEC_STARTED, &guest) < 0) {
        int saved = errno;
        close(socket_fd);
        errno = saved;
        return -1;
    }
    install_relay_signals(socket_fd);
    const char *name = proc_name ? strrchr(proc_name, '/') : NULL;
    prctl(PR_SET_NAME, name ? name + 1 : (proc_name ? proc_name : "hd-guest"), 0, 0, 0);
    if (notify_fd >= 0) {
        const int success = 0;
        (void)write(notify_fd, &success, sizeof(success));
    }
    close_proxy_descriptors(socket_fd);
    int status;
    if (read_reply(socket_fd, HD_EXEC_EXITED, &status) < 0) _exit(125);
    _exit(status);
}

// args is the ld.so command constructed by prepare_exec. Return only if the
// exec request failed. Following the broker's ack, this fork becomes a proxy.
__attribute__((visibility("hidden")))
int hd_exec_via_broker(const char *socket_path, char *const args[], char *const env[], int notify_fd)
{
    const char *slash = strrchr(socket_path, '/');
    if (!slash) {
        errno = EINVAL;
        return -1;
    }
    char logs[PATH_MAX];
    snprintf(logs, sizeof(logs), "%.*s/hd-steam/logs", (int)(slash - socket_path), socket_path);
    struct hd_exec_request request = {0};
    request.files.parent_pid = getppid();
    ssize_t spec_size = make_spec(request.spec, logs, args, env);
    return relay_request_via_broker(socket_path, &request, spec_size, args[7], notify_fd);
}

__attribute__((visibility("hidden")))
int hd_proton_via_broker(const char *socket_path, char *const args[], char *const env[], int notify_fd)
{
    const char *slash = strrchr(socket_path, '/');
    if (!slash) {
        errno = EINVAL;
        return -1;
    }
    char logs[PATH_MAX];
    snprintf(logs, sizeof(logs), "%.*s/hd-steam/logs", (int)(slash - socket_path), socket_path);
    struct hd_exec_request request = {0};
    request.files.parent_pid = getppid();
    ssize_t spec_size = make_proton_spec(request.spec, logs, args, env);
    const char *label = (args && args[0] && args[1] && args[2]) ? args[2] : (args && args[0] ? args[0] : "proton");
    return relay_request_via_broker(socket_path, &request, spec_size, label, notify_fd);
}
