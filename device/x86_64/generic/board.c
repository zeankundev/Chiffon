/* x86_64 "generic" board: any PC-compatible machine booted by a Multiboot-1 loader.
 * Hardware used: COM1 serial console, 8259 PIC + 8254 PIT (100 Hz), ATA PIO disk on the
 * primary channel.  Real PCs without legacy ATA/COM need a custom board (see docs/BOARD-SHIM.md).
 * The "qemu" board includes this file and only changes how power-off works. */
#ifndef BOARD_NAME
#define BOARD_NAME "generic"
#endif
#include "kernel.h"
#include "bootmem.h"
#include "drivers/ns16550_io.h"
#include "drivers/pic_pit.h"
#include "drivers/ata_pio.h"
#include "drivers/x86_platform.h"
#include "drivers/x86io.h"

#define COM1 0x3F8
static struct bootmem memory;
static char cmdline_buf[256];
static int com1_ok;                              /* a serial port answered at COM1; output is optional */
static uintptr_t root_module;
static size_t root_module_size;

static const void *mb_pointer(uintptr_t start, size_t size) {
    if (!start || start >= BOOTMEM_LIMIT || size > BOOTMEM_LIMIT - start)
        panic("mem: invalid Multiboot data at %lx", start);
    return P2V(start);
}

static void mb_reserve(uintptr_t start, size_t size) {
    if (!size) return;
    mb_pointer(start, size);
    bootmem_add(memory.reserved, &memory.nreserved, start, size);
}

static const char *mb_string(uintptr_t start) {
    const char *s = mb_pointer(start, 1);
    size_t limit = BOOTMEM_LIMIT - start;
    if (limit > 4096) limit = 4096;
    for (size_t i = 0; i < limit; i++) {
        if (!s[i]) {
            mb_reserve(start, i + 1);
            return s;
        }
    }
    panic("mem: unterminated Multiboot string at %lx", start);
}

static void mb_memory_map(uintptr_t start, size_t size) {
    if (!size) panic("mem: empty Multiboot memory map");
    const uint8_t *p = mb_pointer(start, size);
    mb_reserve(start, size);
    while (size) {
        uint32_t length, type;
        uint64_t base, bytes;
        if (size < sizeof length) panic("mem: truncated Multiboot memory map");
        memcpy(&length, p, sizeof length);
        if (length < 20 || length > size - sizeof length)
            panic("mem: invalid Multiboot memory record length");
        memcpy(&base, p + 4, sizeof base);
        memcpy(&bytes, p + 12, sizeof bytes);
        memcpy(&type, p + 20, sizeof type);
        if (type == 1) {
#if ARCH_X86
            if (base < ARCH_PHYS_LIMIT) {
                if (bytes > ARCH_PHYS_LIMIT - base) bytes = ARCH_PHYS_LIMIT - base;
                bootmem_add(memory.ram, &memory.nram, base, bytes);
            }
#else
            bootmem_add(memory.ram, &memory.nram, base, bytes);
#endif
        } else {
#if ARCH_X86
            if (base < ARCH_PHYS_LIMIT) {
                if (bytes > ARCH_PHYS_LIMIT - base) bytes = ARCH_PHYS_LIMIT - base;
                bootmem_add(memory.reserved, &memory.nreserved, base, bytes);
            }
#else
            bootmem_add(memory.reserved, &memory.nreserved, base, bytes);
#endif
        }
        p += sizeof length + length;
        size -= sizeof length + length;
    }
}

