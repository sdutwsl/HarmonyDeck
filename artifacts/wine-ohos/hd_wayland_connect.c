#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <abstract_name> <cmd> [args...]\n", argv[0]);
        return 1;
    }

    const char *abstract_name = argv[1];
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }

    struct sockaddr_un sun;
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    sun.sun_path[0] = '\0';
    strncpy(&sun.sun_path[1], abstract_name, sizeof(sun.sun_path) - 2);
    socklen_t addr_len = offsetof(struct sockaddr_un, sun_path) + 1 + strlen(abstract_name);

    if (connect(fd, (struct sockaddr *)&sun, addr_len) < 0) {
        fprintf(stderr, "connect to abstract socket \\0%s failed: %s\n", abstract_name, strerror(errno));
        close(fd);
        return 2;
    }

    // Clear CLOEXEC flag so child process inherits fd
    fcntl(fd, F_SETFD, 0);

    char fd_str[16];
    snprintf(fd_str, sizeof(fd_str), "%d", fd);
    setenv("WAYLAND_SOCKET", fd_str, 1);
    unsetenv("WAYLAND_DISPLAY");

    fprintf(stderr, "Connected to \\0%s on fd %d. Executing %s...\n", abstract_name, fd, argv[2]);

    execvp(argv[2], &argv[2]);
    perror("execvp");
    return 127;
}
