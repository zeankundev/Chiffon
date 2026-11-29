/* aarch64 CPU identification from the architectural ID registers.  MIDR_EL1 names the implementer
 * and core; MPIDR_EL1 is per CPU.  Caches are not reported here: CLIDR/CCSIDR are per-level and
 * would need a full walk, so cache sizes stay 0 (printed as unknown). */
#include "kernel.h"
#include "cpuinfo.h"

static const char *implementer_name(uint32_t impl) {
    switch (impl) {
    case 0x41: return "ARM";
    case 0x42: return "Broadcom";
    case 0x43: return "Cavium";
    case 0x44: return "DEC";
    case 0x46: return "Fujitsu";
    case 0x48: return "HiSilicon";
    case 0x4E: return "NVIDIA";
    case 0x50: return "APM";
    case 0x51: return "Qualcomm";
    case 0x53: return "Samsung";
    case 0x56: return "Marvell";
    case 0x61: return "Apple";
    case 0x69: return "Intel";
    case 0xC0: return "Ampere";
    default:   return "unknown";
    }
}

/* Part numbers the kernel knows by name; anything else prints as the raw part number. */
static const char *part_name(uint32_t impl, uint32_t part) {
    if (impl == 0x41) switch (part) {
        case 0xD03: return "Cortex-A53";
        case 0xD05: return "Cortex-A55";
        case 0xD07: return "Cortex-A57";
        case 0xD08: return "Cortex-A72";
        case 0xD09: return "Cortex-A73";
        case 0xD0A: return "Cortex-A75";
        case 0xD0B: return "Cortex-A76";
        case 0xD0C: return "Neoverse-N1";
        case 0xD0D: return "Cortex-A77";
        case 0xD40: return "Neoverse-V1";
        case 0xD41: return "Cortex-A78";
        case 0xD4F: return "Neoverse-V2";
        default: break;
    }
    return 0;
}

void cpu_ident_probe(int cpu) {
    struct cpu_ident *id = cpu_ident_slot(cpu);
    uint64_t midr, mpidr;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));

    uint32_t impl = (midr >> 24) & 0xFF, variant = (midr >> 20) & 0xF;
    uint32_t part = (midr >> 4) & 0xFFF, rev = midr & 0xF;

    const char *vend = implementer_name(impl);
    size_t i = 0;
    for (; vend[i] && i < sizeof id->vendor - 1; i++) id->vendor[i] = vend[i];
    id->vendor[i] = 0;

    const char *named = part_name(impl, part);
    if (named) {
        size_t k = 0;
        for (; named[k] && k < sizeof id->model_name - 1; k++) id->model_name[k] = named[k];
        id->model_name[k] = 0;
    } else {
        /* fall back to "Implementer part 0xNNN" so the line is still informative */
        size_t k = 0;
        const char *pre = "implementer ";
        for (; pre[k]; k++) id->model_name[k] = pre[k];
        for (int sh = 4; sh >= 0; sh -= 4) id->model_name[k++] = "0123456789abcdef"[(impl >> sh) & 0xF];
        const char *mid = " part ";
        for (size_t j = 0; mid[j]; j++) id->model_name[k++] = mid[j];
        for (int sh = 8; sh >= 0; sh -= 4) id->model_name[k++] = "0123456789abcdef"[(part >> sh) & 0xF];
        id->model_name[k] = 0;
    }

    id->family = impl;                 /* the implementer is the closest thing to a family here */
    id->model = part;
    id->stepping = (variant << 4) | rev;
    id->apic_or_mpidr = (uint32_t)(mpidr & 0xFFFFFF);
    id->flags_lo = id->flags_hi = 0;   /* feature list comes from ID_AA64ISAR* and is not decoded yet */

    __asm__ volatile("" ::: "memory");
    id->valid = 1;
}
