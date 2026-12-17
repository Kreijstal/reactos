/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "radeon_family.h"
#include "../../displays/framebuf/upload.h"

/* NI/SI linear DMA, VMID 0. Ring and fence are separate from visible VRAM. */
#define RADEON_RING_LOG2 12u
#define RADEON_RING_WORDS (1u << RADEON_RING_LOG2)
typedef struct
{
    ULONG Ring[RADEON_RING_WORDS];
    ULONG Fence;
    ULONG Probe;
    ULONG Scratch[3]; /* COPY self-test: WRITE 0, COPY 0 -> 1, COPY 1 -> 2. */
} RADEON_DMA_MEMORY;

typedef struct
{
    volatile RADEON_DMA_MEMORY *Memory;
    volatile ULONG *Rptr, *Wptr, *HdpFlush;
    ULONGLONG Surface, FenceAddress;
    ULONG Family, Width, Height, Pitch, Put, Sequence, Fault;
    ULONG CanCopy; /* Set by RadeonDmaProbe once dependent COPYs read back. */
} RADEON_DMA_QUEUE;

/* The caller owns the engine, pins coherent memory, initializes the DMA
 * ring at RingAddress and serializes submission against display changes. */
int RadeonDmaBind(RADEON_DMA_QUEUE *Q, ULONG Family, volatile RADEON_DMA_MEMORY *Memory,
                  ULONGLONG RingAddress, volatile ULONG *Rptr, volatile ULONG *Wptr,
                  ULONGLONG Surface, ULONG Width, ULONG Height, ULONG Pitch, ULONG Bytes);
int RadeonDmaProbe(RADEON_DMA_QUEUE *Q);
int RadeonDmaUpload(RADEON_DMA_QUEUE *Q, const FB_UPLOAD *U, ULONG Size);
int RadeonDmaBlit(RADEON_DMA_QUEUE *Q, const FB_BLIT *B, ULONG Size);
int RadeonDmaPresent(RADEON_DMA_QUEUE *Q, ULONGLONG Source, ULONG Pitch, LONG X, LONG Y,
                     const FB_RECT *Rects, ULONG Count);
