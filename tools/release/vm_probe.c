/* Guest smoke check for ordinary mapping and protection syscall behavior. */
#include "libchiffon.h"

#if defined(__x86_64__) || defined(__i386__)
#define MPROTECT_SYSCALL 10
#elif defined(__aarch64__)
#define MPROTECT_SYSCALL 226
#endif

#define PROT_EXEC 4
#define MAP_PRIVATE 2
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define EACCES 13
#define PAGE_BYTES 4096

static long protect(void *page, int prot) {
    return ksys(MPROTECT_SYSCALL, (long)page, PAGE_BYTES, prot, 0, 0, 0);
}

static int fail(const char *stage) {
    chiffon_puts("FAIL vm-probe ");
    chiffon_puts(stage);
    chiffon_puts("\n");
    return 1;
}

static long free_memory_kb(void) {
    char meminfo[256];
    int fd = chiffon_open("/proc/meminfo", O_RDONLY, 0);
    if (fd < 0) return -1;
    ssize_t size = chiffon_read(fd, meminfo, sizeof meminfo - 1);
    chiffon_close(fd);
    if (size <= 0) return -1;
    meminfo[size] = 0;
    const char *line = meminfo;
    while (*line && *line != '\n') line++;
    if (!*line) return -1;
    line++;
    for (const char *label = "MemFree:"; *label; label++)
        if (*line++ != *label) return -1;
    while (*line == ' ') line++;
    if (*line < '0' || *line > '9') return -1;
    long kb = 0;
    while (*line >= '0' && *line <= '9') kb = kb * 10 + *line++ - '0';
    return kb;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    int rw = PROT_READ | PROT_WRITE;
    int rwx = rw | PROT_EXEC;
    if (chiffon_mmap(0, PAGE_BYTES, rwx, flags, -1, 0) != -EACCES)
        return fail("mmap denial");

    long address = chiffon_mmap(0, PAGE_BYTES, rw, flags, -1, 0);
    if (address <= 0) return fail("anonymous mmap");
    void *page = (void *)address;
    volatile unsigned char *data = page;
    if (data[0] != 0) return fail("anonymous mmap contents");
    data[0] = 42;

    if (protect(page, PROT_READ | PROT_EXEC) != 0)
        return fail("mprotect read-execute");
    if (protect(page, rwx) != -EACCES) return fail("mprotect denial");
    if (protect(page, PROT_READ) != 0) return fail("mprotect read-only");
    if (data[0] != 42) return fail("parent mapping contents");

    int child = chiffon_fork();
    if (child < 0) return fail("fork");
    if (child == 0) {
        if (data[0] != 42) chiffon_exit(fail("child mapping contents"));
        if (protect(page, rw) != 0)
            chiffon_exit(fail("child mprotect read-write"));
        data[0] = 17;
        if (data[0] != 17) chiffon_exit(fail("child write"));
        chiffon_exit(0);
    }

    int status = -1;
    if (chiffon_wait(&status) != child || status != 0)
        return fail("child exit status");
    if (data[0] != 42) return fail("private mapping after fork");
    if (chiffon_munmap(page, PAGE_BYTES) != 0) return fail("munmap");

    /* Desktop applications need many disjoint mappings for shared libraries.
     * Split one allocation into 96 live regions and verify their contents. */
    enum { REGIONS = 96 };
    long many = chiffon_mmap(0, 2 * REGIONS * PAGE_BYTES, rw, flags, -1, 0);
    if (many <= 0) return fail("many mappings allocation");
    for (int i = 0; i < REGIONS; i++) {
        volatile unsigned char *p = (void *)(many + 2 * i * PAGE_BYTES);
        *p = (unsigned char)i;
        if (chiffon_munmap((void *)((long)p + PAGE_BYTES), PAGE_BYTES) != 0)
            return fail("many mappings split");
    }
    for (int i = 0; i < REGIONS; i++) {
        volatile unsigned char *p = (void *)(many + 2 * i * PAGE_BYTES);
        if (*p != (unsigned char)i) return fail("many mappings contents");
        if (chiffon_munmap((void *)p, PAGE_BYTES) != 0) return fail("many mappings cleanup");
    }
    long before = free_memory_kb();
    if (before < 0) return fail("read free memory");
    /* Use a different leaf table on every iteration while keeping the
     * address space alive. With no reclamation these leave 256 KiB behind. */
    for (int i = 0; i < 64; i++) {
        long addr = 0x30000000L + i * 0x200000L;
        if (chiffon_mmap((void *)addr, PAGE_BYTES, rw, flags | MAP_FIXED, -1, 0) != addr)
            return fail("sparse mmap");
        if (chiffon_munmap((void *)addr, PAGE_BYTES) != 0)
            return fail("sparse munmap");
    }
    long after = free_memory_kb();
    if (after < 0 || after + 64 < before)
        return fail("empty page tables reclaimed");
    chiffon_puts("PASS vm-probe\n");
    return 0;
}
