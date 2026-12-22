/* SPDX-License-Identifier: GPL-2.0-or-later
 * Indirect buffers and fences on the running Cayman GFX ring (CP0), the
 * way Linux radeon ni.c emits them (cayman_ring_ib_execute and
 * cayman_fence_ring_emit) for VMID 0, without interrupts. The caller owns
 * the ring after the CP0 probe left it running; aruba_gfx.c sets it up.
 */
#ifndef RADEON_HOST_TEST
#include "radeon.h"
#define CpRead(P) READ_REGISTER_ULONG((PULONG)(P))
#define CpWrite(P,V) WRITE_REGISTER_ULONG((PULONG)(P), (V))
#define CpBarrier() KeMemoryBarrier()
#define CpDelay(Us) VideoPortStallExecution(Us)
#endif
#include "aruba_cp.h"

#define CP_RD(C, Offset) CpRead((C)->Regs + (Offset) / 4)
#define CP_WR(C, Offset, Value) CpWrite((C)->Regs + (Offset) / 4, (Value))
#define CP_PM4(Op, Count) (0xc0000000u | (((Count) - 1u) << 16) | ((Op) << 8))
#define CP_RB0_RPTR 0x8700u
#define CP_RB0_WPTR 0xc114u
#define CP_ME_CNTL 0x86d8u
#define CP_HALT 0x14000000u      /* CP_ME_HALT | CP_PFP_HALT */
#define CP_GRBM_STATUS 0x8010u
#define CP_GRBM_SOFT_RESET 0x8020u
#define CP_SOFT_RESET 0x4721u    /* CP, PA, SPI, SH, SX and VGT */
#define CP_ACTIVE 0xf77fc7d0u    /* GRBM_STATUS busy bits, as aruba_gfx.c */
#define CP_HDP_FLUSH 0x5480u     /* HDP_MEM_COHERENCY_FLUSH_CNTL */
/* PACKET3_ENGINE_ME | FULL_CACHE_ENA | TC_ACTION_ENA | SH_ACTION_ENA */
#define CP_SYNC ((1u << 31) | (1u << 20) | (1u << 23) | (1u << 27))

static void
CpEmit(ARUBA_CP *Cp, ULONG Word)
{
    Cp->Ring[Cp->Wptr] = Word;
    Cp->Wptr = (Cp->Wptr + 1) & (Cp->Size - 1);
}

static void
CpEmitSync(ARUBA_CP *Cp)
{
    CpEmit(Cp, CP_PM4(0x43, 4)); /* SURFACE_SYNC, whole address space */
    CpEmit(Cp, CP_SYNC);
    CpEmit(Cp, ~0u);
    CpEmit(Cp, 0);
    CpEmit(Cp, 10);
}

/* cayman_fence_ring_emit, padded, then the commit. Start is the write
 * pointer before this submission's first dword. */
static int
CpEmitFence(ARUBA_CP *Cp, ULONG Start, ULONG Sequence)
{
    CpEmitSync(Cp);              /* cayman_fence_ring_emit */
    CpEmit(Cp, CP_PM4(0x47, 5)); /* EVENT_WRITE_EOP */
    CpEmit(Cp, 0x514);           /* CACHE_FLUSH_AND_INV_EVENT_TS, index 5 */
    CpEmit(Cp, (ULONG)Cp->FenceVa);
    CpEmit(Cp, ((ULONG)(Cp->FenceVa >> 32) & 0xff) | (1u << 29)); /* 32-bit data, no IRQ */
    CpEmit(Cp, Sequence);
    CpEmit(Cp, 0);
    while ((Cp->Wptr - Start) & (Cp->Size - 1) & (ARUBA_CP_SUBMIT_DWORDS - 1))
        CpEmit(Cp, 0x80000000u); /* PACKET2 */

    /* The IB and ring went through the BAR: flush HDP before the CP reads. */
    CpBarrier();
    CP_WR(Cp, CP_HDP_FLUSH, 1);
    (void)CP_RD(Cp, CP_HDP_FLUSH);
    CP_WR(Cp, CP_RB0_WPTR, Cp->Wptr);
    if (CP_RD(Cp, CP_RB0_WPTR) != Cp->Wptr)
    {
        Cp->Running = 0;
        return 0;
    }
    return 1;
}

