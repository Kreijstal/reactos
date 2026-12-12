/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "halp.h"

#define SCAUSE_TIMER ((1ULL << 63) | 5)
static volatile uint64_t TickCount;
static volatile uintptr_t ProbeAddress;
static uint64_t TickPeriod;

uint64_t
HalpReadTime(void)
{
    uint64_t Time;
    __asm__ volatile ("rdtime %0" : "=r"(Time));
    return Time;
}

uint64_t
HalpClockTicks(void)
{
    return TickCount;
}

static void __attribute__((interrupt("supervisor"), aligned(4)))
HalpTrap(void)
{
    uint64_t Cause;
    __asm__ volatile ("csrr %0, scause" : "=r"(Cause));
    if (Cause == 13 && ProbeAddress) /* Load page fault on the old identity mapping. */
    {
        uintptr_t FaultAddress, Pc;
        __asm__ volatile ("csrr %0, stval" : "=r"(FaultAddress));
        if (FaultAddress != ProbeAddress)
            HalpStop("unexpected fault address");
        ProbeAddress = 0;
        __asm__ volatile ("csrr %0, sepc" : "=r"(Pc));
        __asm__ volatile ("csrw sepc, %0" :: "r"(Pc + 4));
        return;
    }
    if (Cause != SCAUSE_TIMER)
        HalpStop("unexpected supervisor trap");
    if (HalpSetTimer(HalpReadTime() + TickPeriod))
        HalpStop("SBI timer rearm");
    ++TickCount;
}

void
HalpInitializeClock(void)
{
    TickPeriod = RvBootInfo.Timebase / 100;
    __asm__ volatile ("csrw stvec, %0" :: "r"(HalpTrap) : "memory");
    /* Force a four-byte load so the handler can resume at the next instruction. */
    ProbeAddress = (uintptr_t)&RvBootInfo - RV_HIGH_ALIAS;
    __asm__ volatile (".option push\n.option norvc\nld zero, 0(%0)\n.option pop"
                      :: "r"(ProbeAddress) : "memory");
    if (ProbeAddress)
        HalpStop("identity mapping retained");

    if (!TickPeriod || HalpSetTimer(HalpReadTime() + TickPeriod))
        HalpStop("SBI timer setup");
    __asm__ volatile ("csrs sie, %0\ncsrsi sstatus, 2" :: "r"(1UL << 5) : "memory");
}