void board_early_init(uintptr_t mbi) {
    com1_ok = ns16550_io_probe(COM1);
    if (com1_ok) ns16550_io_init(COM1);

    if (mbi & 3) panic("mem: unaligned Multiboot information");
    const uint32_t *m = mb_pointer(mbi, 88);
    uint32_t flags = m[0];
    mb_reserve(mbi, flags & (1u << 12) ? 116 : 88);
    bootmem_add(memory.reserved, &memory.nreserved, 0, arch_kernel_end());
    if (flags & (1u << 6)) {
        mb_memory_map(m[12], m[11]);
    } else if (flags & 1u) {
        kprintf("mem: no Multiboot map, using reported contiguous upper memory\n");
        bootmem_add(memory.ram, &memory.nram, 0x100000, (uintptr_t)m[2] * 1024);
    } else {
        panic("mem: no Multiboot memory information");
    }
    if (flags & (1u << 2))
        strlcpy(cmdline_buf, mb_string(m[4]), sizeof cmdline_buf);
    if (flags & (1u << 3) && m[5]) {
        if (m[6] & 3) panic("mem: unaligned Multiboot module table");
        const uint32_t *mods = mb_pointer(m[6], (size_t)m[5] * 16);
        mb_reserve(m[6], (size_t)m[5] * 16);
        for (uint32_t i = 0; i < m[5]; i++, mods += 4) {
            if (mods[1] < mods[0]) panic("mem: invalid Multiboot module range");
            mb_reserve(mods[0], mods[1] - mods[0]);
            if (mods[2]) {
                const char *name = mb_string(mods[2]);
                if (!strcmp(name, "chiffon-root")) {
                    if (root_module || mods[1] == mods[0] || (mods[1] - mods[0]) % 512)
                        panic("boot: invalid root module");
                    root_module = mods[0];
                    root_module_size = mods[1] - mods[0];
                }
            }
        }
    }
    if ((flags & (3u << 4)) == (3u << 4)) panic("mem: conflicting Multiboot symbol tables");
    if (flags & (1u << 4)) mb_reserve(m[9], (size_t)m[7] + m[8]);
    if (flags & (1u << 5)) mb_reserve(m[9], (size_t)m[7] * m[8]);
    if (flags & (1u << 7)) mb_reserve(m[14], m[13]);               /* BIOS drive table */
    if (flags & (1u << 8)) {
        uint16_t length;
        memcpy(&length, mb_pointer(m[15], sizeof length), sizeof length);
        mb_reserve(m[15], sizeof length + length);               /* BIOS configuration table */
    }
    if (flags & (1u << 9)) mb_string(m[16]);                     /* bootloader name */
    if (flags & (1u << 10)) mb_reserve(m[17], 20);                /* APM table */
    if (flags & (1u << 11)) {
        mb_reserve(m[18], 512);                                  /* VBE controller info */
        mb_reserve(m[19], 256);                                  /* VBE mode info */
    }
    if (flags & (1u << 12)) {
        uint64_t base;
        memcpy(&base, (const uint8_t *)m + 88, sizeof base);
#if ARCH_X86
        uintptr_t fb_bytes = (uintptr_t)m[24] * m[26];
        if (base < ARCH_PHYS_LIMIT && fb_bytes <= ARCH_PHYS_LIMIT - base)
            bootmem_add(memory.reserved, &memory.nreserved, (uintptr_t)base, fb_bytes);
#else
        bootmem_add(memory.reserved, &memory.nreserved, base, (uint64_t)m[24] * m[26]);
#endif
        mb_fb_boot_info(m);
    }
#if ARCH_X86
    bootmem_prepare(&memory, ARCH_PHYS_LIMIT);
#else
    bootmem_prepare(&memory, 0xC0000000UL);                       /* leave the PCI hole unused */
#endif
}
void board_mem_range(uintptr_t *s, uintptr_t *e) { bootmem_get(&memory, 0, s, e); }
int board_mem_extra(int i, uintptr_t *s, uintptr_t *e) { return bootmem_get(&memory, i + 1, s, e); }
const char *board_cmdline(void) { return cmdline_buf; }
void board_console_putc(int c) { if (com1_ok) ns16550_io_putc(COM1, c); }
int board_console_getc(void) { return com1_ok ? ns16550_io_getc(COM1) : -1; }

static uint8_t cmos_read(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}

static unsigned rtc_value(uint8_t value, int binary) {
    return binary ? value : (value >> 4) * 10 + (value & 15);
}

