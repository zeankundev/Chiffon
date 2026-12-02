OUTPUT_FORMAT(elf32-i386)
ENTRY(_start)
KOFF = 0xC0000000;

SECTIONS
{
    . = 0x00100000;
    __load_start = .;
    .boot : {
        KEEP(*(.multiboot))
        *(.boot.text)
        *(.boot.data)
    }
    .boot.bss (NOLOAD) : { *(.boot.bss) }
    . = ALIGN(4096);
    . += KOFF;

    .text : AT(ADDR(.text) - KOFF) { *(.text .text.*) }
    . = ALIGN(4096);
    .rodata : AT(ADDR(.rodata) - KOFF) {
        *(.rodata .rodata.*)
        . = ALIGN(8);
        __kdrivers_start = .; KEEP(*(.kdrivers)) __kdrivers_end = .;
        . = ALIGN(4096);
        *(.initrd)
    }
    .data : AT(ADDR(.data) - KOFF) { *(.data .data.*) }
    __load_end = LOADADDR(.data) + SIZEOF(.data);
    .bss : AT(ADDR(.bss) - KOFF) {
        *(.bss .bss.*) *(COMMON)
        . = ALIGN(4096);
    }
    __bss_end = LOADADDR(.bss) + SIZEOF(.bss);
    __kernel_end_phys = __bss_end;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
