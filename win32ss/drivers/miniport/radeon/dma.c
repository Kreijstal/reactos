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
    Q->Put = Q->Sequence = Q->Fault = Q->CanCopy = 0;
    Q->Memory = Memory;
    return 1;
}

static void
RadeonEmit(RADEON_DMA_QUEUE *Q, ULONG Word)
{
    Q->Memory->Ring[Q->Put] = Word;
    Q->Put = (Q->Put + 1) & RING_MASK;
}

/* Words needed after a payload: FENCE plus NOPs up to an eight-word boundary. */
#define TAIL_WORDS (4 + 7)
/* Poll budgets in microseconds: one inline row, and a ring full of copies. */
#define WRITE_BUDGET 2000
#define BLIT_BUDGET 200000

/* Validate the hardware pointers. Return the free words, or ~0 on a fault. */
static ULONG
RadeonDmaFree(RADEON_DMA_QUEUE *Q)
{
    ULONG Get = DmaRead(Q->Rptr);
    if ((Get & 3) || Get >= sizeof(Q->Memory->Ring) || DmaRead(Q->Wptr) != Q->Put * 4)
    {
        Q->Fault = 1;
        return ~0u;
    }
    return ((Get / 4) - Q->Put - 1) & RING_MASK;
}

/* Close the queued packets with a fence, publish them and wait until the
 * engine has consumed the ring and written the fence. */
