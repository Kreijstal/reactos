/* SPDX-License-Identifier: MIT
 * Read-only X550DP diagnostic. Shared by the miniport, framebuf and
 * wglgears. No pointers, firmware, packet submission or arbitrary MMIO.
 */
#pragma once
#define ARUBA_QUERY_TEST 0x41525542 /* ExtEscape 'ARUB' */
#define ARUBA_QUERY_UPLOADS 0x41525543 /* Successful display uploads, ULONG */
#define IOCTL_ARUBA_QUERY_TEST CTL_CODE(FILE_DEVICE_VIDEO, 0x984, METHOD_BUFFERED, FILE_ANY_ACCESS)

enum ARUBA_TEST_STAGE
{
    ArubaNoDma,
    ArubaDisabled,     /* Parameters\GfxProbe is 0 */
    ArubaNoMicrocode,  /* ARUBA_pfp.bin/ARUBA_me.bin missing or the wrong size */
    ArubaNoReservation,
    ArubaPreflight,
    ArubaHalt,
    ArubaFirmware,
    ArubaRings,
    ArubaInitialize,
    ArubaIndirect,
    ArubaDraw,
    ArubaReadback,
    ArubaCleanup,
    ArubaPassed
};

/* What one 64 x 64 render target holds after the draw. Coordinates are
 * pixels; for the 1D-tiled target they use the displayable 32 bpp micro
 * tile order (x0 x1 y0 x2 y1 y2), confirmed on boot 36. TileErrors does
 * not depend on it. */
typedef struct
{
    ULONG Pixels, Errors;  /* exact ink; pixels unlike the expected triangle */
    ULONG TileErrors;      /* per 8 x 8 tile: ink count off the expected range, plus Other */
    ULONG Other;           /* neither background nor ink */
    ULONG Box;             /* ink bounds x0 | y0 << 8 | x1 << 16 | y1 << 24, ~0 if none */
    ULONG Phase[4];        /* ink by (x & 4 ? 1 : 0) | (y & 4 ? 2 : 0) */
    ULONG Where[4], What[4]; /* first mismatches in row order: x | y << 8, value */
    ULONG Value[3], Count[3]; /* most frequent values that are neither */
    ULONG Ink[64][2], Odd[64][2]; /* per row, bit x: ink; neither */
} ARUBA_SURFACE_REPORT;

/* Read after the draw, before cleanup restores anything. */
#define ARUBA_CONFIG_REGISTERS {0x98f4, 0x9b7c, 0x98fc, 0x98f8, 0x8950, 0x8954, \
                                0x2f48, 0x2f4c, 0x2004, 0x2760, 0x8010, 0x8014}
#define ARUBA_CONFIG_NAMES {"CC_RB_BACKEND_DISABLE", "GC_USER_RB_BACKEND_DISABLE", "GB_BACKEND_MAP", \
                            "GB_ADDR_CONFIG", "CC_GC_SHADER_PIPE_CONFIG", "GC_USER_SHADER_PIPE_CONFIG", \
                            "HDP_ADDR_CONFIG", "HDP_MISC_CNTL", "MC_SHARED_CHMAP", "MC_ARB_RAMCFG", \
                            "GRBM_STATUS", "GRBM_STATUS_SE0"}
#define ARUBA_CONFIG_COUNT 12

typedef struct
{
    ULONG Stage, Grbm, Me, Rlc, Occupied, Rptr, Wptr, Fence, Pixels, Errors;
    ULONG IbFence, RingScratch, IbScratch; /* GFX ring and IB self-test */
    ULONG ConflictRegister, ConflictValue;
    char DmaFailure[64];
    /* Draw diagnostics. Pixels and Errors above repeat Tiled's; both
     * targets must be right for PASS. */
    ULONG Guard;          /* guard dwords around either target that changed */
    ULONG Texture;        /* texture dwords that are no longer ink */
    ULONG Early, Late;    /* tiled ink before the HDP flush, and 1 ms after the report */
    ULONG Raw[8];         /* linear (0,0) (8,8) (12,8) (8,12) (16,16) (20,20); tiled dword 0, 576 */
    ULONG Config[ARUBA_CONFIG_COUNT];
    ARUBA_SURFACE_REPORT Linear, Tiled; /* ARRAY_LINEAR_ALIGNED + NON_DISP, ARRAY_1D_TILED_THIN1 */
} ARUBA_TEST_RESULT;
