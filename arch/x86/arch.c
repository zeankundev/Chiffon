#include "kernel.h"

extern uint32_t boot_pdpt[];
extern uint32_t isr_table[48];
extern void isr128(void);
extern char trap_return[];

uintptr_t arch_kernel_end(void) {
    extern char __kernel_end_phys[];
    return (uintptr_t)__kernel_end_phys;
}

struct tss {
    uint32_t prev, esp0;
    uint16_t ss0, pad0;
    uint32_t esp1; uint16_t ss1, pad1;
    uint32_t esp2; uint16_t ss2, pad2;
    uint32_t cr3, eip, eflags, eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint16_t es, pad3, cs, pad4, ss, pad5, ds, pad6, fs, pad7, gs, pad8;
    uint16_t ldt, pad9, iomap;
} __attribute__((packed));
static struct tss tss;
static uint64_t gdt[8];
struct gate { uint16_t lo, sel; uint8_t zero, attr; uint16_t hi; } __attribute__((packed));
static struct gate idt[256];
static uintptr_t current_root;

#define PTE_ADDR 0x000FFFFFFFFFF000ULL
#define PTE_P 1ULL
#define PTE_RW 2ULL
#define PTE_US 4ULL
#define PTE_PWT 8ULL
#define PTE_PCD 16ULL
#define PTE_PS 0x80ULL
#define PTE_NX (1ULL << 63)
#define PTE_ACCESS (PTE_RW | PTE_US | PTE_NX)

static inline uint64_t *pdpt(uintptr_t root) { return P2V(root); }
static inline uint64_t *pd_for(uint64_t *root, unsigned index) {
    return P2V((uintptr_t)(root[index] & PTE_ADDR));
}

uintptr_t arch_kernel_root(void) { return (uintptr_t)boot_pdpt; }

void arch_set_kstack(uintptr_t top) { tss.esp0 = top; }

static void set_gate(unsigned n, uintptr_t addr, uint8_t attr) {
    idt[n] = (struct gate){addr & 0xFFFF, 0x08, 0, attr, (addr >> 16) & 0xFFFF};
}

void arch_init(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000U), "c"(0));
    if (a < 0x80000001U) panic("x86 requires extended CPUID for NX");
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000001U), "c"(0));
    if (!(d & (1U << 20))) panic("x86 requires NX support");
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if ((d & ((1U << 24) | (1U << 25))) != ((1U << 24) | (1U << 25)))
        panic("x86 requires FXSR and SSE support");
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0xC0000080));
    lo |= 1U << 11;
    __asm__ volatile("wrmsr" :: "c"(0xC0000080), "a"(lo), "d"(hi));

    gdt[1] = 0x00CF9A000000FFFFULL;
    gdt[2] = 0x00CF92000000FFFFULL;
    gdt[3] = 0x00CFFA000000FFFFULL;
    gdt[4] = 0x00CFF2000000FFFFULL;
    uintptr_t tb = (uintptr_t)&tss;
    uint32_t lim = sizeof tss - 1;
    gdt[5] = (lim & 0xFFFF) | ((uint64_t)(tb & 0xFFFFFF) << 16) |
             (0x89ULL << 40) | ((uint64_t)((lim >> 16) & 0xF) << 48) |
             ((uint64_t)((tb >> 24) & 0xFF) << 56);
    tss.ss0 = 0x10;
    tss.iomap = sizeof tss;
    struct { uint16_t limit; uint32_t base; } __attribute__((packed)) gp = {
        sizeof gdt - 1, (uint32_t)(uintptr_t)gdt
    };
    __asm__ volatile("lgdt %0" :: "m"(gp));
    __asm__ volatile("ljmp $0x08, $1f\n1:\n mov $0x10, %%ax\n mov %%ax, %%ds\n mov %%ax, %%es\n mov %%ax, %%ss"
                     ::: "eax", "memory");
    __asm__ volatile("ltr %0" :: "r"((uint16_t)0x28));

    for (unsigned i = 0; i < 48; i++) set_gate(i, isr_table[i], 0x8E);
    set_gate(128, (uintptr_t)isr128, 0xEE);
    struct { uint16_t limit; uint32_t base; } __attribute__((packed)) ip = {
        sizeof idt - 1, (uint32_t)(uintptr_t)idt
    };
    __asm__ volatile("lidt %0" :: "m"(ip));

    uint32_t cr0, cr4;
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
    cr0 = (cr0 & ~4U) | 2U | (1U << 16);
    __asm__ volatile("mov %0,%%cr0" :: "r"(cr0) : "memory");
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    cr4 |= 0x600;
    __asm__ volatile("mov %0,%%cr4" :: "r"(cr4) : "memory");
    __asm__ volatile("fninit");
    kprintf("arch: x86 32-bit PAE/NX GDT/IDT ready\n");
}