static int
RadeonDmaPublish(RADEON_DMA_QUEUE *Q, ULONG Budget)
{
    ULONG I;

    if (!++Q->Sequence)
        ++Q->Sequence;
    Q->Memory->Fence = 0;
    RadeonEmit(Q, 0x60000000u);
    RadeonEmit(Q, (ULONG)Q->FenceAddress);
    RadeonEmit(Q, (ULONG)(Q->FenceAddress >> 32));
    RadeonEmit(Q, Q->Sequence);
    while (Q->Put & 7)
        RadeonEmit(Q, 0xf0000000u);
    DmaBarrier();
    (void)Q->Memory->Ring[(Q->Put - 1) & RING_MASK];
    /* A ring in local VRAM needs the host data path flushed before WPTR.
     * See radeon_ring_commit and r600_mmio_hdp_flush. The same flush
     * publishes CPU drawing that a following COPY reads. */
    if (Q->HdpFlush)
        DmaWrite(Q->HdpFlush, 1);
    DmaWrite(Q->Wptr, Q->Put * 4);
    for (I = 0; I < Budget; ++I)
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

static void
RadeonEmitWrite(RADEON_DMA_QUEUE *Q, ULONGLONG Dest, const ULONG *Pixels, ULONG Fill, ULONG Count)
{
    ULONG I;
    RadeonEmit(Q, 0x20000000u | Count);
    RadeonEmit(Q, (ULONG)Dest);
    RadeonEmit(Q, (ULONG)(Dest >> 32));
    for (I = 0; I < Count; ++I)
        RadeonEmit(Q, Pixels ? Pixels[I] : Fill);
}

/* Cayman linear copy, dword aligned and counted (ni_dma.c,
 * cayman_dma_vm_copy_pages). Both ranges must not overlap. */
static void
RadeonEmitCopy(RADEON_DMA_QUEUE *Q, ULONGLONG Dest, ULONGLONG Src, ULONG Dwords)
{
    RadeonEmit(Q, 0x30000000u | Dwords);
    RadeonEmit(Q, (ULONG)Dest);
    RadeonEmit(Q, (ULONG)Src);
    RadeonEmit(Q, (ULONG)(Dest >> 32) & 0xff);
    RadeonEmit(Q, (ULONG)(Src >> 32) & 0xff);
}

static int
RadeonDmaWrite(RADEON_DMA_QUEUE *Q, ULONGLONG Dest, const ULONG *Pixels, ULONG Count)
{
    ULONG Free = RadeonDmaFree(Q);

    /* Hardware pointers count bytes. Leave one word unused to distinguish
     * an empty ring from a full ring. Publish on an eight-word boundary. */
    if (Free == ~0u || ((Count + 7 + 7) & ~7u) > Free)
        return 0;
    RadeonEmitWrite(Q, Dest, Pixels, 0, Count);
    return RadeonDmaPublish(Q, WRITE_BUDGET);
}

/* Publish the batch first if Words more would not fit. Each batch starts
 * on a drained ring, so the whole ring less one word is available. */
static int
RadeonDmaRoom(RADEON_DMA_QUEUE *Q, ULONG Words, ULONG *Pending)
{
    if (*Pending + Words + TAIL_WORDS <= RING_MASK)
    {
        *Pending += Words;
        return 1;
    }
    if (!RadeonDmaPublish(Q, BLIT_BUDGET))
        return 0;
    *Pending = Words;
    return 1;
}

/* Prove the COPY encoding and in-order execution on private memory: each
 * COPY reads what the packet before it wrote. Overlapping blits depend on
 * this. Only a hang fails the probe; wrong data just leaves blits off. */
static int
RadeonDmaProbeCopy(RADEON_DMA_QUEUE *Q)
{
    const ULONG Pattern = 0xc0b1e5ed;
    ULONGLONG Scratch = Q->FenceAddress + FIELD_OFFSET(RADEON_DMA_MEMORY, Scratch) -
                        FIELD_OFFSET(RADEON_DMA_MEMORY, Fence);
    ULONG Free;

    Q->CanCopy = 0;
    if (Q->Family != CHIP_ARUBA)
        return 1;
    Q->Memory->Scratch[0] = Q->Memory->Scratch[1] = Q->Memory->Scratch[2] = ~Pattern;
    DmaBarrier();
    Free = RadeonDmaFree(Q);
    if (Free == ~0u)
        return 0;
    if (4 + 5 + 5 + TAIL_WORDS > Free)
        return 1;
    RadeonEmitWrite(Q, Scratch, &Pattern, 0, 1);
    RadeonEmitCopy(Q, Scratch + 4, Scratch, 1);
    RadeonEmitCopy(Q, Scratch + 8, Scratch + 4, 1);
    if (!RadeonDmaPublish(Q, WRITE_BUDGET))
        return 0;
    Q->CanCopy = Q->Memory->Scratch[0] == Pattern && Q->Memory->Scratch[1] == Pattern &&
                 Q->Memory->Scratch[2] == Pattern;
    return 1;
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
    return RadeonDmaProbeCopy(Q);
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

static int
RadeonBlitRect(RADEON_DMA_QUEUE *Q, const FB_BLIT *B, const FB_RECT *R)
{
    ULONG W;
    LONG Step;

    if (R->left < 0 || R->top < 0 || R->right <= R->left || R->bottom <= R->top ||
        (ULONG)R->right > Q->Width || (ULONG)R->bottom > Q->Height)
        return 0;
    W = R->right - R->left;
    if (B->Op == FB_BLIT_FILL)
        return 1;
    /* Dx and Dy are bounded by the caller, so these sums cannot wrap. */
    if (R->left + B->Dx < 0 || R->top + B->Dy < 0 ||
        (ULONG)(R->right + B->Dx) > Q->Width || (ULONG)(R->bottom + B->Dy) > Q->Height)
        return 0;
    Step = B->Dx < 0 ? -B->Dx : B->Dx;
    if (!B->Dy && (ULONG)Step < W && (ULONG)Step < FB_MIN_SHIFT)
        return 0;
    return 1;
}

static int
RadeonBlitEmit(RADEON_DMA_QUEUE *Q, const FB_BLIT *B, const FB_RECT *R, ULONG *Pending)
{
    ULONG W = R->right - R->left, H = R->bottom - R->top, Y, X, N, Chunk;
    ULONGLONG First = Q->Surface + (ULONGLONG)R->top * Q->Pitch + (ULONG)R->left * 4;

    if (B->Op == FB_BLIT_FILL)
    {
        /* Write the first row from the ring, then replicate it. */
        for (X = 0; X < W; X += N)
        {
            N = W - X < FB_MAX_PIXELS ? W - X : FB_MAX_PIXELS;
            if (!RadeonDmaRoom(Q, 3 + N, Pending))
                return 0;
            RadeonEmitWrite(Q, First + X * 4, NULL, B->Color, N);
        }
        for (Y = 1; Y < H; ++Y)
        {
            if (!RadeonDmaRoom(Q, 5, Pending))
                return 0;
            RadeonEmitCopy(Q, First + (ULONGLONG)Y * Q->Pitch, First, W);
        }
        return 1;
    }

    /* Copy rows away from the overlap: bottom-up when the source lies
     * above, and within one row in chunks no wider than the shift. */
    Chunk = W;
    if (!B->Dy && (ULONG)(B->Dx < 0 ? -B->Dx : B->Dx) < W)
        Chunk = (ULONG)(B->Dx < 0 ? -B->Dx : B->Dx);
    for (Y = 0; Y < H; ++Y)
    {
        ULONG Line = B->Dy < 0 ? H - 1 - Y : Y;
        ULONGLONG Dest = First + (ULONGLONG)Line * Q->Pitch;
        LONGLONG Shift = (LONGLONG)B->Dy * Q->Pitch + (LONGLONG)B->Dx * 4;
        for (X = 0; X < W; X += N)
        {
            ULONG Left;
            N = W - X < Chunk ? W - X : Chunk;
            Left = B->Dx < 0 ? W - X - N : X;
            if (!RadeonDmaRoom(Q, 5, Pending))
                return 0;
            RadeonEmitCopy(Q, Dest + Left * 4, (ULONGLONG)((LONGLONG)(Dest + Left * 4) + Shift), N);
        }
    }
    return 1;
}

/* Run a batch of screen copies or solid fills and wait for completion.
 * Nothing is queued unless every rectangle is valid. */
int
RadeonDmaBlit(RADEON_DMA_QUEUE *Q, const FB_BLIT *B, ULONG Size)
{
    ULONG I, Pending = 0;

    if (!Q || !Q->Memory || Q->Fault || !Q->CanCopy || !B ||
        Size < FIELD_OFFSET(FB_BLIT, Rects) || !B->Count || B->Count > FB_MAX_RECTS ||
        Size != FIELD_OFFSET(FB_BLIT, Rects) + B->Count * sizeof(FB_RECT))
        return 0;
    if (B->Op == FB_BLIT_COPY)
    {
        if ((!B->Dx && !B->Dy) || B->Dx <= -(LONG)Q->Width || B->Dx >= (LONG)Q->Width ||
            B->Dy <= -(LONG)Q->Height || B->Dy >= (LONG)Q->Height)
            return 0;
    }
    else if (B->Op != FB_BLIT_FILL)
        return 0;
    for (I = 0; I < B->Count; ++I)
        if (!RadeonBlitRect(Q, B, &B->Rects[I]))
            return 0;
    /* Start on a drained ring; RadeonDmaRoom relies on it. */
    if (RadeonDmaFree(Q) != RING_MASK)
        return 0;
    for (I = 0; I < B->Count; ++I)
        if (!RadeonBlitEmit(Q, B, &B->Rects[I], &Pending))
            return 0;
    return RadeonDmaPublish(Q, BLIT_BUDGET);
}

/* Copy screen rectangles from a linear 32-bit buffer outside the screen,
 * whose pixel (0, 0) is at GPU address Source and lands on screen pixel
 * (X, Y), and wait for the copy. Nothing is queued unless every rectangle
 * lies inside the screen and its source outside it. */
int
RadeonDmaPresent(RADEON_DMA_QUEUE *Q, ULONGLONG Source, ULONG Pitch, LONG X, LONG Y,
                 const FB_RECT *Rects, ULONG Count)
{
    ULONGLONG ScreenEnd;
    ULONG I, Row, Pending = 0;

    if (!Q || !Q->Memory || Q->Fault || !Q->CanCopy || !Rects || !Count ||
        Count > FB_MAX_RECTS || (Source & 3) || !Pitch || (Pitch & 3) || Source >= GPU_LIMIT)
        return 0;
    ScreenEnd = Q->Surface + (ULONGLONG)Q->Pitch * Q->Height;
    for (I = 0; I < Count; ++I)
    {
        const FB_RECT *R = &Rects[I];
        ULONGLONG First, Last;
        if (R->left < 0 || R->top < 0 || R->right <= R->left || R->bottom <= R->top ||
            (ULONG)R->right > Q->Width || (ULONG)R->bottom > Q->Height ||
            R->left < X || R->top < Y)
            return 0;
        /* The source span of the rectangle, first byte to last. */
        First = Source + (ULONGLONG)(R->top - Y) * Pitch + (ULONGLONG)(R->left - X) * 4;
        Last = Source + (ULONGLONG)(R->bottom - 1 - Y) * Pitch + (ULONGLONG)(R->right - X) * 4;
        if (Last > GPU_LIMIT || Last <= First || (First < ScreenEnd && Q->Surface < Last))
            return 0;
    }
    /* Start on a drained ring; RadeonDmaRoom relies on it. */
    if (RadeonDmaFree(Q) != RING_MASK)
        return 0;
    for (I = 0; I < Count; ++I)
    {
        const FB_RECT *R = &Rects[I];
        ULONG W = R->right - R->left;
        for (Row = R->top; Row < (ULONG)R->bottom; ++Row)
        {
            if (!RadeonDmaRoom(Q, 5, &Pending))
                return 0;
            RadeonEmitCopy(Q, Q->Surface + (ULONGLONG)Row * Q->Pitch + (ULONG)R->left * 4,
                           Source + (ULONGLONG)(Row - Y) * Pitch + (ULONGLONG)(R->left - X) * 4, W);
        }
    }
    return RadeonDmaPublish(Q, BLIT_BUDGET);
}