static int leap_year(unsigned year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static uint64_t rtc_epoch(void) {
    static const unsigned month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    for (unsigned attempt = 0; attempt < 10000; attempt++) {
        if (cmos_read(0x0a) & 0x80) continue;           /* update in progress */
        uint8_t sec = cmos_read(0), min = cmos_read(2), hour = cmos_read(4);
        uint8_t day = cmos_read(7), month = cmos_read(8), year = cmos_read(9);
        uint8_t century = cmos_read(0x32), status = cmos_read(0x0b);
        if ((cmos_read(0x0a) & 0x80) || cmos_read(0) != sec) continue;
        if (!(cmos_read(0x0d) & 0x80)) return 0;        /* RTC contents invalid */

        int binary = status & 4, pm = hour & 0x80;
        unsigned s = rtc_value(sec, binary), m = rtc_value(min, binary);
        unsigned h = rtc_value(hour & 0x7f, binary);
        if (!(status & 2)) {
            if (h < 1 || h > 12) return 0;
            h = h % 12 + (pm ? 12 : 0);
        }
        unsigned c = rtc_value(century, binary), yy = rtc_value(year, binary);
        unsigned y = (c >= 19 && c <= 21 ? c : (yy < 70 ? 20 : 19)) * 100 + yy;
        unsigned mo = rtc_value(month, binary), d = rtc_value(day, binary);
        if (yy > 99 || y < 1970 || mo < 1 || mo > 12 || d < 1 ||
            d > month_days[mo - 1] + (mo == 2 && leap_year(y)) ||
            h >= 24 || m >= 60 || s >= 60) return 0;

        uint64_t days = d - 1;
        for (unsigned i = 1970; i < y; i++) days += 365 + leap_year(i);
        for (unsigned i = 1; i < mo; i++) days += month_days[i - 1] + (i == 2 && leap_year(y));
        return days * 86400 + h * 3600 + m * 60 + s;
    }
    return 0;
}

/* Measure the TSC against PIT channel 2 before enabling the scheduler timer. */
static void init_cpu_clock(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!(d & (1u << 4))) return;
    uint8_t gate = inb(0x61);
    unsigned period = 1193182 / HZ;
    outb(0x61, gate & ~3u);
    outb(0x43, 0xb0);
    outb(0x42, period & 0xff);
    outb(0x42, period >> 8);
    uint64_t start = cputime_counter();
    outb(0x61, (gate & ~2u) | 1u);
    for (unsigned i = 0; i < 100000; i++) {
        if (inb(0x61) & 0x20) {
            cputime_init((cputime_counter() - start) * HZ);
            break;
        }
    }
    outb(0x61, gate);
}

void board_init(void) {
    clock_set_boot_epoch(rtc_epoch());
    init_cpu_clock();
    pic_pit_init(HZ);
    if (com1_ok) driver_note("ns16550", "COM1 serial console 115200 8N1", DRV_CHAR);
    driver_note("pic-pit", "8259 PIC + 8254 PIT, 100 Hz tick", DRV_MISC);
    driver_note("ata-pio", "legacy ATA PIO disk (primary master)", DRV_BLOCK);
    kprintf("board: %s %s (PIC/PIT/COM1/ATA)\n", ARCH_NAME, BOARD_NAME);
    /* LAPIC and CPU discovery run from kmain() via smp_init(), once, after init has started. */
}
void board_irq(struct trapframe *tf) {
    unsigned v = tf->trapno;
    irq_account(v - 32);
    pic_eoi(v);
    if (v == 32) timer_tick(TF_FROM_USER(tf));
    else irq_dispatch(v - 32);                       /* drivers registered with irq_register() */
}

void board_restart(void) {
    outb(0xcf9, 0x06); /* chipset reset, including QEMU PC */
    for (unsigned i = 0; i < 100000; i++) {
        if (!(inb(0x64) & 2)) { outb(0x64, 0xfe); break; }
    }
    /* Fall back to a processor reset on machines without a reset controller. */
    const struct { uint16_t limit; uintptr_t base; } __attribute__((packed)) empty_idt = {0, 0};
    __asm__ volatile("lidt %0; int3" :: "m"(empty_idt) : "memory");
    arch_halt();
}