void trap_c(struct trapframe *tf) {
    uint32_t n = tf->trapno;
    if (n == 128) {
        syscall_dispatch(tf);
        return;
    }
    int user = TF_FROM_USER(tf);
    if (n >= 32 && n < 48) {
        cputime_kernel();
        board_irq(tf);
        if (user) proc_user_return(tf);
        return;
    }
    if (user) {
        uint32_t cr2 = 0;
        if (n == 14) __asm__ volatile("mov %%cr2,%0" : "=r"(cr2));
        trap_user_fault(tf, n == 14 ? "page fault" : n == 6 ? "illegal instruction" : "exception",
                        n == 14 ? cr2 : tf->eip, n == 0 ? 8 : n == 6 ? 4 : 11);
    }
    if (n == 14) {
        uint32_t cr2;
        __asm__ volatile("mov %%cr2,%0" : "=r"(cr2));
        panic("kernel page fault err=%x eip=%p cr2=%p", tf->err, (void *)tf->eip, (void *)cr2);
    }
    panic("kernel exception %u err=%x eip=%p", n, tf->err, (void *)tf->eip);
}

void arch_idle(void) { __asm__ volatile("sti; hlt; cli"); }
void arch_halt(void) { __asm__ volatile("cli"); for (;;) __asm__ volatile("hlt"); }

void arch_aspace_switch(uintptr_t root) {
    if (root == current_root) return;
    current_root = root;
    __asm__ volatile("mov %0,%%cr3" :: "r"(root) : "memory");
}

uintptr_t arch_aspace_new(void) {
    uintptr_t pa = pmm_alloc();
    if (!pa) return 0;
    uint64_t *dst = P2V(pa), *src = P2V(arch_kernel_root());
    memset(dst, 0, PAGE_SIZE);
    dst[3] = src[3];
    return pa;
}

void arch_aspace_free(uintptr_t root) {
    uint64_t *l3 = P2V(root);
    for (unsigned i = 0; i < 3; i++) {
        if (!(l3[i] & PTE_P)) continue;
        uint64_t *pd = pd_for(l3, i);
        for (unsigned j = 0; j < 512; j++) {
            if (!(pd[j] & PTE_P)) continue;
            uint64_t *pt = P2V((uintptr_t)(pd[j] & PTE_ADDR));
            for (unsigned k = 0; k < 512; k++)
                if (pt[k] & PTE_P) pmm_free((uintptr_t)(pt[k] & PTE_ADDR));
            pmm_free((uintptr_t)(pd[j] & PTE_ADDR));
        }
        pmm_free((uintptr_t)(l3[i] & PTE_ADDR));
    }
    pmm_free(root);
}

static uint64_t page_access(int prot) {
    return (prot ? PTE_US : 0) | ((prot & VM_WRITE) ? PTE_RW : 0) |
           ((prot & VM_EXEC) ? 0 : PTE_NX);
}

static uint64_t *walk(uintptr_t root, uintptr_t va, int create) {
    uint64_t *l3 = P2V(root);
    unsigned x = va >> 30;
    if (!(l3[x] & PTE_P)) {
        if (!create) return 0;
        uintptr_t np = pmm_alloc();
        if (!np) return 0;
        memset(P2V(np), 0, PAGE_SIZE);
        l3[x] = np | PTE_P | PTE_RW | PTE_US;
    }
    uint64_t *pd = pd_for(l3, x);
    unsigned y = (va >> 21) & 511;
    if (!(pd[y] & PTE_P)) {
        if (!create) return 0;
        uintptr_t np = pmm_alloc();
        if (!np) return 0;
        memset(P2V(np), 0, PAGE_SIZE);
        pd[y] = np | PTE_P | PTE_RW | PTE_US;
    }
    uint64_t *pt = P2V((uintptr_t)(pd[y] & PTE_ADDR));
    return &pt[(va >> 12) & 511];
}

