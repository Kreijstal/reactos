/* SPDX-License-Identifier: GPL-2.0-or-later
 * Packet layout: Mesa nouveau/nvc0/nvc0_transfer.c, nvc0_winsys.h.
 * Publication and semaphore layout: Linux nouveau_dma.c and nvc0_fence.c.
 */
#ifndef NV_HOST_TEST
#include "../uefifb/uefifb.h"
#define NvBarrier() KeMemoryBarrier()
#define NvLoad(P) READ_REGISTER_ULONG((PULONG)(P))
#define NvStore(P, V) WRITE_REGISTER_ULONG((PULONG)(P), (V))
#define NvDelay() VideoPortStallExecution(1)
#endif
#include "submit.h"

#if FB_MAX_PIXELS + 14 > NV_SLOT_WORDS || (NV_SLOTS & (NV_SLOTS - 1)) != 0
#error Invalid GPFIFO slot geometry
#endif

#define NV_GET (0x88 / 4)
#define NV_PUT (0x8c / 4)
#define NV_VA_LIMIT (1ULL << 40)
#define NV_INC(Method, Count) (0x20004000u | ((Count) << 16) | ((Method) >> 2))

NV_RESULT
NvBindQueue(NV_QUEUE *Q, ULONG Chip, volatile NV_DMA *Dma,
            ULONGLONG DmaVa, volatile ULONG *Userd, ULONGLONG SurfaceVa,
            ULONG SurfaceBytes, ULONG Pitch, ULONG Width, ULONG Height)
{
    ULONG Index;
    if (!Q || Q->Dma || !Dma || !Userd || (Chip != NV_GF114 && Chip != NV_GP106) ||
        !DmaVa || (DmaVa & 4095) || DmaVa > NV_VA_LIMIT - sizeof(*Dma) ||
        !SurfaceVa || (SurfaceVa & 3) || SurfaceVa > NV_VA_LIMIT - SurfaceBytes ||
        (SurfaceVa < DmaVa + sizeof(*Dma) && DmaVa < SurfaceVa + SurfaceBytes) ||
        !Width || !Height || (Pitch & 3) || Width > Pitch / 4 ||
        (ULONGLONG)Pitch * Height > SurfaceBytes)
        return NvInvalid;
    if (NvLoad(Userd + NV_GET) || NvLoad(Userd + NV_PUT))
        return NvBusy;
    for (Index = 0; Index < NV_SLOTS; ++Index)
        if (Dma->Fence[Index][0])
            return NvInvalid;
    Q->Chip = Chip;
    Q->Userd = Userd;
    Q->DmaVa = DmaVa;
    Q->SurfaceVa = SurfaceVa;
    Q->SurfaceBytes = SurfaceBytes;
    Q->Pitch = Pitch;
    Q->Width = Width;
    Q->Height = Height;
    Q->Put = Q->Sequence = Q->Fault = 0;
    Q->Busy = 0;
    Q->Dma = Dma;
    return NvOk;
}

static NV_RESULT
NvKick(NV_QUEUE *Q, const FB_UPLOAD *U, ULONG InputBytes)
{
    ULONG Index = Q->Put, Next = (Index + 1) & (NV_SLOTS - 1);
    volatile NV_DMA *Dma = Q->Dma;
    volatile ULONG *Push = Dma->Push[Index];
    ULONGLONG PushVa, FenceVa, Dst;
    ULONG Get, Count, N = 0, I, Sequence;
    if (Q->Fault)
        return NvFault;
    if (!U || InputBytes < FIELD_OFFSET(FB_UPLOAD, Pixels))
        return NvInvalid;
    Count = U->Count;
    if (!Count || Count > FB_MAX_PIXELS ||
        InputBytes != FIELD_OFFSET(FB_UPLOAD, Pixels) + Count * sizeof(ULONG) ||
        U->Y >= Q->Height || U->X >= Q->Width || Count > Q->Width - U->X)
        return NvInvalid;

    Get = NvLoad(Q->Userd + NV_GET);
    if (Get >= NV_SLOTS || NvLoad(Q->Userd + NV_PUT) != Index)
    {
        Q->Fault = 1;
        return NvFault;
    }
    if (Next == Get)
        return NvBusy;

    Dst = Q->SurfaceVa + (ULONGLONG)U->Y * Q->Pitch + U->X * 4;
    PushVa = Q->DmaVa + FIELD_OFFSET(NV_DMA, Push) + Index * sizeof(Dma->Push[0]);
    FenceVa = Q->DmaVa + FIELD_OFFSET(NV_DMA, Fence) + Index * sizeof(Dma->Fence[0]);
    Sequence = ++Q->Sequence;
    if (!Sequence)
        Sequence = ++Q->Sequence;
    Dma->Fence[Index][0] = 0;

    /* Only the inline data section can contain caller-supplied words. */
    Push[N++] = NV_INC(Q->Chip == NV_GF114 ? 0x238 : 0x188, 2);
    Push[N++] = (ULONG)(Dst >> 32);
    Push[N++] = (ULONG)Dst;
    Push[N++] = NV_INC(Q->Chip == NV_GF114 ? 0x31c : 0x180, 2);
    Push[N++] = Count * 4;
    Push[N++] = 1;
    if (Q->Chip == NV_GF114)
    {
        Push[N++] = NV_INC(0x300, 1);
        Push[N++] = 0x100111;
        Push[N++] = 0x60004000u | (Count << 16) | (0x304 >> 2);
    }
    else
    {
        Push[N++] = 0xa0004000u | ((Count + 1) << 16) | (0x1b0 >> 2);
        Push[N++] = 0x1001;
    }
    for (I = 0; I < Count; ++I)
        Push[N++] = U->Pixels[I];

    /* NV906F semaphore release, wait-for-idle enabled, 16-byte result.
     * GET alone only signals packet fetch. Wait for execution as well. */
    Push[N++] = 0x20040004;
    Push[N++] = (ULONG)(FenceVa >> 32);
    Push[N++] = (ULONG)FenceVa;
    Push[N++] = Sequence;
    Push[N++] = 2;

    Dma->Gp[Index][0] = (ULONG)PushVa;
    Dma->Gp[Index][1] = (ULONG)(PushVa >> 32) | (N << 10);
    NvBarrier();
    (void)Dma->Gp[Index][1];
    Q->Put = Next;
    NvStore(Q->Userd + NV_PUT, Next);

    /* A timed-out job may still be writing. Quarantine the channel and
     * retain its mappings until the owner resets it. Never replay the job. */
    for (I = 0; I < 2000; ++I)
    {
        if (Dma->Fence[Index][0] == Sequence)
        {
            NvBarrier();
            return NvOk;
        }
        NvDelay();
    }
    Q->Fault = 1;
    return NvFault;
}

NV_RESULT
NvUploadSync(NV_QUEUE *Q, const FB_UPLOAD *U, ULONG InputBytes)
{
    NV_RESULT Result;
    if (!Q || !Q->Dma)
        return NvOffline;
    if (InterlockedCompareExchange(&Q->Busy, 1, 0))
        return NvBusy;
    Result = NvKick(Q, U, InputBytes);
    InterlockedExchange(&Q->Busy, 0);
    return Result;
}