static int
CpRoom(ARUBA_CP *Cp)
{
    ULONG Rptr = CP_RD(Cp, CP_RB0_RPTR);
    return Rptr < Cp->Size && ((Rptr - Cp->Wptr - 1) & (Cp->Size - 1)) >= ARUBA_CP_SUBMIT_DWORDS;
}

int
RadeonArubaCpSubmit(ARUBA_CP *Cp, ULONG Slot, const ULONG *Ib, ULONG Dwords, ULONG Sequence)
{
    ULONGLONG Va = Cp->IbVa + 4ull * Slot * Cp->SlotDwords;
    volatile ULONG *Dst = Cp->Ib + (ULONGLONG)Slot * Cp->SlotDwords;
    ULONG i, Start = Cp->Wptr;
    if (!Cp->Running || Slot >= Cp->Slots || !Dwords || Dwords > Cp->SlotDwords ||
        (Va & 3) || (Va >> 40) || (Cp->FenceVa & 3) || (Cp->FenceVa >> 40))
        return 0;
    if (!CpRoom(Cp))
        return 0;
    for (i = 0; i < Dwords; ++i)
        Dst[i] = Ib[i];

    CpEmit(Cp, CP_PM4(0x18, 1)); /* MODE_CONTROL: DX10/11 */
    CpEmit(Cp, 1);
    CpEmit(Cp, CP_PM4(0x32, 3)); /* INDIRECT_BUFFER, VMID 0 */
    CpEmit(Cp, (ULONG)Va & ~3u);
    CpEmit(Cp, (ULONG)(Va >> 32) & 0xff);
    CpEmit(Cp, Dwords);
    CpEmitSync(Cp);              /* read caches, after the IB */
    return CpEmitFence(Cp, Start, Sequence);
}

/* A fence alone: the end-of-pipe event goes through the GFX pipeline, so
 * it signals only if the block can run (aruba_gating.c's ring test). */
int
RadeonArubaCpPing(ARUBA_CP *Cp, ULONG Sequence)
{
    if (!Cp->Running || (Cp->FenceVa & 3) || (Cp->FenceVa >> 40) || !CpRoom(Cp))
        return 0;
    return CpEmitFence(Cp, Cp->Wptr, Sequence);
}

ULONG
RadeonArubaCpFence(ARUBA_CP *Cp)
{
    ULONG Value = *Cp->Fence;
    CpBarrier();
    return Value;
}

void
RadeonArubaCpFlush(ARUBA_CP *Cp)
{
    CP_WR(Cp, CP_HDP_FLUSH, 1);
    (void)CP_RD(Cp, CP_HDP_FLUSH);
}

/* After a timeout, like the CP part of cayman_gpu_soft_reset: halt the ME
 * and PFP, then reset the graphics blocks. The ring is dead afterwards. */
int
RadeonArubaCpHalt(ARUBA_CP *Cp)
{
    ULONG i;
    Cp->Running = 0;
    CP_WR(Cp, CP_ME_CNTL, CP_HALT);
    CP_WR(Cp, CP_GRBM_SOFT_RESET, CP_SOFT_RESET);
    (void)CP_RD(Cp, CP_GRBM_SOFT_RESET);
    CpDelay(50);
    CP_WR(Cp, CP_GRBM_SOFT_RESET, 0);
    (void)CP_RD(Cp, CP_GRBM_SOFT_RESET);
    for (i = 0; i < 1000; ++i)
    {
        if (!(CP_RD(Cp, CP_GRBM_STATUS) & CP_ACTIVE))
            return CP_RD(Cp, CP_ME_CNTL) == CP_HALT;
        CpDelay(10);
    }
    return 0;
}

int
RadeonArubaCpLayout(ULONG Window, ULONG Bar, ULONGLONG Usable, ULONG IbBytes,
                    ULONGLONG Minimum, ULONGLONG *IbOffset,
                    ULONGLONG *HeapStart, ULONGLONG *HeapEnd)
{
    ULONGLONG Start = ((ULONGLONG)Window + 4095) & ~4095ull;
    ULONGLONG End = (Bar < Usable ? Bar : Usable) & ~4095ull;
    IbBytes = (IbBytes + 4095) & ~4095u;
    if (End < Start || End - Start < IbBytes + Minimum)
        return 0;
    *IbOffset = Start;
    *HeapStart = Start + IbBytes;
    *HeapEnd = End;
    return 1;
}