int arch_map(uintptr_t root, uintptr_t va, uintptr_t pa, int prot) {
    uint64_t *pte = walk(root, va, 1);
    if (!pte) return -1;
    *pte = pa | PTE_P | page_access(prot);
    return 0;
}
int arch_map_device_user(uintptr_t root, uintptr_t va, uintptr_t pa, int prot) {
    uint64_t *pte = walk(root, va, 1);
    if (!pte) return -1;
    *pte = pa | PTE_P | page_access(prot & ~VM_EXEC) | PTE_PCD | PTE_PWT;
    return 0;
}
uintptr_t arch_translate(uintptr_t root, uintptr_t va) {
    uint64_t *pte = walk(root, va, 0);
    return pte && (*pte & PTE_P) ? (uintptr_t)(*pte & PTE_ADDR) : 0;
}
int arch_page_prot(uintptr_t root, uintptr_t va) {
    uint64_t *pte = walk(root, va, 0);
    if (!pte || (*pte & (PTE_P | PTE_US)) != (PTE_P | PTE_US)) return 0;
    return VM_READ | ((*pte & PTE_RW) ? VM_WRITE : 0) | ((*pte & PTE_NX) ? 0 : VM_EXEC);
}
void arch_protect(uintptr_t root, uintptr_t va, int prot) {
    uint64_t *pte = walk(root, va, 0);
    if (!pte || !(*pte & PTE_P)) return;
    *pte = (*pte & ~PTE_ACCESS) | page_access(prot);
    __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
}
uintptr_t arch_unmap(uintptr_t root, uintptr_t va) {
    uint64_t *pte = walk(root, va, 0);
    if (!pte || !(*pte & PTE_P)) return 0;
    uintptr_t pa = (uintptr_t)(*pte & PTE_ADDR);
    *pte = 0;
    __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
    return pa;
}
void arch_prune_user_tables(uintptr_t root, uintptr_t va) {
    uint64_t entry = pdpt(root)[va >> 30];
    if (!(entry & PTE_P)) return;
    /* PAE loads the root entries into the CPU on CR3 writes. Keep those page
     * directories until address-space teardown and reclaim empty leaf tables. */
    uintptr_t detached[3];
    int count = mm_detach_empty_tables((uintptr_t)(entry & PTE_ADDR), va, 1, PTE_ADDR, detached);
    if (count && root == current_root)
        __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
    for (int i = 0; i < count; i++) pmm_free(detached[i]);
}
void arch_sync_icache(void *va, size_t n) { (void)va; (void)n; }

int arch_map_device(uintptr_t pa, size_t len) {
    if (!len || pa >= ARCH_PHYS_LIMIT || len > ARCH_PHYS_LIMIT - pa) return -1;
    uint64_t *l3 = P2V(arch_kernel_root());
    uint64_t *pd = pd_for(l3, 3);
    uintptr_t end = pa + len;
    uintptr_t base = pa & ~((uintptr_t)(1U << 21) - 1);
    for (; base < end; base += 1U << 21) {
        unsigned i = base >> 21;
        uint64_t entry = pd[i];
        if (entry & PTE_PS) {
            uintptr_t ptpa = pmm_alloc();
            if (!ptpa) return -1;
            uint64_t *pt = P2V(ptpa);
            uintptr_t base = (uintptr_t)(entry & 0x000FFFFFFFE00000ULL);
            uint64_t flags = entry & (PTE_RW | PTE_PWT | PTE_PCD | PTE_NX);
            for (unsigned j = 0; j < 512; j++) pt[j] = (base + (j << 12)) | PTE_P | flags;
            pd[i] = ptpa | PTE_P | PTE_RW;
        }
        uint64_t *pt = P2V((uintptr_t)(pd[i] & PTE_ADDR));
        uintptr_t first = pa > base ? pa : base;
        uintptr_t stop = end < base + (1U << 21) ? end : base + (1U << 21);
        for (uintptr_t addr = first & ~(PAGE_SIZE - 1); addr < stop; addr += PAGE_SIZE) {
            pt[(addr >> 12) & 511] |= PTE_PCD | PTE_PWT;
            void *va = P2V(addr);
            __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
        }
    }
    return 0;
}

struct trapframe *arch_kstack_setup(uintptr_t top, uintptr_t *ksp, const struct trapframe *src) {
    struct trapframe *tf = (struct trapframe *)(top - sizeof *tf);
    *tf = *src;
    uint32_t *sp = (uint32_t *)tf;
    *--sp = (uint32_t)(uintptr_t)trap_return;
    for (int i = 0; i < 4; i++) *--sp = 0;
    *ksp = (uintptr_t)sp;
    return tf;
}
void arch_tf_user(struct trapframe *tf, uintptr_t entry, uintptr_t sp) {
    memset(tf, 0, sizeof *tf);
    tf->eip = entry; tf->esp = sp; tf->cs = 0x1B; tf->ss = 0x23; tf->eflags = 0x202;
}
void arch_uctx_init(struct arch_uctx *u) {
    memset(u, 0, sizeof *u);
    *(uint16_t *)u->fx = 0x37F;
    *(uint32_t *)(u->fx + 24) = 0x1F80;
}
void arch_uctx_save(struct arch_uctx *u) { __asm__ volatile("fxsave (%0)" :: "r"(u->fx) : "memory"); }
void arch_uctx_set_tls(struct arch_uctx *u, uintptr_t tls) { u->tls_base = tls; }
void arch_uctx_restore(struct arch_uctx *u) { __asm__ volatile("fxrstor (%0)" :: "r"(u->fx) : "memory"); }
