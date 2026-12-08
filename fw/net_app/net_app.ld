/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Linker script for Milestone 5b Network + Web UI + Streaming Application in LPDDR. */

ENTRY(_app_start)

MEMORY
{
    SCRATCH (rwx) : ORIGIN = 0x30000000, LENGTH = 16K
    RAM     (rwx) : ORIGIN = 0x40000000, LENGTH = 1024K
}

SECTIONS
{
    .scratch (NOLOAD) : {
        __scratch_start = .;
        *(.scratch .scratch.*)
        . = ALIGN(4);
        __scratch_end = .;
    } > SCRATCH
    ASSERT(__scratch_end <= 0x30003B00, "SCRATCH leaves < 1280B for MP3 scratch stack")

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
    ASSERT(__bss_end + 65536 <= __stack_top, "RAM stack < 64KB")
}
