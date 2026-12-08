/* SPDX-License-Identifier: GPL-2.0-or-later */
OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY { SRAM (rwx) : ORIGIN = 0x20060, LENGTH = 0x1dfa0 }
PHDRS { code PT_LOAD FLAGS(5); data PT_LOAD FLAGS(6); }

SECTIONS {
    .text : { KEEP(*(.text.entry)) *(.text .text.*) } > SRAM :code
    .rodata : { *(.rodata .rodata.*) *(.srodata .srodata.*) } > SRAM :code
    .data : { *(.data .data.*) *(.sdata .sdata.*) } > SRAM :data
    PROVIDE(__global_pointer$ = ADDR(.data) + 0x800);
    .bss (NOLOAD) : {
        . = ALIGN(8);
        __bss_start = .;
        *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > SRAM :data
    __stack_top = 0x40000;
    __stack_bottom = __stack_top - 0x2000;
    __logo_append = ALIGN(__bss_end, 1024);
    ASSERT(__bss_end <= __stack_bottom, "SPL leaves less than 8 KiB stack")
    ASSERT(DEFINED(__logo_max) ? __logo_append + __logo_max <= __stack_bottom : 1,
           "64 KiB Logo would overwrite SPL stack")
}
