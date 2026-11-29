#include <string.h>
#include "cpuinfo.h"
#include "ksnprintf.h"   /* TODO: adjust to Chiffon's header */

static inline void cpuid(uint32_t leaf, uint32_t sub,
    uint32_t* a, uint32_t* b, uint32_t* c, uint32_t* d)
{
    __asm__ volatile("cpuid"
        : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
        : "a"(leaf), "c"(sub));
}

/* Flag bit positions used in cpu_details.flags */
enum {
    F_SSE = 0, F_SSE2, F_SSE3, F_SSSE3, F_SSE41, F_SSE42,
    F_AVX, F_AVX2, F_AES, F_RDRAND, F_NX, F_LM, F_X2APIC,
    F_FMA, F_BMI1, F_BMI2, F_POPCNT, F_SMEP, F_SMAP,
};

static const char* flag_names[] = {
    "sse", "sse2", "sse3", "ssse3", "sse4_1", "sse4_2",
    "avx", "avx2", "aes", "rdrand", "nx", "lm", "x2apic",
    "fma", "bmi1", "bmi2", "popcnt", "smep", "smap",
};

static void read_brand(char out[49])
{
    uint32_t a, b, c, d;
    uint32_t* p = (uint32_t*)out;
    cpuid(0x80000000, 0, &a, &b, &c, &d);
    if (a < 0x80000004) { out[0] = 0; return; }
    for (uint32_t leaf = 0x80000002; leaf <= 0x80000004; leaf++) {
        cpuid(leaf, 0, &a, &b, &c, &d);
        *p++ = a; *p++ = b; *p++ = c; *p++ = d;
    }
    out[48] = 0;
    /* strip leading spaces Intel pads with */
    char* s = out;
    while (*s == ' ') s++;
    if (s != out) memmove(out, s, strlen(s) + 1);
}

/* Deterministic cache sizes via leaf 4; falls back to 0 if absent. */
static void read_caches(struct cpu_details* d)
{
    for (uint32_t i = 0; ; i++) {
        uint32_t a, b, c, dx;
        cpuid(4, i, &a, &b, &c, &dx);
        uint32_t type = a & 0x1f;
        if (type == 0) break;
        uint32_t level = (a >> 5) & 0x7;
        uint32_t ways = ((b >> 22) & 0x3ff) + 1;
        uint32_t parts = ((b >> 12) & 0x3ff) + 1;
        uint32_t line = (b & 0xfff) + 1;
        uint32_t sets = c + 1;
        uint32_t kb = ways * parts * line * sets / 1024;
        if (level == 1 && type == 1) d->cache_l1d_kb = kb;
        else if (level == 1 && type == 2) d->cache_l1i_kb = kb;
        else if (level == 2) d->cache_l2_kb = kb;
        else if (level == 3) d->cache_l3_kb = kb;
    }
}

