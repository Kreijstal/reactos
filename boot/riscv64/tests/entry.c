/* SPDX-License-Identifier: GPL-2.0-or-later
 * Native RV64 test image. Both addresses below must identify the same word:
 * the first comes from DIR64 and the second from PC-relative instructions.
 */
#include "halp.h"

static volatile uint64_t Storage;
static volatile uint64_t *volatile Pointer = &Storage;

uint64_t
PeEntry(const void *Argument, uintptr_t Base)
{
    if (Base == RV_USER_BASE)
    {
        const RV_USER_INFO *Shared = Argument;
        volatile uint64_t Before;
        uint64_t After;
        register uint64_t Counter __asm__("a0");
        register uint64_t Service __asm__("a7") = 0;
        __asm__ volatile ("rdtime %0" : "=r"(Before));
        __asm__ volatile ("ecall" : "=r"(Counter) : "r"(Service) : "t0", "memory");
        __asm__ volatile ("rdtime %0" : "=r"(After));
        uint64_t Status = (uintptr_t)Shared != RV_USER_SHARED ||
            !Shared->Frequency || !Shared->HartCount || Before > Counter ||
            Counter > After || (uintptr_t)PeEntry != Base + 0x1000 ||
            Pointer != &Storage || Storage;
        if (!Status)
        {
            *Pointer = Shared->Frequency;
            Status = Storage != Shared->Frequency;
        }
        Counter = Status;
        Service = 1;
        __asm__ volatile ("ecall" :: "r"(Counter), "r"(Service) : "memory");
        __builtin_unreachable();
    }
    const RV_BOOT_INFO *Info = Argument;
    if (!Info->Timebase || !Info->HartCount || (Base >> 32) != 0xffffffff ||
        (uintptr_t)PeEntry != Base + 0x1000 || Pointer != &Storage || Storage)
        return 1;
    *Pointer = Info->HartCount;
    return Storage != Info->HartCount;
}
