#pragma once
#include <stdint.h>

#define ARCH_X86 1
#define ARCH_NAME "x86"
#define ELF_MACHINE 3
#define DMAP_BASE 0xC0000000UL
#define USER_TOP 0xC0000000UL
#define ARCH_PHYS_LIMIT 0x40000000UL
#define AUX_HWCAP 0

/* Layout matches the pushal/vector/error/iret frame in entry.S. */
struct trapframe {
    uint32_t edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;
    uint32_t trapno, err;
    uint32_t eip, cs, eflags, esp, ss;
};
struct arch_uctx {
    uint8_t fx[512] __attribute__((aligned(16)));
    uint32_t tls_base;
};
#define TF_SYSNO(tf) ((long)(tf)->eax)
#define TF_A0(tf) ((long)(tf)->ebx)
#define TF_A1(tf) ((long)(tf)->ecx)
#define TF_A2(tf) ((long)(tf)->edx)
#define TF_A3(tf) ((long)(tf)->esi)
#define TF_A4(tf) ((long)(tf)->edi)
#define TF_A5(tf) ((long)(tf)->ebp)
#define TF_RET(tf) ((tf)->eax)
#define TF_SP(tf) ((tf)->esp)
#define TF_PC(tf) ((tf)->eip)
#define TF_FROM_USER(tf) (((tf)->cs & 3) == 3)
