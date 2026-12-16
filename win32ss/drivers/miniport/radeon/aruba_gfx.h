/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "aruba_test.h"
#include "aruba_cp.h"

/* All addresses are in one page-aligned, non-user-mappable VRAM reservation.
 * One fixed indirect buffer, no general GPU VAs or user-supplied shaders. */
#define ARUBA_CP_DWORDS 4096u
#define ARUBA_SIDE 64u
#define ARUBA_PIXELS (ARUBA_SIDE * ARUBA_SIDE)
typedef struct
{
    ULONG Ring[3][ARUBA_CP_DWORDS];
    ULONG Writeback[1024]; /* CP0/1/2 rptr, scratch and EOP have separate cache lines */
    ULONG Vs[64], Ps[64], Vertices[640];
    ULONG Ib[256]; /* the self-test IB; the CP fetches it like the ring */
    ULONG Texture[ARUBA_PIXELS];
    ULONG Before[1024], Color[ARUBA_PIXELS], After[1024];
    /* The same triangle again, 1D tiled as Linux evergreen_blit_kms did */
    ULONG Tiled[ARUBA_PIXELS], Beyond[1024];
} ARUBA_GFX_MEMORY;

/* CP microcode is not built in. The miniport reads the linux-firmware images
 * at FindAdapter. Linux ni.c requires CAYMAN_PFP_UCODE_SIZE and
 * CAYMAN_PM4_UCODE_SIZE dwords for ARUBA: 8,704 bytes each. */
#define ARUBA_UCODE_DWORDS 2176u
#ifdef RADEON_HOST_TEST
typedef const char *ARUBA_FIRMWARE_DIRECTORY;
#define ARUBA_FIRMWARE_FORMAT "%s"
#else
typedef PCUNICODE_STRING ARUBA_FIRMWARE_DIRECTORY;
#define ARUBA_FIRMWARE_FORMAT "%wZ"
#endif

typedef struct
{
    volatile ARUBA_GFX_MEMORY *Memory;
    ULONG Offset;
    int Enabled, Microcode;
    int Keep;    /* leave CP0 running after a PASS, for the KMS subset */
    ULONG Pfp[ARUBA_UCODE_DWORDS], Me[ARUBA_UCODE_DWORDS];
    ARUBA_TEST_RESULT Result;
    /* With Keep, a PASS hands ring 0 over here: Running, the ring and the
     * fence dword set, no IB slots. The caller adds its IB pool. */
    ARUBA_CP Cp;
} ARUBA_GFX;

/* Reads one firmware image into Buffer. Returns 1 with *Size set to the
 * file size (only Capacity bytes are read), 0 if the file or directory does
 * not exist and -1 on any other error. */
int RadeonArubaReadFile(ARUBA_FIRMWARE_DIRECTORY Directory, const char *Name,
                        void *Buffer, ULONG Capacity, ULONG *Size);
/* Applies Parameters\GfxProbe and loads the microcode. Nonzero if the probe
 * may run; the caller then reserves its private VRAM. */
int RadeonArubaGraphicsPrepare(ARUBA_GFX *G, ULONG Probe, ARUBA_FIRMWARE_DIRECTORY Directory);
/* Runs the probe once. Nonzero if the triangle passed. Without Keep the CP
 * is left halted as found; with Keep a PASS leaves it running in G->Cp. */
int RadeonArubaGraphicsTest(ARUBA_GFX *G, ARUBA_DMA *A);
