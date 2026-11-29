/* Per-CPU identification storage and the common flag-name formatter.  The arch-specific probes live
 * in arch/<arch>/cpuid.c. */
#include "kernel.h"
#include "cpuinfo.h"

static struct cpu_ident idents[MAX_CPUS];

const struct cpu_ident *cpu_ident_get(int cpu) {
    if (cpu < 0 || cpu >= MAX_CPUS || !idents[cpu].valid) return 0;
    return &idents[cpu];
}

/* Probes write into this slot; the valid flag is raised only after all other fields are complete. */
struct cpu_ident *cpu_ident_slot(int cpu) {
    return &idents[cpu];
}

struct flagname { int bit; const char *name; };
size_t cpu_ident_flags(int cpu, char *buf, size_t n) {
    static const struct flagname lo[] = {          /* CPUID.1 EDX */
        {0, "fpu"}, {4, "tsc"}, {5, "msr"}, {6, "pae"}, {8, "cx8"}, {9, "apic"},
        {11, "sep"}, {15, "cmov"}, {19, "clflush"}, {23, "mmx"}, {24, "fxsr"},
        {25, "sse"}, {26, "sse2"}, {28, "ht"},
    };
    static const struct flagname hi[] = {          /* CPUID.1 ECX */
        {0, "pni"}, {1, "pclmulqdq"}, {9, "ssse3"}, {12, "fma"}, {13, "cx16"},
        {19, "sse4_1"}, {20, "sse4_2"}, {22, "movbe"}, {23, "popcnt"}, {25, "aes"},
        {26, "xsave"}, {28, "avx"}, {30, "rdrand"}, {31, "hypervisor"},
    };
    size_t used = 0;
    if (n) buf[0] = 0;
    const struct cpu_ident *c = cpu_ident_get(cpu);
    if (!c) return 0;
    for (size_t i = 0; i < sizeof lo / sizeof lo[0]; i++)
        if (c->flags_lo & (1u << lo[i].bit))
            used += ksnprintf(buf + used, used < n ? n - used : 0, "%s%s", used ? " " : "", lo[i].name);
    for (size_t i = 0; i < sizeof hi / sizeof hi[0]; i++)
        if (c->flags_hi & (1u << hi[i].bit))
            used += ksnprintf(buf + used, used < n ? n - used : 0, "%s%s", used ? " " : "", hi[i].name);
    return used;
}
