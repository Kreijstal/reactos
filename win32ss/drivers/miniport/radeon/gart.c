/* SPDX-License-Identifier: GPL-2.0-or-later
 * The PCIE GART of Cayman/ARUBA, programmed as Linux v6.6 ni.c
 * cayman_pcie_gart_enable/disable and evergreen_mc_program's system
 * aperture do it, but on a running adapter: the system aperture covers
 * VRAM before the L1 TLB leaves physical mode, so scanout, the rings and
 * the DMA engines keep reaching VRAM unchanged. Only context 0 is used.
 */
#ifndef RADEON_HOST_TEST
#include "radeon.h"
#define GartRead(P) READ_REGISTER_ULONG((PULONG)(P))
#define GartWrite(P,V) WRITE_REGISTER_ULONG((PULONG)(P), (V))
#define GartBarrier() KeMemoryBarrier()
#endif
#include "gart.h"

#define VM_L2_CNTL 0x1400u
#define VM_L2_CNTL2 0x1404u
#define VM_L2_CNTL3 0x1408u
#define VM_CONTEXT0_CNTL 0x1410u
#define VM_CONTEXT0_CNTL2 0x1430u
#define VM_INVALIDATE_REQUEST 0x1478u
#define VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR 0x1518u
#define VM_CONTEXT0_PAGE_TABLE_BASE_ADDR 0x153cu
#define VM_CONTEXT0_PAGE_TABLE_START_ADDR 0x155cu
#define VM_CONTEXT0_PAGE_TABLE_END_ADDR 0x157cu
#define MC_VM_SYSTEM_APERTURE_LOW_ADDR 0x2034u
#define MC_VM_SYSTEM_APERTURE_HIGH_ADDR 0x2038u
#define MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR 0x203cu
#define MC_VM_MX_L1_TLB_CNTL 0x2064u
#define HDP_MEM_COHERENCY_FLUSH_CNTL 0x5480u

/* (0xA << 7) | ENABLE_L1_TLB | ENABLE_L1_FRAGMENT_PROCESSING |
 * SYSTEM_ACCESS_MODE_NOT_IN_SYS | ENABLE_ADVANCED_DRIVER_MODEL |
 * SYSTEM_APERTURE_UNMAPPED_ACCESS_PASS_THRU */
#define GART_L1_TLB 0x55bu
/* ENABLE_L2_CACHE | ENABLE_L2_FRAGMENT_PROCESSING | both LRU updates by
 * write | EFFECTIVE_L2_QUEUE_SIZE(7) | CONTEXT1_IDENTITY_ACCESS_MODE(1) */
#define GART_L2 0x0005c603u
#define GART_L2_INVALIDATE 3u      /* INVALIDATE_ALL_L1_TLBS | INVALIDATE_L2_CACHE */
/* L2_CACHE_BIGK_ASSOCIATIVITY | BANK_SELECT(6) | L2_CACHE_BIGK_FRAGMENT_SIZE(6) */
#define GART_L2_3 0x00130006u
/* ENABLE_CONTEXT | PAGE_TABLE_DEPTH(0) | RANGE_PROTECTION_FAULT_ENABLE_DEFAULT */
#define GART_CONTEXT0 0x11u

/* The registers RadeonGartEnable writes, in the order Disable puts them
 * back; context 0 goes off first. */
static const ULONG GartRegs[RADEON_GART_SAVED] = {
    VM_CONTEXT0_CNTL, MC_VM_MX_L1_TLB_CNTL, VM_L2_CNTL, VM_L2_CNTL2, VM_L2_CNTL3,
    VM_CONTEXT0_CNTL2, VM_CONTEXT0_PAGE_TABLE_START_ADDR, VM_CONTEXT0_PAGE_TABLE_END_ADDR,
    VM_CONTEXT0_PAGE_TABLE_BASE_ADDR, VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR,
    MC_VM_SYSTEM_APERTURE_LOW_ADDR, MC_VM_SYSTEM_APERTURE_HIGH_ADDR,
    MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR, 0x15d4u, 0x15d8u, 0x15dcu,
};

#define GART_RD(G, Offset) GartRead((G)->Regs + (Offset) / 4)
#define GART_WR(G, Offset, Value) GartWrite((G)->Regs + (Offset) / 4, (Value))

