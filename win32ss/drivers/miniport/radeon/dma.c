/* SPDX-License-Identifier: GPL-2.0-or-later
 * Linux radeon reference: ni_dma.c, r600_dma.c, nid.h and sid.h.
 * Both generations use the same untiled WRITE, FENCE and NOP packets.
 */
#ifndef RADEON_HOST_TEST
#include "radeon.h"
#define DmaRead(P) READ_REGISTER_ULONG((PULONG)(P))
#define DmaWrite(P,V) WRITE_REGISTER_ULONG((PULONG)(P), (V))
#define DmaBarrier() KeMemoryBarrier()
#define DmaDelay() VideoPortStallExecution(1)
#endif
#include "dma.h"

#define RING_MASK (RADEON_RING_WORDS - 1)
#define GPU_LIMIT (1ULL << 40)

int
RadeonDmaBind(RADEON_DMA_QUEUE *Q, ULONG Family, volatile RADEON_DMA_MEMORY *Memory,
              ULONGLONG RingAddress, volatile ULONG *Rptr, volatile ULONG *Wptr,
              ULONGLONG Surface, ULONG Width, ULONG Height, ULONG Pitch, ULONG Bytes)
{
    if (!Q || Q->Memory || !Memory || !Rptr || !Wptr || Rptr == Wptr ||
        (Family != CHIP_ARUBA && Family != CHIP_OLAND && Family != CHIP_HAINAN) ||
        !RingAddress || (RingAddress & 255) || RingAddress > GPU_LIMIT - sizeof(*Memory) ||
        (Surface & 3) || Surface > GPU_LIMIT - Bytes ||
        (Surface < RingAddress + sizeof(*Memory) && RingAddress < Surface + Bytes) ||
        !Width || !Height || (Pitch & 3) || Width > Pitch / 4 ||
        (ULONGLONG)Pitch * Height > Bytes || DmaRead(Rptr) || DmaRead(Wptr))
        return 0;
    Q->Family = Family;
    Q->Width = Width;
    Q->Height = Height;
    Q->Pitch = Pitch;
    Q->Surface = Surface;
    Q->FenceAddress = RingAddress + FIELD_OFFSET(RADEON_DMA_MEMORY, Fence);
    Q->Rptr = Rptr;
    Q->Wptr = Wptr;
    Q->HdpFlush = NULL;
    Q->Put = Q->Sequence = Q->Fault = 0;
    Q->Memory = Memory;
    return 1;
}

static void
RadeonEmit(RADEON_DMA_QUEUE *Q, ULONG Word)
{
    Q->Memory->Ring[Q->Put] = Word;
    Q->Put = (Q->Put + 1) & RING_MASK;
}

static int
RadeonDmaWrite(RADEON_DMA_QUEUE *Q, ULONGLONG Dest, const ULONG *Pixels, ULONG Count)
{
    ULONG Get, Slots, I;

    /* Hardware pointers count bytes. Leave one word unused to distinguish
     * an empty ring from a full ring. Publish on an eight-word boundary. */
    Get = DmaRead(Q->Rptr);
    if ((Get & 3) || Get >= sizeof(Q->Memory->Ring) || DmaRead(Q->Wptr) != Q->Put * 4)
    {
        Q->Fault = 1;
        return 0;
    }
    Slots = (Count + 7 + 7) & ~7u;
    if (Slots > (((Get / 4) - Q->Put - 1) & RING_MASK))
        return 0;

    if (!++Q->Sequence)
        ++Q->Sequence;
    Q->Memory->Fence = 0;
    RadeonEmit(Q, 0x20000000u | Count);
    RadeonEmit(Q, (ULONG)Dest);
    RadeonEmit(Q, (ULONG)(Dest >> 32));
    for (I = 0; I < Count; ++I)
        RadeonEmit(Q, Pixels[I]);
    RadeonEmit(Q, 0x60000000u);
    RadeonEmit(Q, (ULONG)Q->FenceAddress);
    RadeonEmit(Q, (ULONG)(Q->FenceAddress >> 32));
    RadeonEmit(Q, Q->Sequence);
    while (Q->Put & 7)
        RadeonEmit(Q, 0xf0000000u);
    DmaBarrier();
    (void)Q->Memory->Ring[(Q->Put - 1) & RING_MASK];
    /* A ring in local VRAM needs the host data path flushed before WPTR.
     * See radeon_ring_commit and r600_mmio_hdp_flush. */
    if (Q->HdpFlush)
        DmaWrite(Q->HdpFlush, 1);
    DmaWrite(Q->Wptr, Q->Put * 4);
    for (I = 0; I < 2000; ++I)
    {
        if (Q->Memory->Fence == Q->Sequence && DmaRead(Q->Rptr) == Q->Put * 4)
        {
            DmaBarrier();
            return 1;
        }
        DmaDelay();
    }
    /* A timeout never releases the allocation or replays the transfer. */
    Q->Fault = 1;
    return 0;
}

/* Exercise the exact publication and completion path before touching scanout. */
int
RadeonDmaProbe(RADEON_DMA_QUEUE *Q)
{
    const ULONG Pattern = 0x7adac0de;
    if (!Q || !Q->Memory || Q->Fault)
        return 0;
    Q->Memory->Probe = ~Pattern;
    DmaBarrier();
    if (Q->Memory->Probe != ~Pattern ||
        !RadeonDmaWrite(Q, Q->FenceAddress + sizeof(ULONG), &Pattern, 1) ||
        Q->Memory->Probe != Pattern)
    {
        Q->Fault = 1;
        return 0;
    }
    return 1;
}

int
RadeonDmaUpload(RADEON_DMA_QUEUE *Q, const FB_UPLOAD *U, ULONG Size)
{
    ULONG Count;
    ULONGLONG Dest;

    if (!Q || !Q->Memory || Q->Fault || !U || Size < FIELD_OFFSET(FB_UPLOAD, Pixels))
        return 0;
    Count = U->Count;
    if (!Count || Count > FB_MAX_PIXELS ||
        Size != FIELD_OFFSET(FB_UPLOAD, Pixels) + Count * sizeof(ULONG) ||
        U->Y >= Q->Height || U->X >= Q->Width || Count > Q->Width - U->X)
        return 0;
    Dest = Q->Surface + (ULONGLONG)U->Y * Q->Pitch + U->X * 4;
    return RadeonDmaWrite(Q, Dest, U->Pixels, Count);
}
