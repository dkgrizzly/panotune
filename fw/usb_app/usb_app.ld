/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Linker script for Milestone 4 USB Host Application in LPDDR (0x4000_0000). */

ENTRY(_app_start)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x40000000, LENGTH = 1024K
}

SECTIONS
{
    .text : {
        *(.text.start)
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > RAM

    .data : {
        *(.data .data.*)
        *(.sdata .sdata.*)
        . = ALIGN(4);
    } > RAM

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM

    __stack_top = ORIGIN(RAM) + LENGTH(RAM);
}
