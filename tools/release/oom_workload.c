/* Bounded disposable workload for the human memory-pressure procedure. */
#include "libchiffon.h"

int main(int argc, char **argv, char **envp) {
    (void)argc; (void)argv; (void)envp;
    /* Grow slowly enough for the supervisor to observe pressure. A fixed
     * upper bound prevents this test from allocating without limit. */
    for (int i = 0; i < 32; i++) {
        long p = chiffon_mmap(0, 1024 * 1024, 3, 0x22, -1, 0);
        if (p < 0) { chiffon_puts("oom-workload: allocation failed\n"); return 1; }
        if (chiffon_sleep_ms(250) < 0) return 1;
    }
    chiffon_puts("oom-workload: limit reached without termination\n");
    return 1;
}