void cpuinfo_query(int cpu, struct cpu_details* d)
{
    (void)cpu;   /* TODO: for non-BSP CPUs, run this on that CPU or cache at boot */
    memset(d, 0, sizeof * d);
    uint32_t a, b, c, dx, maxleaf;

    cpuid(0, 0, &maxleaf, &b, &c, &dx);
    memcpy(d->vendor + 0, &b, 4);
    memcpy(d->vendor + 4, &dx, 4);
    memcpy(d->vendor + 8, &c, 4);
    d->vendor[12] = 0;

    cpuid(1, 0, &a, &b, &c, &dx);
    d->stepping = a & 0xf;
    uint32_t model = (a >> 4) & 0xf;
    uint32_t family = (a >> 8) & 0xf;
    uint32_t ext_model = (a >> 16) & 0xf;
    uint32_t ext_family = (a >> 20) & 0xff;
    if (family == 0xf) family += ext_family;
    if (family == 0x6 || family == 0xf) model += ext_model << 4;
    d->family = family;
    d->model = model;
    d->apic_id = (b >> 24) & 0xff;

    uint64_t f = 0;
    if (dx & (1u << 25)) f |= 1ull << F_SSE;
    if (dx & (1u << 26)) f |= 1ull << F_SSE2;
    if (c & (1u << 0)) f |= 1ull << F_SSE3;
    if (c & (1u << 9)) f |= 1ull << F_SSSE3;
    if (c & (1u << 19)) f |= 1ull << F_SSE41;
    if (c & (1u << 20)) f |= 1ull << F_SSE42;
    if (c & (1u << 28)) f |= 1ull << F_AVX;
    if (c & (1u << 25)) f |= 1ull << F_AES;
    if (c & (1u << 30)) f |= 1ull << F_RDRAND;
    if (c & (1u << 12)) f |= 1ull << F_FMA;
    if (c & (1u << 23)) f |= 1ull << F_POPCNT;
    if (c & (1u << 21)) f |= 1ull << F_X2APIC;

    if (maxleaf >= 7) {
        cpuid(7, 0, &a, &b, &c, &dx);
        if (b & (1u << 3)) f |= 1ull << F_BMI1;
        if (b & (1u << 5)) f |= 1ull << F_AVX2;
        if (b & (1u << 7)) f |= 1ull << F_SMEP;
        if (b & (1u << 8)) f |= 1ull << F_BMI2;
        if (b & (1u << 20)) f |= 1ull << F_SMAP;
    }

    cpuid(0x80000000, 0, &a, &b, &c, &dx);
    if (a >= 0x80000001) {
        cpuid(0x80000001, 0, &a, &b, &c, &dx);
        if (dx & (1u << 20)) f |= 1ull << F_NX;
        if (dx & (1u << 29)) f |= 1ull << F_LM;
    }
    d->flags = f;

    /* Core/thread topology: leaf 0xB if present, else leaf 1 fallback. */
    cpuid(0xB, 0, &a, &b, &c, &dx);
    if (b & 0xffff) d->threads_per_pkg = b & 0xffff;
    cpuid(0xB, 1, &a, &b, &c, &dx);
    if (b & 0xffff) d->cores_per_pkg = (b & 0xffff);
    if (d->cores_per_pkg && d->threads_per_pkg)
        d->cores_per_pkg = d->threads_per_pkg / (d->threads_per_pkg / d->cores_per_pkg ? 1 : 1);
    if (!d->threads_per_pkg) d->threads_per_pkg = 1;
    if (!d->cores_per_pkg)   d->cores_per_pkg = 1;

    read_brand(d->brand);
    read_caches(d);
}

size_t cpuinfo_format(char* buf, size_t len, int cpu, const struct cpu_details* d)
{
    size_t n = 0;
    n += ksnprintf(buf + n, len - n, "processor\t: %d\n", cpu);
    n += ksnprintf(buf + n, len - n, "vendor_id\t: %s\n", d->vendor);
    n += ksnprintf(buf + n, len - n, "cpu family\t: %u\n", d->family);
    n += ksnprintf(buf + n, len - n, "model\t\t: %u\n", d->model);
    n += ksnprintf(buf + n, len - n, "model name\t: %s\n", d->brand);
    n += ksnprintf(buf + n, len - n, "stepping\t: %u\n", d->stepping);
    n += ksnprintf(buf + n, len - n, "cpu MHz\t\t: %u.%03u\n",
        d->mhz_x100 / 100, (d->mhz_x100 % 100) * 10);
    n += ksnprintf(buf + n, len - n, "cache size\t: %u KB\n", d->cache_l3_kb);
    n += ksnprintf(buf + n, len - n, "physical id\t: 0\n");
    n += ksnprintf(buf + n, len - n, "siblings\t: %u\n",
        d->threads_per_pkg);
    n += ksnprintf(buf + n, len - n, "core id\t\t: %u\n",
        d->apic_id / (d->threads_per_pkg ? d->threads_per_pkg : 1));
    n += ksnprintf(buf + n, len - n, "cpu cores\t: %u\n", d->cores_per_pkg);
    n += ksnprintf(buf + n, len - n, "apicid\t\t: %u\n", d->apic_id);
    n += ksnprintf(buf + n, len - n, "fpu\t\t: yes\n");
    n += ksnprintf(buf + n, len - n, "bogomips\t: 0.00\n");
    n += ksnprintf(buf + n, len - n, "flags\t\t:");
    for (int i = 0; i < (int)(sizeof flag_names / sizeof flag_names[0]); i++)
        if (d->flags & (1ull << i))
            n += ksnprintf(buf + n, len - n, " %s", flag_names[i]);
    n += ksnprintf(buf + n, len - n, "\n\n");
    return n;
}