#include <stdio.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <signal.h>
#include <errno.h>
#include <string.h>

void sigsys_handler(int sig, siginfo_t *si, void *ucontext) {
    char buf[64];
    int len = snprintf(buf, sizeof(buf), "[!] Caught SIGSYS on syscall %d\n", si->si_syscall);
    write(1, buf, len);
    _exit(99);
}

int main() {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sigsys_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSYS, &sa, NULL);

    printf("[*] Testing syscalls...\n");
    // Test rseq (293)
    long r = syscall(293, 0, 0, 0, 0);
    printf("syscall 293 (rseq) returned: %ld, errno=%d (%s)\n", r, errno, strerror(errno));

    return 42;
}
