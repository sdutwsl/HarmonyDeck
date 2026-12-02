#ifndef HD_EXEC_BROKER_H
#define HD_EXEC_BROKER_H

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

enum { HD_EXEC_SPEC_LIMIT = 128 * 1024, HD_EXEC_FD_LIMIT = 240 };
enum { HD_NCP_LOG_LIMIT = 20 * 1024 * 1024 };
#define HD_EXEC_SPEC_MAGIC "HD_GLIBC_EXEC_V1"
#define HD_FEX_EXEC_MAGIC "HD_FEX_EXEC_V1"
#define HD_FEX_SERVER_MAGIC "HD_FEX_SERVER_V1"
#define HD_PROTON_EXEC_MAGIC "HD_PROTON_EXEC_V1"
#define HD_EXEC_HANDOFF_FD "hdExecHandoff"
#define HD_NCP_LOG_FD "hdNcpLog"
#define HD_EXEC_SOCKET "exec-broker.sock"

// A SOCK_SEQPACKET launch message contains the descriptor table, the V1
// launch spec, and one SCM_RIGHTS descriptor per table entry, in that order.
struct hd_exec_fd_table {
    uint32_t count;
    int32_t parent_pid;
    int32_t target[HD_EXEC_FD_LIMIT];
};

struct hd_exec_request {
    struct hd_exec_fd_table files;
    char spec[HD_EXEC_SPEC_LIMIT];
};

enum { HD_EXEC_STARTED = 1, HD_EXEC_EXITED, HD_EXEC_SIGNAL };
struct hd_exec_reply {
    int32_t kind;
    int32_t value;
};

static inline ssize_t hd_exec_send(int socket_fd, const void *data, size_t size,
                                   const int *fds, size_t count)
{
    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int) * HD_EXEC_FD_LIMIT)];
    } control;
    struct iovec iov = {(void *)data, size};
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (count) {
        msg.msg_control = control.bytes;
        msg.msg_controllen = CMSG_SPACE(sizeof(int) * count);
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int) * count);
        memcpy(CMSG_DATA(cmsg), fds, sizeof(int) * count);
    }
    ssize_t received;
    do received = sendmsg(socket_fd, &msg, MSG_NOSIGNAL); while (received < 0 && errno == EINTR);
    return received;
}

static inline ssize_t hd_exec_recv(int socket_fd, void *data, size_t size, int *fds, size_t *count)
{
    union {
        struct cmsghdr align;
        unsigned char bytes[CMSG_SPACE(sizeof(int) * HD_EXEC_FD_LIMIT)];
    } control;
    struct iovec iov = {data, size};
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.bytes;
    msg.msg_controllen = sizeof(control.bytes);
    *count = 0;
    ssize_t received;
    do received = recvmsg(socket_fd, &msg, MSG_CMSG_CLOEXEC); while (received < 0 && errno == EINTR);
    if (received <= 0) return received;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) continue;
        size_t n = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
        memcpy(fds + *count, CMSG_DATA(cmsg), n * sizeof(int));
        *count += n;
    }
    if (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) {
        for (size_t i = 0; i < *count; ++i) close(fds[i]);
        *count = 0;
        errno = E2BIG;
        return -1;
    }
    return received;
}

static inline int hd_exec_forwardable(int signum)
{
    // Defined here so both endpoints enforce the same set.
    switch (signum) {
        case SIGHUP: case SIGINT: case SIGQUIT: case SIGUSR1: case SIGUSR2:
        case SIGCONT: case SIGTSTP: case SIGTTIN: case SIGTTOU: case SIGWINCH:
            return 1;
        default:
            return 0;
    }
}

#endif
