/* 32-bit protected-mode traps, int 0x80, and scheduler context switching. */
    .code32
    .text
    .globl start32
start32:
    mov $kboot_stack_top, %esp
    xor %ebp, %ebp
    push mbi_saved
    call stack_guard_init
    add $4, %esp
    push mbi_saved
    call kmain
1:  hlt
    jmp 1b

    .extern mbi_saved
.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
isr\n:
.if (\n==8)||(\n==10)||(\n==11)||(\n==12)||(\n==13)||(\n==14)||(\n==17)
    push $\n
.else
    push $0
    push $\n
.endif
    jmp isr_common
.endr

    .globl isr128
isr128:
    push $0
    push $128
    jmp isr_common

isr_common:
    pushal
    cld
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    push %esp
    call trap_c
    add $4, %esp
    .globl trap_return
trap_return:
    call cputime_return
    popal
    add $8, %esp
    iret

    .globl arch_switch
arch_switch:
    push %ebp
    push %ebx
    push %esi
    push %edi
    mov 20(%esp), %eax
    mov %esp, (%eax)
    mov 24(%esp), %esp
    pop %edi
    pop %esi
    pop %ebx
    pop %ebp
    ret

    .section .rodata
    .balign 4
    .globl isr_table
isr_table:
.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    .long isr\n
.endr

    .bss
    .balign 16
kboot_stack: .space 16384
kboot_stack_top:
