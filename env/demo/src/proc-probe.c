/* Exercise procfs through its guest syscall ABI. See docs/PROCFS.md. */
#include "libchiffon.h"

#if defined(__aarch64__)
enum { SEEK = 62, STAT = 80, READLINK = 78, SETFSUID = 151, SETHOSTNAME = 161, MOUNT = 40 };
#else
enum { SEEK = 8, STAT = 5, READLINK = 267, SETFSUID = 122, SETHOSTNAME = 170, MOUNT = 165 };
#endif

#define TRIGGER "/proc/sysrq-trigger"
#define HOSTNAME "/proc/sys/kernel/hostname"
#define EACCES 13
#define EBADF 9
#define ENOENT 2
#define EROFS 30
#define ESRCH 3
#define ESPIPE 29

static char report[8192];

static int fail(const char *stage) {
    chiffon_puts("FAIL proc-probe ");
    chiffon_puts(stage);
    chiffon_puts("\n");
    return 1;
}

static int has(const char *text, const char *fragment) {
    size_t len = chiffon_strlen(fragment);
    size_t remaining = chiffon_strlen(text);
    for (; remaining >= len; text++, remaining--)
        if (!memcmp(text, fragment, len)) return 1;
    return 0;
}

static long read_report(const char *path) {
    int fd = chiffon_open(path, O_RDONLY, 0);
    if (fd < 0) return fd;
    long n = chiffon_read(fd, report, sizeof report - 1);
    chiffon_close(fd);
    if (n >= 0) report[n] = 0;
    return n;
}

static size_t decimal(char *out, unsigned value) {
    char reverse[12];
    size_t len = 0;
    do { reverse[len++] = '0' + value % 10; value /= 10; } while (value);
    for (size_t i = 0; i < len; i++) out[i] = reverse[len - 1 - i];
    out[len] = 0;
    return len;
}

static long link_target(const char *path, char *out, size_t len) {
    return ksys(READLINK, AT_FDCWD, (long)path, (long)out, len, 0, 0);
}

static int check_snapshot(void) {
    char expected[65], result[66];
    long n = read_report(HOSTNAME);
    if (n < 1 || n > (long)sizeof expected) return 0;
    memcpy(expected, report, n);
    int fd = chiffon_open(HOSTNAME, O_RDONLY, 0);
    if (fd < 0 || chiffon_read(fd, result, 1) != 1 ||
        ksys(SETHOSTNAME, (long)"proc-probe", sizeof("proc-probe") - 1, 0, 0, 0, 0)) return 0;
    int ok = chiffon_read(fd, result + 1, sizeof result - 1) == n - 1 &&
             !memcmp(result, expected, n) && ksys(SEEK, fd, 0, 0, 0, 0, 0) == 0 &&
             chiffon_read(fd, result, sizeof result) == sizeof("proc-probe\n") - 1 &&
             !memcmp(result, "proc-probe\n", sizeof("proc-probe\n") - 1);
    chiffon_close(fd);
    return !ksys(SETHOSTNAME, (long)expected, n - 1, 0, 0, 0, 0) && ok;
}

static int check_pid_exit(void) {
    int pipe[2];
    if (chiffon_pipe(pipe)) return 0;
    int pid = chiffon_fork();
    if (pid < 0) return 0;
    if (!pid) {
        char byte;
        chiffon_close(pipe[1]);
        chiffon_read(pipe[0], &byte, 1);
        chiffon_exit(0);
    }
    chiffon_close(pipe[0]);
    char path[40] = "/proc/";
    size_t len = 6 + decimal(path + 6, pid);
    memcpy(path + len, "/stat", sizeof("/stat"));
    int fd = chiffon_open(path, O_RDONLY, 0);
    int readable = fd >= 0 && chiffon_read(fd, report, 1) == 1;
    chiffon_close(pipe[1]);
    int status = -1;
    int reaped = chiffon_wait(&status) == pid && status == 0;
    int gone = fd >= 0 && chiffon_read(fd, report, sizeof report) == -ESRCH &&
               chiffon_open(path, O_RDONLY, 0) == -ENOENT;
    if (fd >= 0) chiffon_close(fd);
    return readable && reaped && gone;
}

static unsigned long read_number(const char **text) {
    while (**text == ' ') (*text)++;
    unsigned long value = 0;
    while (**text >= '0' && **text <= '9') value = value * 10 + (*(*text)++ - '0');
    return value;
}

static int cpu_times(unsigned long *user, unsigned long *system) {
    if (read_report("/proc/self/stat") < 1) return 0;
    const char *suffix = 0;
    for (const char *s = report; *s; s++) if (*s == ')') suffix = s + 1;
    if (!suffix) return 0;
    for (int field = 3; field < 14; field++) {
        while (*suffix == ' ') suffix++;
        while (*suffix && *suffix != ' ') suffix++;
    }
    *user = read_number(&suffix);
    *system = read_number(&suffix);
    return 1;
}

static int check_accounting(void) {
    unsigned long user, system, next_user, next_system;
    if (!cpu_times(&user, &system)) return 0;
    unsigned long duration = chiffon_timer_freq() / 5;
    unsigned long start = chiffon_cycles();
    while (chiffon_cycles() - start < duration) {}
    start = chiffon_cycles();
    while (chiffon_cycles() - start < duration) {
        int fd = chiffon_open("/proc/self/stat", O_RDONLY, 0);
        if (fd < 0 || chiffon_close(fd)) return 0;
    }
    return cpu_times(&next_user, &next_system) && next_user > user && next_system > system;
}

static long trigger(const char *keys) {
    int fd = chiffon_open(TRIGGER, O_WRONLY | O_TRUNC, 0);
    if (fd < 0) return fd;
    long r = chiffon_write(fd, keys, chiffon_strlen(keys));
    chiffon_close(fd);
    return r;
}

static long mount_proc(unsigned long flags) {
    return ksys(MOUNT, (long)"proc", (long)"/proc", (long)"proc", flags, 0, 0);
}

static int check_trigger(void) {
    union { unsigned long long align; char bytes[144]; } st;
    char byte;
#if defined(__x86_64__)
    const int mode_offset = 24;
#else
    const int mode_offset = 16;
#endif
    if (chiffon_open(TRIGGER, O_RDONLY, 0) != -EACCES) return 0;
    int fd = chiffon_open(TRIGGER, O_WRONLY | O_TRUNC, 0);
    if (fd < 0 || ksys(STAT, fd, (long)st.bytes, 0, 0, 0, 0) ||
        *(unsigned *)(st.bytes + mode_offset) != 0100200 ||
        *(unsigned long long *)(st.bytes + 48) != 0 ||
        chiffon_read(fd, &byte, 1) != -EBADF ||
        ksys(SEEK, fd, 0, 0, 0, 0, 0) != -ESPIPE) return 0;
    if (ksys(SETFSUID, 1000, 0, 0, 0, 0, 0) != 0) return 0;
    int denied = chiffon_write(fd, "h", 1) == -EACCES &&
                 chiffon_open(TRIGGER, O_WRONLY, 0) == -EACCES;
    if (ksys(SETFSUID, 0, 0, 0, 0, 0, 0) != 1000 || !denied) return 0;
    if (mount_proc(33) || chiffon_write(fd, "h", 1) != -EROFS ||
        chiffon_open(TRIGGER, O_WRONLY, 0) != -EROFS || mount_proc(32)) return 0;
    int ok = chiffon_write(fd, "hx", 2) == 2 && chiffon_write(fd, "_mts\n", 5) == 5;
    chiffon_close(fd);
    return ok;
}

static int check_remount(void) {
    static const char file[] = "/tmp/proc-probe-synced";
    int fd = chiffon_open(file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || chiffon_write(fd, "synced\n", 7) != 7 || trigger("u") != 1 ||
        chiffon_write(fd, "denied", 6) != -EROFS ||
        chiffon_open("/tmp/proc-probe-new", O_WRONLY | O_CREAT, 0600) != -EROFS ||
        read_report("/proc/mounts") < 0 || !has(report, " / ext4 ro")) return 0;
    chiffon_close(fd);
    return read_report(file) == 7 && !chiffon_strcmp(report, "synced\n");
}

