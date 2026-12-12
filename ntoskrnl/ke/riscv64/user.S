/* SPDX-License-Identifier: GPL-2.0-or-later
 * One synchronous U-mode call on the boot hart. No scheduling or interrupts.
 */
#include "layout.h"
.text
.globl KiRiscvRunUser
KiRiscvRunUser:
    addi sp, sp, -160
    sd ra, 0(sp)
    sd gp, 8(sp)
    sd tp, 16(sp)
    csrrci t0, sstatus, 2
    sd t0, 24(sp)
    csrrw t0, sscratch, sp
    sd t0, 32(sp)
    la t0, .Ltrap
    csrrw t0, stvec, t0
    sd t0, 40(sp)
    csrrsi t0, scounteren, 2
    sd t0, 48(sp)
    csrrw t0, sie, zero
    sd t0, 56(sp)
    .set offset, 64
    .irp reg,s0,s1,s2,s3,s4,s5,s6,s7,s8,s9,s10,s11
    sd \reg, offset(sp)
    .set offset, offset + 8
    .endr

    csrw sepc, a0
    li t0, 0x120 /* clear SPP and SPIE */
    csrc sstatus, t0
    .irp reg,ra,gp,tp,t0,t1,t2,t3,t4,t5,t6,a2,a3,a4,a5,a6,a7,s0,s1,s2,s3,s4,s5,s6,s7,s8,s9,s10,s11
    mv \reg, zero
    .endr
    li a0, RV_USER_SHARED
    li a1, RV_USER_BASE
    li sp, RV_USER_STACK_TOP
    sret

.balign 4
.Ltrap:
    csrr t0, scause
    addi t0, t0, -8 /* U-mode ECALL */
    beqz t0, .Lservice
    addi t0, t0, -7 /* store page fault */
    bnez t0, .Lfailed
    csrr t0, stval
    li t1, RV_USER_SHARED
    bne t0, t1, .Lfailed
    li a0, 2
    j .Lreturn
.Lservice:
    beqz a7, .Lcounter
    addi t0, a7, -1
    bnez t0, .Lfailed
    snez a0, a0
    j .Lreturn
.Lfailed:
    li a0, 1
.Lreturn:
    csrr sp, sscratch
    ld t0, 40(sp)
    csrw stvec, t0
    ld t0, 32(sp)
    csrw sscratch, t0
    ld t0, 48(sp)
    csrw scounteren, t0
    ld t0, 56(sp)
    csrw sie, t0
    .set offset, 64
    .irp reg,s0,s1,s2,s3,s4,s5,s6,s7,s8,s9,s10,s11
    ld \reg, offset(sp)
    .set offset, offset + 8
    .endr
    ld ra, 0(sp)
    ld gp, 8(sp)
    ld tp, 16(sp)
    ld t0, 24(sp)
    addi sp, sp, 160
    csrw sstatus, t0
    ret

.Lcounter:
    csrr t0, sepc
    addi t0, t0, 4
    csrw sepc, t0
    rdtime a0
    sret
