/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Linker script for PanoTune 8 KB internal BRAM bootloader (0x0000_0000). */

ENTRY(_start)

MEMORY
{
    BOOT_RAM (rwx) : ORIGIN = 0x00000000, LENGTH = 8K
}

SECTIONS
{
    .text : {
        *(.text.start)
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > BOOT_RAM

    .data : {
        *(.data .data.*)
        *(.sdata .sdata.*)
        . = ALIGN(4);
    } > BOOT_RAM

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > BOOT_RAM

    __stack_top = ORIGIN(BOOT_RAM) + LENGTH(BOOT_RAM);
}