int main(int argc, char **argv, char **envp) {
    if (argc > 1 && !chiffon_strcmp(argv[1], "remount")) {
        if (!check_remount()) return fail("emergency remount");
        chiffon_puts("PASS proc-probe remount\n");
        return 0;
    }
    if (argc > 1 && !chiffon_strcmp(argv[1], "persist")) {
        if (read_report("/tmp/proc-probe-synced") != 7 || chiffon_strcmp(report, "synced\n"))
            return fail("remount persistence");
        chiffon_puts("PASS proc-probe persist\n");
        return 0;
    }
    if (argc > 1 && !chiffon_strcmp(argv[1], "trigger")) {
        if (argc < 3 || trigger(argv[2]) != (long)chiffon_strlen(argv[2])) return fail("trigger command");
        return 0;
    }

    static const struct { const char *path, *marker; } checks[] = {
        { "/proc/stat", "procs_running " }, { "/proc/stat", "\nbtime " },
        { "/proc/uptime", "." }, { "/proc/loadavg", "/" }, { "/proc/meminfo", "MemAvailable:" },
        { "/proc/vmstat", "\npgalloc_normal " }, { "/proc/interrupts", "CPU0" },
        { "/proc/cpuinfo", "processor" }, { "/proc/filesystems", "tmpfs" },
        { "/proc/swaps", "Priority" }, { "/proc/mounts", " /proc proc " },
        { "/proc/mountinfo", " - proc " }, { "/proc/self/status", "VmRSS:" },
        { "/proc/self/maps", " [stack]" }, { "/proc/self/statm", " " },
        { "/proc/net/dev", "Inter-|" }, { "/proc/sys/kernel/ostype", "Chiffon" },
    };
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; i++)
        if (read_report(checks[i].path) < 0 || !has(report, checks[i].marker)) return fail(checks[i].path);
    if (read_report("/proc/self/stat") < 1) return fail("stat read");
    char *suffix = 0;
    for (char *s = report; *s; s++) if (*s == ')') suffix = s;
    unsigned fields = 2;
    if (!suffix) return fail("stat command");
    for (char *s = suffix; *s; s++) if (*s == ' ') fields++;
    if (fields != 52) return fail("stat field count");

    long n = read_report("/proc/self/cmdline");
    if (n <= 0) return fail("cmdline read");
    size_t offset = 0;
    for (int i = 0; i < argc; i++) {
        size_t len = chiffon_strlen(argv[i]) + 1;
        if (len > (size_t)n - offset || memcmp(report + offset, argv[i], len)) return fail("argv bytes");
        offset += len;
    }
    if (offset != (size_t)n) return fail("argv length");
    n = read_report("/proc/self/environ");
    if (!envp[0] || n < (long)chiffon_strlen(envp[0]) + 1 ||
        memcmp(report, envp[0], chiffon_strlen(envp[0]) + 1)) return fail("environment bytes");

    char pid[12], target[128];
    size_t pid_len = decimal(pid, ksys(CF_getpid, 0, 0, 0, 0, 0, 0));
    if (link_target("/proc/self", target, sizeof target) != (long)pid_len || memcmp(target, pid, pid_len) ||
        link_target("/proc/self/exe", target, sizeof target) != sizeof("/bin/proc-probe") - 1 ||
        memcmp(target, "/bin/proc-probe", sizeof("/bin/proc-probe") - 1)) return fail("live links");
    if (!check_snapshot()) return fail("snapshot and rewind");
    if (!check_pid_exit()) return fail("process lifetime");
    if (!check_accounting()) return fail("task CPU accounting");
    if (!check_trigger()) return fail("sysrq access and dispatch");

    chiffon_puts("PASS proc-probe\n");
    return 0;
}
