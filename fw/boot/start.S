/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Minimal CRT0 startup for PanoTune 8 KB BRAM bootloader. */

    .section .text.start
    .global _start
_start:
    la      sp, __stack_top
    /* Clear BSS */
    la      t0, __bss_start
    la      t1, __bss_end
1:
    bgeu    t0, t1, 2f
    sw      zero, 0(t0)
    addi    t0, t0, 4
    j       1b
2:
    call    boot_main
3:
    j       3b
