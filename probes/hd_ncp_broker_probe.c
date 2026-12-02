#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const char payload[] = "pipe through SCM_RIGHTS\n";
static volatile sig_atomic_t forwarded;
extern char **environ;

static void on_signal(int signal)
{
    forwarded = signal;
}

static int run_child(void)
{
    const char *value = getenv("HD_BROKER_TEST");
    if (value == NULL || strcmp(value, "preserved") != 0 || fcntl(77, F_GETFD) != -1) return 10;
    struct sigaction action = {.sa_handler = on_signal};
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGUSR1, &action, NULL) < 0) return 11;
    // Give the proxy the startup reply before the parent tests signal relay.
    usleep(100000);
    if (write(13, payload, sizeof(payload)) != sizeof(payload)) return 12;
    for (int i = 0; i < 30 && !forwarded; ++i) usleep(100000);
    printf("guest pid=%d caught SIGUSR1=%d\n", getpid(), forwarded == SIGUSR1);
    return 37;
}

static int run_relay(const char *program, bool spawn)
{
    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC) < 0) return 1;
    int cloexec = fcntl(pipe_fds[1], F_DUPFD_CLOEXEC, 77);
    if (cloexec != 77) return 2;
    pid_t proxy;
    if (spawn) {
        posix_spawn_file_actions_t actions;
        if (posix_spawn_file_actions_init(&actions) != 0) return 3;
        int error = posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], 13);
        char *const args[] = {"broker-probe-alias", "child", NULL};
        if (!error) error = posix_spawn(&proxy, program, &actions, NULL, args, environ);
        posix_spawn_file_actions_destroy(&actions);
        if (error) {
            fprintf(stderr, "broker probe posix_spawn rc=%d\n", error);
            return 4;
        }
    } else {
        proxy = fork();
        if (proxy < 0) return 2;
        if (proxy == 0) {
            close(pipe_fds[0]);
            if (dup2(pipe_fds[1], 13) < 0) _exit(3);
            execl(program, "broker-probe-alias", "child", (char *)NULL);
            perror("broker probe exec");
            _exit(5);
        }
    }
    close(cloexec);
    close(pipe_fds[1]);
    struct pollfd pipe = {pipe_fds[0], POLLIN, 0};
    char data[sizeof(payload)];
    int valid = poll(&pipe, 1, 5000) == 1 &&
                read(pipe_fds[0], data, sizeof(data)) == sizeof(data) &&
                memcmp(data, payload, sizeof(data)) == 0;
    close(pipe_fds[0]);
    if (valid && kill(proxy, SIGUSR1) < 0) perror("signal proxy");
    int status;
    if (waitpid(proxy, &status, 0) != proxy) return 6;
    printf("broker probe %s pipe=%s proxy=%d waitpid exit=%d\n", spawn ? "posix_spawn" : "fork+exec",
           valid ? "OK" : "FAILED", proxy, WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status));
    if (!valid || !WIFEXITED(status) || WEXITSTATUS(status) != 37) return 7;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "child") == 0) return run_child();
    if (setenv("HD_BROKER_TEST", "preserved", 1) < 0) return 4;
    int result = run_relay(argv[0], false);
    if (!result) result = run_relay(argv[0], true);
    if (result) return result;
    puts("BROKER-PIPE-OK");
    return 42;
}
