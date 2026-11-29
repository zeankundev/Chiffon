/* CPU identification for /proc/cpuinfo.
 *
 * cpu_ident_probe() runs on each CPU as it comes online and records what that CPU reports about
 * itself (CPUID on x86_64, MIDR_EL1/MPIDR_EL1 on aarch64).  Nothing here touches the kernel lock:
 * each CPU writes only its own slot, and procfs reads a slot only after the CPU has marked it valid. */
#pragma once
#include <stdint.h>
#include <stddef.h>

struct cpu_ident {
    int valid;                        /* set last, after every other field is written */
    uint32_t apic_or_mpidr;           /* x86: initial APIC ID; aarch64: MPIDR_EL1 affinity */
    char vendor[16];                  /* "GenuineIntel", "AuthenticAMD", "ARM", ... */
    char model_name[64];              /* brand string, e.g. "Intel(R) Core(TM) i5-8350U CPU @ 1.70GHz" */
    uint32_t family, model, stepping;
    uint32_t mhz;                     /* nominal frequency from the brand string, 0 if unknown */
    uint32_t flags_lo, flags_hi;      /* feature bits (x86: CPUID.1 EDX/ECX), 0 on aarch64 */
    uint32_t cache_l1d_kb, cache_l2_kb, cache_l3_kb;  /* 0 if unknown */
    uint32_t cores_per_pkg;           /* logical processors per package, 0 if unknown */
};

struct cpu_details {
    char vendor[16];
    char brand[64];
    unsigned family, model, stepping, apic_id;
    unsigned cores_per_pkg, threads_per_pkg;
    unsigned mhz_x100;
    unsigned cache_l1d_kb, cache_l1i_kb, cache_l2_kb, cache_l3_kb;
    unsigned long long flags;
};

void cpu_ident_probe(int cpu);        /* call on the CPU being described, once it is running */
const struct cpu_ident *cpu_ident_get(int cpu);   /* NULL if the CPU has not probed yet */
struct cpu_ident *cpu_ident_slot(int cpu);        /* arch probes write here; not for readers */
size_t cpu_ident_flags(int cpu, char *buf, size_t n);   /* space-separated feature names */
