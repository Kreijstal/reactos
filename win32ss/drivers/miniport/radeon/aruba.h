/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "dma.h"

#define ARUBA_DMA_BYTES ((sizeof(RADEON_DMA_MEMORY) + 4095u) & ~4095u)

typedef struct
{
    RADEON_DMA_QUEUE Queue;
    volatile ULONG *Regs;
    volatile RADEON_DMA_MEMORY *Memory;
    ULONGLONG VramBase;
    ULONG Offset, Location, MemSize;
    ULONGLONG Usable; /* VRAM below the ATOM firmware reservation */
    ULONG SavedControl, SavedBase, SavedPointer, SavedIb, SavedDma;
    ULONG SavedIncomplete, SavedWait;
    int Owned, Blocked, Uncertain;
    int Gart;            /* VM context 0 is the miniport's GART (radeon_drm.c) */
    const char *Failure; /* Static text for the last rejected DMA0 activation. */
} ARUBA_DMA;

/* The miniport serializes all access and permanently excludes the private
 * pages from the framebuffer. Offset is valid only on successful planning. */
int RadeonArubaBoard(ULONG Family, ULONG Vendor, ULONG Device, ULONG SubVendor, ULONG SubDevice);
int RadeonArubaPlan(ARUBA_DMA *A, volatile ULONG *Regs, ULONG RegBytes,
                    ULONG Aperture, ULONG Mapped, ULONG Required,
                    const unsigned char *Bios, ULONG Length, ULONG Master, ULONG Index);
int RadeonArubaStart(ARUBA_DMA *A, ULONG Width, ULONG Height, ULONG Pitch, ULONG Bytes);
int RadeonArubaReady(ARUBA_DMA *A);
int RadeonArubaStop(ARUBA_DMA *A);
