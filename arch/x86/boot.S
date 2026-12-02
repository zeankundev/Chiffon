/* Multiboot1 entry: enter 32-bit protected mode with a 3 GiB/1 GiB PAE map. */
    .set MB_MAGIC, 0x1BADB002
    .set MB_FLAGS, 0x00000003

    .section .multiboot, "a"
    .balign 4
mb_header:
    .long MB_MAGIC
    .long MB_FLAGS
    .long -(MB_MAGIC + MB_FLAGS)

    .section .boot.text, "ax"
    .code32
    .globl _start
_start:
    cli
    cmp $0x2BADB002, %eax
    je 1f
0:  hlt
    jmp 0b
1:
    mov %ebx, mbi_saved
    mov $1, %eax
    cpuid
    test $0x40, %edx
    jz 0b
    mov $0x80000000, %eax
    cpuid
    cmp $0x80000001, %eax
    jb 0b
    mov $0x80000001, %eax
    cpuid
    test $0x00100000, %edx
    jz 0b
    mov $boot_stack_top, %esp
    lgdt boot_gdt_ptr
    ljmp $0x08, $2f
2:
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss

    /* One 2 MiB-page directory maps the first GiB both identity and high. */
    mov $boot_pd, %edi
    mov $0x83, %eax
    mov $512, %ecx
3:  mov %eax, (%edi)
    movl $0, 4(%edi)
    add $0x200000, %eax
    add $8, %edi
    loop 3b
    mov $boot_pdpt, %edi
    mov $boot_pd, %eax
    or $1, %eax
    mov %eax, 0(%edi)
    movl $0, 4(%edi)
    mov %eax, 24(%edi)
    movl $0, 28(%edi)
    mov %cr4, %eax
    or $0x30, %eax
    mov %eax, %cr4
    mov $boot_pdpt, %eax
    mov %eax, %cr3
    mov %cr0, %eax
    or $0x80000000, %eax
    mov %eax, %cr0
    mov $start32, %eax
    jmp *%eax

    .section .boot.data, "aw"
    .balign 8
boot_gdt:
    .quad 0
    .quad 0x00CF9A000000FFFF
    .quad 0x00CF92000000FFFF
boot_gdt_ptr:
    .word 3*8 - 1
    .long boot_gdt
    .globl mbi_saved
mbi_saved: .long 0

    .section .boot.bss, "aw", @nobits
    .balign 4096
    .globl boot_pdpt
boot_pdpt: .space 32
    .balign 4096
boot_pd:   .space 4096
    .balign 16
boot_stack: .space 4096
boot_stack_top:
