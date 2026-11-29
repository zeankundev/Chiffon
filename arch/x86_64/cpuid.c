/* x86_64 CPU identification from CPUID.  Every CPU in the package reports the same vendor, brand and
 * feature bits; only the initial APIC ID (CPUID.1 EBX[31:24]) differs, so it is read per CPU. */
#include "kernel.h"
#include "cpuinfo.h"

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(sub));
}

static void put_u32(char *dst, uint32_t v) {          /* copy a CPUID register as 4 bytes */
    dst[0] = v; dst[1] = v >> 8; dst[2] = v >> 16; dst[3] = v >> 24;
}

/* Extract the nominal clock from a brand string such as "... @ 1.70GHz" -> 1700 MHz. */
static uint32_t brand_mhz(const char *s) {
    const char *at = 0;
    for (const char *p = s; *p; p++) if (p[0] == '@' && p[1] == ' ') at = p + 2;
    if (!at) return 0;
    uint32_t whole = 0, frac = 0; int digits = 0;
    while (*at >= '0' && *at <= '9') whole = whole * 10 + (*at++ - '0');
    if (*at == '.') {
        at++;
        while (*at >= '0' && *at <= '9') { if (digits < 3) { frac = frac * 10 + (*at - '0'); digits++; } at++; }
        while (digits < 3) { frac *= 10; digits++; }
    }
    if (at[0] == 'G' && at[1] == 'H' && at[2] == 'z') return whole * 1000 + frac;
    if (at[0] == 'M' && at[1] == 'H' && at[2] == 'z') return whole;
    return 0;
}

/* Cache sizes: leaf 4 (deterministic cache parameters) lists each cache with its level and size. */
static void cache_sizes(struct cpu_ident *id) {
    for (uint32_t i = 0; i < 16; i++) {
        uint32_t a, b, c, d;
        cpuid(4, i, &a, &b, &c, &d);
        uint32_t type = a & 0x1F;
        if (type == 0) break;                          /* no more caches */
        uint32_t level = (a >> 5) & 7;
        uint32_t ways = ((b >> 22) & 0x3FF) + 1, parts = ((b >> 12) & 0x3FF) + 1;
        uint32_t line = (b & 0xFFF) + 1, sets = c + 1;
        uint32_t kb = ways * parts * line * sets / 1024;
        if (level == 1 && type == 2) id->cache_l1d_kb = kb;   /* data cache */
        else if (level == 2)         id->cache_l2_kb = kb;
        else if (level == 3)         id->cache_l3_kb = kb;
    }
}

void cpu_ident_probe(int cpu) {
    struct cpu_ident *id = cpu_ident_slot(cpu);
    uint32_t a, b, c, d;

    cpuid(0, 0, &a, &b, &c, &d);
    uint32_t max_leaf = a;
    put_u32(id->vendor, b); put_u32(id->vendor + 4, d); put_u32(id->vendor + 8, c);
    id->vendor[12] = 0;

    cpuid(1, 0, &a, &b, &c, &d);
    uint32_t base_family = (a >> 8) & 0xF, base_model = (a >> 4) & 0xF;
    uint32_t ext_family = (a >> 20) & 0xFF, ext_model = (a >> 16) & 0xF;
    id->stepping = a & 0xF;
    id->family = base_family == 0xF ? base_family + ext_family : base_family;
    id->model = (base_family == 6 || base_family == 0xF) ? (ext_model << 4) + base_model : base_model;
    id->apic_or_mpidr = b >> 24;
    id->cores_per_pkg = (b >> 16) & 0xFF;
    id->flags_lo = d;
    id->flags_hi = c;

    cpuid(0x80000000U, 0, &a, &b, &c, &d);
    if (a >= 0x80000004U) {
        for (uint32_t i = 0; i < 3; i++) {
            cpuid(0x80000002U + i, 0, &a, &b, &c, &d);
            put_u32(id->model_name + 16 * i, a);
            put_u32(id->model_name + 16 * i + 4, b);
            put_u32(id->model_name + 16 * i + 8, c);
            put_u32(id->model_name + 16 * i + 12, d);
        }
        id->model_name[48] = 0;
        /* brand strings are right-padded with spaces and sometimes left-padded: shift the text left */
        size_t lead = 0;
        while (id->model_name[lead] == ' ') lead++;
        if (lead) {
            size_t k = 0;
            while (id->model_name[lead + k]) { id->model_name[k] = id->model_name[lead + k]; k++; }
            id->model_name[k] = 0;
        }
        id->mhz = brand_mhz(id->model_name);
    }
    if (max_leaf >= 4) cache_sizes(id);
    if (max_leaf >= 0xB) {                             /* logical CPUs per package, when leaf 0xB exists */
        cpuid(0xB, 1, &a, &b, &c, &d);
        if (b & 0xFFFF) id->cores_per_pkg = b & 0xFFFF;
    }

    __asm__ volatile("" ::: "memory");
    id->valid = 1;
}
