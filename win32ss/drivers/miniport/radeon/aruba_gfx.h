/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "aruba_test.h"

/* All addresses are in one page-aligned, non-user-mappable VRAM reservation.
 * No indirect command buffers, general GPU VAs or user-supplied shaders. */
#define ARUBA_CP_DWORDS 4096u
#define ARUBA_SIDE 64u
#define ARUBA_PIXELS (ARUBA_SIDE * ARUBA_SIDE)
typedef struct
{
    ULONG Ring[3][ARUBA_CP_DWORDS];
    ULONG Writeback[1024]; /* CP0/1/2 rptr, scratch and EOP have separate cache lines */
    ULONG Vs[64], Ps[64], Vertices[896];
    ULONG Texture[ARUBA_PIXELS];
    ULONG Before[1024], Color[ARUBA_PIXELS], After[1024];
} ARUBA_GFX_MEMORY;

typedef struct
{
    volatile ARUBA_GFX_MEMORY *Memory;
    ULONG Offset;
    ARUBA_TEST_RESULT Result;
} ARUBA_GFX;

int RadeonArubaGraphicsTest(ARUBA_GFX *G, ARUBA_DMA *A);