void board_poweroff(void) {
#ifdef BOARD_QEMU
    /* ACPI is firmware-described: find the FADT/DSDT and obtain the S5 sleep
     * type from the _S5 object.  Hard-coding 0x2000 requests type 0, which is
     * not the ACPI soft-off state on most machines. */
    uint16_t pm1a = 0, pm1b = 0, slp_typa = 0, slp_typb = 0;
    const uint8_t *rsdp = 0;
    for (uintptr_t p = 0xE0000; p < 0x100000; p += 16) {
        const uint8_t *q = P2V(p);
        if (!memcmp(q, "RSD PTR ", 8)) {
            unsigned sum = 0; for (unsigned i = 0; i < 20; i++) sum += q[i];
            if (!(sum & 255)) { rsdp = q; break; }
        }
    }
    if (rsdp) {
        uint32_t rsdt = *(const uint32_t *)(rsdp + 16);
        const uint8_t *root = P2V(rsdt);
        if (!memcmp(root, "RSDT", 4)) {
            uint32_t len = *(const uint32_t *)(root + 4);
            if (len >= 36 && len < 65536) {
                const uint32_t *entries = (const uint32_t *)(root + 36);
                for (unsigned i = 0; i < (len - 36) / 4; i++) {
                    const uint8_t *t = P2V(entries[i]);
                    if (memcmp(t, "FACP", 4)) continue;
                    uint32_t flen = *(const uint32_t *)(t + 4);
                    if (flen < 90 || flen > 4096) break;
                    pm1a = *(const uint32_t *)(t + 64);
                    pm1b = *(const uint32_t *)(t + 68);
                    uint32_t dsdt = *(const uint32_t *)(t + 40);
                    const uint8_t *d = P2V(dsdt);
                    if (memcmp(d, "DSDT", 4)) break;
                    uint32_t dlen = *(const uint32_t *)(d + 4);
                    if (dlen < 40 || dlen > 1024 * 1024) break;
                    /* AML encoding: NameOp, _S5_, PackageOp, count, two
                     * integer literals.  Support Zero/One/Byte/Word/DWord. */
                    for (uint32_t j = 36; j + 10 < dlen; j++) {
                        if (d[j] != 0x08 || memcmp(d + j + 1, "_S5_", 4)) continue;
                        uint32_t k = j + 5;
                        if (d[k] == 0x12) k += 2; /* Package length (common short form) */
                        else continue;
                        if (k >= dlen) break;
                        k++; /* element count */
                        uint32_t vals[2] = {0, 0};
                        for (int n = 0; n < 2 && k < dlen; n++) {
                            uint8_t op = d[k++];
                            if (op == 0x00 || op == 0x01) vals[n] = op;
                            else if (op == 0x0A && k < dlen) vals[n] = d[k++];
                            else if (op == 0x0B && k + 1 < dlen) { vals[n] = *(const uint16_t *)(d+k); k += 2; }
                            else if (op == 0x0C && k + 3 < dlen) { vals[n] = *(const uint32_t *)(d+k); k += 4; }
                            else break;
                        }
                        slp_typa = (uint16_t)((vals[0] & 7) << 10);
                        slp_typb = (uint16_t)((vals[1] & 7) << 10);
                        break;
                    }
                    break;
                }
            }
        }
    }
    if (pm1a && slp_typa) {
        outw((uint16_t)pm1a, (uint16_t)(slp_typa | (1u << 13)));
        if (pm1b) outw((uint16_t)pm1b, (uint16_t)(slp_typb | (1u << 13)));
    } else {
        /* Compatibility path for older QEMU/Bochs firmware without discoverable
         * ACPI tables. */
        outw(0x604, 0x2000); outw(0xB004, 0x2000);
    }
#else
    kprintf("\nSystem halted. It is now safe to power off.\n");
#endif
    arch_halt();
}

static int module_root_selected(void) {
    const char *root = cmdline_get("root");
    return root && !strcmp(root, "module");
}
int board_blk_init(void) {
    if (!module_root_selected()) return ata_init();
    if (!root_module) { kprintf("root: boot module missing\n"); return -1; }
    kprintf("root: using read-only boot module (%lu KiB)\n", (unsigned long)(root_module_size / 1024));
    return 0;
}
uint64_t board_blk_sectors(void) { return module_root_selected() ? root_module_size / 512 : ata_nsect; }
int board_blk_read(uint64_t lba, void *buf, uint32_t n) {
    if (!module_root_selected()) return ata_read(lba, buf, n);
    uint64_t sectors = root_module_size / 512;
    if (!root_module || lba > sectors || n > sectors - lba) return -1;
    memcpy(buf, (const uint8_t *)P2V(root_module) + lba * 512, (size_t)n * 512);
    return 0;
}
int board_blk_write(uint64_t lba, const void *buf, uint32_t n) {
    return module_root_selected() ? -1 : ata_write(lba, buf, n);
}

int board_net_probe(void) {
    /* Network device discovery and initialization happens via drivers/x86_64/virtio_net.c.
     * The virtio-net-pci driver will auto-probe via the PCI driver during drivers_init().
     * This function just signals that we've attempted to set up networking; if no device
     * was found, that's OK -- networking is optional. */
    return 0;
}
