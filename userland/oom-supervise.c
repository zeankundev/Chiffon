/* Opt-in, single-child memory pressure supervisor for the 64-bit targets. */
#include "libchiffon.h"

#if defined(__x86_64__)
enum { N_SYSINFO = 99, N_SIGACTION = 13, N_SIGPROCMASK = 14 };
#elif defined(__aarch64__)
enum { N_SYSINFO = 179, N_SIGACTION = 134, N_SIGPROCMASK = 135 };
#else
#error "oom-supervise requires the 64-bit sysinfo ABI"
#endif

static void error(const char *s) { chiffon_write(2, s, chiffon_strlen(s)); }

/* Chiffon's 64-bit Linux sysinfo layout: values are bytes when mem_unit=1. */
static int free_bytes(unsigned long *bytes) {
    unsigned long info[14] = {0};
    if (ksys(N_SYSINFO, (long)info, 0, 0, 0, 0, 0) < 0) return -1;
    const unsigned char *p = (const unsigned char *)info + 104;
    unsigned int unit = (unsigned int)p[0] | (unsigned int)p[1] << 8 |
                        (unsigned int)p[2] << 16 | (unsigned int)p[3] << 24;
    if (!unit || info[5] > ~0UL / unit) return -1;
    *bytes = info[5] * unit;
    return 0;
}

static int wait_child(int pid, int *status, int flags) {
    int result;
    do { result = (int)ksys(CF_wait4, pid, (long)status, flags, 0, 0, 0); } while (result == -4);
    return result;
}

int main(int argc, char **argv, char **envp) {
    if (argc == 2 && !chiffon_strcmp(argv[1], "--free-kib")) {
        unsigned long free;
        if (free_bytes(&free)) { error("oom-supervise: sysinfo failed\n"); return 1; }
        chiffon_putu(free / 1024);
        chiffon_puts("\n");
        return 0;
    }
    if (argc < 4 || chiffon_strcmp(argv[2], "--")) {
        error("usage: oom-supervise FREE_KIB -- /absolute/program [args...]\n");
        return 2;
    }
    unsigned long kib = 0;
    const char *s = argv[1];
    if (!*s) return 2;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || kib > (~0UL / 1024 - (*s - '0')) / 10) {
            error("oom-supervise: invalid threshold\n");
            return 2;
        }
        kib = kib * 10 + (*s - '0');
    }
    if (!kib || argv[3][0] != '/') {
        error("oom-supervise: positive threshold and absolute program path required\n");
        return 2;
    }
    /* Reset inherited SIGCHLD disposition and unblock it before creating the
     * only child; it remains waitable until this process reaps it. */
    unsigned long action[4] = {0}, child_bit = 1UL << 16;
    if (ksys(N_SIGACTION, 17, (long)action, 0, 8, 0, 0) < 0 ||
        ksys(N_SIGPROCMASK, 1, (long)&child_bit, 0, 8, 0, 0) < 0) {
        error("oom-supervise: cannot set SIGCHLD state\n");
        return 1;
    }
    unsigned long free;
    if (free_bytes(&free) || free < kib * 1024) {
        error("oom-supervise: memory unavailable or already below threshold\n");
        return 1;
    }
    int pid = chiffon_fork();
    if (pid < 0) { error("oom-supervise: fork failed\n"); return 1; }
    if (!pid) {
        chiffon_execve(argv[3], &argv[3], envp);
        error("oom-supervise: exec failed\n");
        return 127;
    }
    for (;;) {
        int status = 0;
        int waited = wait_child(pid, &status, 1 /* WNOHANG */);
        if (waited == pid) return (status & 127) ? 128 + (status & 127) : (status >> 8) & 255;
        if (waited < 0) { error("oom-supervise: wait failed; stopping monitor\n"); return 1; }
        if (free_bytes(&free)) {
            error("oom-supervise: sysinfo failed; waiting without pressure monitoring\n");
            waited = wait_child(pid, &status, 0);
            if (waited != pid) return 1;
            return (status & 127) ? 128 + (status & 127) : (status >> 8) & 255;
        }
        if (free < kib * 1024) {
            /* Between WNOHANG and kill a dead child is a zombie, so its PID
             * cannot be recycled until this sole waiter reaps it. */
            error("oom-supervise: threshold crossed; killing child\n");
            if (chiffon_kill(pid, 9) < 0) {
                /* It may have become a zombie since WNOHANG. */
                waited = wait_child(pid, &status, 1);
                if (waited == pid) return (status & 127) ? 128 + (status & 127) : (status >> 8) & 255;
                error("oom-supervise: kill failed; stopping monitor\n");
                return 1;
            }
            waited = wait_child(pid, &status, 0);
            return waited == pid ? ((status & 127) ? 128 + (status & 127) : (status >> 8) & 255) : 1;
        }
        chiffon_sleep_ms(250);
    }
}
