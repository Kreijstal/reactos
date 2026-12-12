/* SPDX-License-Identifier: GPL-2.0-or-later */
.section .text.entry, "ax"
.globl RvEntry
RvEntry:
    /* OpenSBI passes the hart ID and physical FDT pointer in a0 and a1. */
    csrw sie, zero
    csrci sstatus, 2
    la sp, __stack_top
    la t0, __bss_start
    la t1, __bss_end
1:
    bgeu t0, t1, 2f
    sd zero, 0(t0)
    addi t0, t0, 8
    j 1b
2:
    tail RvBoot

.globl RvSwitchAddressSpace
RvSwitchAddressSpace:
    sfence.vma
    csrw satp, a0
    sfence.vma
    /* Both aliases exist until the high-half C entry takes over. */
    add sp, sp, a1
    la t0, KiRiscvStartup
    add t0, t0, a1
    jr t0

#include "layout.h"

/* SBI hart_start enters with paging disabled, a0 = hart and a1 = satp. */
.globl RvSecondaryEntry
RvSecondaryEntry:
    csrw sie, zero
    csrci sstatus, 2
    la sp, RvSecondaryStacks
    addi t0, a0, 1
    slli t0, t0, RV_STACK_SHIFT
    add sp, sp, t0
    sfence.vma
    csrw satp, a1
    sfence.vma
    li t0, RV_HIGH_ALIAS
    add sp, sp, t0
    la t1, KiRiscvSecondary
    add t1, t1, t0
    jr t1

.section .bss, "aw", @nobits
.balign 4096
RvSecondaryStacks:
    .space (RV_MAX_HARTS << RV_STACK_SHIFT)
