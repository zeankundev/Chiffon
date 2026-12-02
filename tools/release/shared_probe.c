#define _GNU_SOURCE
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
    char *p = mmap(0, 12288, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) goto fail;
    p[0] = 1;
    pid_t child = fork();
    if (child == 0) {
        if (p[0] != 1 || munmap(p + 4096, 4096)) _exit(1);
        p[8192] = 42;
        _exit(0);
    }
    int status;
    if (child < 0 || waitpid(child, &status, 0) != child || status || p[8192] != 42) goto fail;
    p[4096] = 2;
    if (munmap(p, 12288)) goto fail;
    puts("PASS shared-anon");
    return 0;
fail:
    puts("FAIL shared-anon");
    return 1;
}
