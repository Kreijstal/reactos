/* SPDX-License-Identifier: GPL-2.0-or-later
 * Exercise the RV64 bootstrap before adding the NT loader block and executive.
 */
#include "halp.h"

_Noreturn void
KiRiscvStartup(void)
{
    uintptr_t Pc, Satp;
    uint64_t Start;

    __asm__ volatile ("auipc %0, 0" : "=r"(Pc));
    __asm__ volatile ("csrr %0, satp" : "=r"(Satp));
    if ((Pc >> 32) != 0xffffffff || (Satp >> 60) != 8)
        HalpStop("Sv39 handoff");
    KiRiscvInitializeHarts();

    HalpPrint("RV64 boot hart=");
    HalpPrintNumber(RvBootInfo.BootHart);
    HalpPrint(" timebase=");
    HalpPrintNumber(RvBootInfo.Timebase);
    HalpPrint("\n");
    Start = HalpReadTime();
    HalpInitializeClock();
    while (HalpClockTicks() < 3)
        __asm__ volatile ("wfi");
    if (HalpReadTime() - Start < 3ULL * (RvBootInfo.Timebase / 100))
        HalpStop("early timer interrupt");

    RvEnterPe();
    HalpPrint("RV64 PASS ram=");
    HalpPrintNumber(RvBootInfo.RamBytes >> 20);
    HalpPrint("MiB Sv39 timer harts=");
    HalpPrintNumber(RvBootInfo.HartCount);
    HalpPrint("\n");
    HalpStop(NULL);
}
