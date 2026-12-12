/* SPDX-License-Identifier: GPL-2.0-or-later
 * Bootstrap an Sv39 address space using 4 KiB pages with separate RX/R/RW ranges.
 */
#include "halp.h"
#include "pe.h"

#define PAGE_SIZE 4096
#define PTE_VALID 1
#define PTE_READ 2
#define PTE_WRITE 4
#define PTE_EXECUTE 8
#define PTE_ACCESSED 64
#define PTE_DIRTY 128
#define SATP_SV39 (8ULL << 60)
#define VPN(Address, Level) (((Address) >> (12 + 9 * (Level))) & 511)

extern char __image_start[], __image_end[], __ro_start[], __rw_start[];
extern _Noreturn void RvSwitchAddressSpace(uint64_t Satp, uintptr_t Offset);
static _Alignas(PAGE_SIZE) uint64_t Root[512], Middle[512], Leaf[512];
static unsigned IdentityIndex;
RV_BOOT_INFO RvBootInfo;
static _Alignas(PAGE_SIZE) uint8_t PeBuffer[RV_PE_CAPACITY];
static RV_PE_IMAGE PeImage;

void
RvEnterPe(void)
{
    if (!PeImage.EntryRva)
        return;

    /* Native RV64 LP64 calling convention. The entry may return zero for
     * success, or keep control when used by a standalone payload. */
    typedef uint64_t (*RV_PE_ENTRY)(const RV_BOOT_INFO *, uintptr_t);
    RV_PE_ENTRY Entry = (RV_PE_ENTRY)(PeBuffer + PeImage.EntryRva);
    __asm__ volatile ("fence.i" ::: "memory");
    if (Entry(&RvBootInfo, (uintptr_t)PeBuffer))
        HalpStop("PE entry reported failure");
    HalpPrint("RV64 PE entry returned success\n");
}

static uint64_t
MakeEntry(uintptr_t Address, uint64_t Flags)
{
    return ((Address >> 12) << 10) | PTE_VALID | Flags;
}

void
RvDropIdentityMapping(void)
{
    Root[IdentityIndex] = 0;
    __asm__ volatile ("sfence.vma" ::: "memory");
}

_Noreturn void
RvBoot(uint64_t Hart, const void *Tree)
{
    uintptr_t Start = (uintptr_t)__image_start;
    uintptr_t End = (uintptr_t)__image_end;

    RvBootInfo.BootHart = Hart;
    if (!RvReadFdt(Tree, &RvBootInfo))
        HalpStop("invalid firmware device tree");
    if (Hart >= RV_MAX_HARTS || !(RvBootInfo.HartMask & (1ULL << Hart)))
        HalpStop("invalid boot hart");
    if (Start < RvBootInfo.RamStart || End - RvBootInfo.RamStart > RvBootInfo.RamBytes)
        HalpStop("image outside first memory bank");

    /* QEMU passes the optional PE file as an initrd. It must not overlap
     * firmware or the bootstrap. Copy and relocate before enabling paging. */
    if (RvBootInfo.InitrdStart || RvBootInfo.InitrdEnd)
    {
        if (RvBootInfo.InitrdStart < End || RvBootInfo.InitrdEnd <= RvBootInfo.InitrdStart ||
            RvBootInfo.InitrdEnd - RvBootInfo.RamStart > RvBootInfo.RamBytes)
            HalpStop("initrd bounds");
        const char *Error = RvLoadPe((const uint8_t *)RvBootInfo.InitrdStart,
                                    RvBootInfo.InitrdEnd - RvBootInfo.InitrdStart,
                                    PeBuffer, (uintptr_t)PeBuffer + RV_HIGH_ALIAS, &PeImage);
        if (Error)
            HalpStop(Error);
    }

    IdentityIndex = VPN(Start, 2);
    Root[IdentityIndex] = Root[VPN(Start + RV_HIGH_ALIAS, 2)] = MakeEntry((uintptr_t)Middle, 0);
    Middle[VPN(Start, 1)] = MakeEntry((uintptr_t)Leaf, 0);
    for (uintptr_t Page = Start; Page < End; Page += PAGE_SIZE)
    {
        uint64_t Access = PTE_READ | PTE_ACCESSED;
        if (Page < (uintptr_t)__ro_start)
            Access |= PTE_EXECUTE;
        if (Page >= (uintptr_t)__rw_start)
            Access |= PTE_WRITE | PTE_DIRTY;
        if (Page >= (uintptr_t)PeBuffer && Page - (uintptr_t)PeBuffer < sizeof(PeBuffer))
        {
            uint8_t Permissions = PeImage.Pages[(Page - (uintptr_t)PeBuffer) / PAGE_SIZE];
            if (!Permissions)
                continue;
            Access = PTE_READ | PTE_ACCESSED;
            if (Permissions & RV_PE_EXECUTE)
                Access |= PTE_EXECUTE;
            if (Permissions & RV_PE_WRITE)
                Access |= PTE_WRITE | PTE_DIRTY;
        }
        Leaf[VPN(Page, 0)] = MakeEntry(Page, Access);
    }

    RvSwitchAddressSpace(SATP_SV39 | ((uintptr_t)Root >> 12), RV_HIGH_ALIAS);
}