ULONGLONG
RadeonGartPlace(ULONG FbLocation, ULONGLONG *VramStart, ULONGLONG *VramEnd)
{
    const ULONGLONG Mask = 0xffffffffffull; /* 40-bit MC */
    ULONGLONG Start = (ULONGLONG)(FbLocation & 0xffff) << 24;
    ULONGLONG End = ((ULONGLONG)(FbLocation >> 16) << 24) | 0xffffff;
    if (End < Start || End > Mask)
        return 0;
    *VramStart = Start;
    *VramEnd = End;
    /* radeon_gtt_location, gtt_base_align 0 */
    if (Start > Mask - End)
        return Start >= RADEON_GART_BYTES ? Start - RADEON_GART_BYTES : 0;
    return Mask - End >= RADEON_GART_BYTES ? End + 1 : 0;
}

static ULONGLONG
GartDummy(const RADEON_GART *G)
{
    /* rs600_gart_get_page_entry for RADEON_GART_PAGE_DUMMY */
    return (G->Dummy & ~0xfffull) | RADEON_PTE_SYSTEM;
}

void
RadeonGartSet(RADEON_GART *G, ULONG Index, ULONGLONG Physical)
{
    if (Index < RADEON_GART_PAGES)
        G->Table[Index] = (Physical & ~0xfffull) | RADEON_PTE_PAGE;
}

void
RadeonGartClear(RADEON_GART *G, ULONG Index)
{
    if (Index < RADEON_GART_PAGES)
        G->Table[Index] = GartDummy(G);
}

/* cayman_pcie_gart_tlb_flush */
void
RadeonGartFlush(RADEON_GART *G)
{
    GartBarrier();
    GART_WR(G, HDP_MEM_COHERENCY_FLUSH_CNTL, 1);
    GART_WR(G, VM_INVALIDATE_REQUEST, 1);
}

void
RadeonGartEnable(RADEON_GART *G)
{
    ULONGLONG End = G->Base + RADEON_GART_BYTES - 1;
    ULONG i;

    for (i = 0; i < RADEON_GART_SAVED; ++i)
        G->Saved[i] = GART_RD(G, GartRegs[i]);
    for (i = 0; i < RADEON_GART_PAGES; ++i)
        G->Table[i] = GartDummy(G);
    GartBarrier();
    GART_WR(G, HDP_MEM_COHERENCY_FLUSH_CNTL, 1);

    /* evergreen_mc_program: VRAM is the system aperture; misses go to
     * the scratch page after the table. */
    GART_WR(G, MC_VM_SYSTEM_APERTURE_LOW_ADDR, (ULONG)(G->VramStart >> 12));
    GART_WR(G, MC_VM_SYSTEM_APERTURE_HIGH_ADDR, (ULONG)(G->VramEnd >> 12));
    GART_WR(G, MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR,
            (ULONG)((G->TableVa + RADEON_GART_TABLE_BYTES) >> 12));

    /* cayman_pcie_gart_enable, with the L1 TLB last: until then every
     * client still runs on physical addresses. */
    GART_WR(G, VM_L2_CNTL, GART_L2);
    GART_WR(G, VM_L2_CNTL2, GART_L2_INVALIDATE);
    GART_WR(G, VM_L2_CNTL3, GART_L2_3);
    GART_WR(G, VM_CONTEXT0_PAGE_TABLE_START_ADDR, (ULONG)(G->Base >> 12));
    GART_WR(G, VM_CONTEXT0_PAGE_TABLE_END_ADDR, (ULONG)(End >> 12));
    GART_WR(G, VM_CONTEXT0_PAGE_TABLE_BASE_ADDR, (ULONG)(G->TableVa >> 12));
    GART_WR(G, VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR, (ULONG)(G->Dummy >> 12));
    GART_WR(G, VM_CONTEXT0_CNTL2, 0);
    GART_WR(G, VM_CONTEXT0_CNTL, GART_CONTEXT0);
    GART_WR(G, 0x15d4u, 0);
    GART_WR(G, 0x15d8u, 0);
    GART_WR(G, 0x15dcu, 0);
    GART_WR(G, MC_VM_MX_L1_TLB_CNTL, GART_L1_TLB);
    RadeonGartFlush(G);
    G->Enabled = 1;
}

void
RadeonGartDisable(RADEON_GART *G)
{
    ULONG i;
    if (!G->Enabled)
        return;
    GART_WR(G, VM_CONTEXT0_CNTL, 0);
    /* The L1 TLB back to physical before the aperture moves. */
    GART_WR(G, MC_VM_MX_L1_TLB_CNTL, G->Saved[1]);
    for (i = 2; i < RADEON_GART_SAVED; ++i)
        GART_WR(G, GartRegs[i], G->Saved[i]);
    GART_WR(G, VM_CONTEXT0_CNTL, G->Saved[0]);
    RadeonGartFlush(G);
    G->Enabled = 0;
}
