/* SPDX-License-Identifier: GPL-2.0-or-later
 * Start QEMU virt harts through the SBI Hart State Management extension.
 */
#include "halp.h"

extern void RvSecondaryEntry(void);
static uint64_t OnlineMask;
static uint64_t FlushedMask;

static void
KiWaitForHarts(uint64_t *Mask, uint64_t Expected, const char *Failure)
{
    uint64_t Start = HalpReadTime();
    while (__atomic_load_n(Mask, __ATOMIC_ACQUIRE) != Expected)
    {
        if (HalpReadTime() - Start > 2ULL * RvBootInfo.Timebase)
            HalpStop(Failure);
    }
}

_Noreturn void
KiRiscvSecondary(uint64_t Hart)
{
    uint64_t Pending;
    uint64_t Bit = 1ULL << Hart;

    /* With SIE clear, WFI wakes on SSIP without taking a trap. */
    __asm__ volatile ("csrci sip, 2\ncsrsi sie, 2" ::: "memory");
    __atomic_fetch_or(&OnlineMask, Bit, __ATOMIC_RELEASE);
    do
    {
        __asm__ volatile ("wfi\ncsrr %0, sip" : "=r"(Pending) :: "memory");
    } while (!(Pending & 2));

    __asm__ volatile ("csrci sip, 2\nsfence.vma" ::: "memory");
    __atomic_fetch_or(&FlushedMask, Bit, __ATOMIC_RELEASE);
    for (;;)
        __asm__ volatile ("wfi");
}

void
KiRiscvInitializeHarts(void)
{
    uint64_t Satp;
    uint64_t Others = RvBootInfo.HartMask & ~(1ULL << RvBootInfo.BootHart);
    uintptr_t PhysicalEntry = (uintptr_t)RvSecondaryEntry - RV_HIGH_ALIAS;

    __asm__ volatile ("csrr %0, satp" : "=r"(Satp));
    for (unsigned Hart = 0; Hart < RV_MAX_HARTS; ++Hart)
    {
        if ((Others & (1ULL << Hart)) && HalpStartHart(Hart, PhysicalEntry, Satp))
            HalpStop("SBI hart start");
    }
    KiWaitForHarts(&OnlineMask, Others, "secondary startup timeout");
    RvDropIdentityMapping();
    if (Others && HalpSendIpi(Others))
        HalpStop("SBI IPI");
    KiWaitForHarts(&FlushedMask, Others, "remote TLB flush timeout");
}
