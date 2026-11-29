#ifndef CHIFFON_CPUINFO_H
#define CHIFFON_CPUINFO_H

#include <stddef.h>
#include <stdint.h>

struct cpu_details {
    char     vendor[13];        /* "GenuineIntel" */
    uint32_t family, model, stepping;
    char     brand[49];         /* "Intel(R) Core(TM) i5-8350U CPU @ 1.70GHz" */
    uint32_t mhz_x100;          /* base frequency in MHz * 100, 0 if unknown */
    uint32_t cache_l1d_kb, cache_l1i_kb, cache_l2_kb, cache_l3_kb;
    uint32_t cores_per_pkg, threads_per_pkg;
    uint32_t apic_id;
    uint64_t flags;             /* bit indices documented in cpuinfo.c */
};

void   cpuinfo_query(int cpu, struct cpu_details* d);
size_t cpuinfo_format(char* buf, size_t len, int cpu, const struct cpu_details* d);

#endif