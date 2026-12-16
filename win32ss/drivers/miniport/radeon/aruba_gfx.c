/* SPDX-License-Identifier: GPL-2.0-or-later
 * One-shot, private Cayman graphics ring for the ASUS X550DP (Aruba 990D).
 * Register sequencing based on Linux radeon ni.c and nid.h. The draw uses
 * the state and shader programs from Linux v3.7 evergreen_blit_kms.c and
 * cayman_blit_shaders.c. See aruba_state.h for AMD's license.
 */
/*
 * Copyright 2010 Advanced Micro Devices, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * Authors: Alex Deucher
 */
#ifndef RADEON_HOST_TEST
#include "radeon.h"
#define GfxRead(P) READ_REGISTER_ULONG((PULONG)(P))
#define GfxWrite(P,V) WRITE_REGISTER_ULONG((PULONG)(P), (V))
#define GfxBarrier() KeMemoryBarrier()
#define GfxDelay(Us) VideoPortStallExecution(Us)
#define GfxLog DbgPrint
#endif
#include "aruba_gfx.h"
#include "aruba_state.h"

#define GFX_COUNT(a) (sizeof(a) / sizeof((a)[0]))
C_ASSERT(sizeof(((ARUBA_GFX *)0)->Pfp) == 8704 && sizeof(((ARUBA_GFX *)0)->Me) == 8704);
C_ASSERT(GFX_COUNT(cayman_vs) <= 64 && GFX_COUNT(cayman_ps) <= 64);
C_ASSERT(sizeof(ARUBA_GFX_MEMORY) % 4096 == 0);
C_ASSERT(ARUBA_SIDE == 64 && ARUBA_CP_DWORDS == 4096);
#define GFX_RD(C, Offset) GfxRead((C)->Regs + (Offset) / 4)
#define GFX_WR(C, Offset, Value) GfxWrite((C)->Regs + (Offset) / 4, (Value))
#define GFX_VA(C, Field) ((C)->Base + FIELD_OFFSET(ARUBA_GFX_MEMORY, Field))
#define GFX_PAGE(C, Field) ((ULONG)(GFX_VA(C, Field) >> 8))
#define PM4(Op, Count) (0xc0000000u | (((Count) - 1u) << 16) | ((Op) << 8))
#define GFX_BG 0x5a193c72u
#define GFX_INK 0xff00ff00u
#define GFX_GUARD 0xc3ac57e1u
#define GFX_EOP 0x41525542u
#define GFX_FENCE 256
/* Ring and IB self-test, as Linux r600_ring_test and r600_ib_test on the
 * first two CP scratch registers, fenced like cayman_fence_ring_emit. */
#define GFX_IB_FENCE 320
#define GFX_IB_EOP 0x41524942u
#define GFX_DRM_FENCE 384 /* the KMS subset's fence; GfxBuild zeroed it */
#define GFX_SCRATCH0 0x8500u      /* SCRATCH_REG0; SCRATCH_REG1 follows */
#define GFX_SCRATCH_IDLE 0xcafedeadu
#define GFX_SCRATCH_DONE 0xdeadbeefu
/* PACKET3_ENGINE_ME | FULL_CACHE_ENA | TC_ACTION_ENA | SH_ACTION_ENA */
#define GFX_IB_SYNC ((1u << 31) | (1u << 20) | (1u << 23) | (1u << 27))
#define GFX_HALT 0x14000000u /* CP_ME_HALT | CP_PFP_HALT */
#define GFX_RESET 0x4721u    /* CP, PA, SPI, SH, SX and VGT only */
/* GRBM_STATUS busy/pending bits. Exclude FIFO space, SRBM reads and CLEAN. */
#define GFX_ACTIVE 0xf77fc7d0u
#define GFX_RB_CNTL (11u | (9u << 8)) /* log2(ring bytes/8), log2(page bytes/8) */

typedef struct
{
    ULONG Base, Control, Read, Write, Address;
} GFX_RB;

/* RB base and pointers are not ownership while the CP is halted and idle:
 * the ASUS powers up with garbage there (RB0 base fedcbaef, boot 34), and
 * Linux cayman_cp_resume simply reprograms them. Preflight records them and
 * cleanup puts them back, so the probe leaves the CP as it found it. */
enum { RbBase, RbControl, RbRead, RbWrite, RbLow, RbHigh, RbFields };

typedef struct
{
    volatile ULONG *Regs;
    volatile ARUBA_GFX_MEMORY *Mem;
    ULONGLONG Base;
    ULONG Used, InitEnd, IbEnd, Checksum;
    const ULONG *Pfp, *Me;
    ARUBA_TEST_RESULT *Result;
    ULONG Found[3][RbFields];
} GFX_CONTEXT;

/* Even writing one base resets all three rings. Require all three vacant,
 * install disjoint buffers and never publish work to the compute rings. */
static const GFX_RB GfxRb[] = {
    {0xc100, 0xc104, 0x8700, 0xc114, 0xc10c},
    {0xc180, 0xc184, 0x86fc, 0xc190, 0xc188},
    {0xc194, 0xc198, 0x86f8, 0xc1a4, 0xc19c}
};

static void
GfxEmit(GFX_CONTEXT *C, ULONG Word)
{
    /* A full ring aliases empty. Never wrap during the probe. */
    if (C->Used < ARUBA_CP_DWORDS)
    {
        C->Checksum = (C->Checksum ^ Word) * 16777619u;
        C->Mem->Ring[0][C->Used++] = Word;
    }
}

static void
GfxPad(GFX_CONTEXT *C)
{
    while (C->Used & 15)
        GfxEmit(C, 0x80000000u); /* PACKET2 */
}

static void
GfxSync(GFX_CONTEXT *C, ULONG Actions, ULONG Bytes, ULONG Page)
{
    /* A direct ring submission must set CP_COHER_CNTL2 itself. */
    GfxEmit(C, PM4(0x68, 2));
    GfxEmit(C, (0x85e8 - 0x8000) / 4);
    GfxEmit(C, 0);
    GfxEmit(C, PM4(0x43, 4));
    GfxEmit(C, Actions);
    GfxEmit(C, (Bytes + 255) / 256);
    GfxEmit(C, Page);
    GfxEmit(C, 10);
}

/* CB0: single-sample RGBA8, 64 x 64 pixels with 256 byte pitch, no
 * mipmaps or CMASK. ARRAY_1D_TILED_THIN1 (2) with CB_COLOR0_ATTRIB 0 as in
 * Linux evergreen_blit_kms.c set_render_target, or ARRAY_LINEAR_ALIGNED (1).
 *
 * A linear aligned CB needs CB_COLOR0_ATTRIB.NON_DISP_TILING_ORDER on
 * Aruba, as Mesa r600 sets it for every linear aligned color surface
 * (evergreen_init_color_surface and the buffer surface path). Without it
 * (X550DP boot 36), in every row of each 32-byte group the CB wrote bytes
 * 0-7 in place, bytes 8-15 to 24-31 and nothing visible for 16-31, while
 * the 1D-tiled draw in the same submission was perfect. With it (boot 37)
 * the linear target matched the triangle pixel for pixel. */
#define GFX_NON_DISP_TILING_ORDER (1u << 4)
static void
GfxTarget(GFX_CONTEXT *C, ULONG Page, ULONG ArrayMode, ULONG Attrib)
{
    ULONG i;
    GfxEmit(C, PM4(0x69, 16));
    GfxEmit(C, (0x28c60 - 0x28000) / 4);
    GfxEmit(C, Page);
    GfxEmit(C, 7);
    GfxEmit(C, 63);
    GfxEmit(C, 0);
    GfxEmit(C, (1 << 24) | (ArrayMode << 8) | (0x1a << 2));
    GfxEmit(C, Attrib);
    GfxEmit(C, 63 | (63 << 16));
    for (i = 0; i < 8; ++i)
        GfxEmit(C, 0);
}

static void
GfxScissor(GFX_CONTEXT *C, ULONG Register, ULONG Flags)
{
    GfxEmit(C, PM4(0x69, 3));
    GfxEmit(C, (Register - 0x28000) / 4);
    GfxEmit(C, Flags);
    GfxEmit(C, ARUBA_SIDE | (ARUBA_SIDE << 16));
}

/* r600_ib_test: the IB writes SCRATCH_REG1 with SET_CONFIG_REG. */
static const ULONG GfxIb[] = {
    PM4(0x68, 2), (GFX_SCRATCH0 + 4 - 0x8000) / 4, GFX_SCRATCH_DONE
};

static int
GfxIbIntact(GFX_CONTEXT *C)
{
    ULONG i;
    for (i = 0; i < GFX_COUNT(GfxIb); ++i)
        if (C->Mem->Ib[i] != GfxIb[i])
            return 0;
    return 1;
}

/* The ring half of the self-test: write SCRATCH_REG0 straight from the
 * ring (r600_ring_test), run the IB as cayman_ring_ib_execute does, then
 * fence it like cayman_fence_ring_emit, without an interrupt. */
static void
GfxIndirectStage(GFX_CONTEXT *C)
{
    ULONGLONG Ib = GFX_VA(C, Ib);
    ULONGLONG Fence = GFX_VA(C, Writeback) + 4 * GFX_IB_FENCE;
    ULONG i;
    GfxEmit(C, PM4(0x68, 2));
    GfxEmit(C, (GFX_SCRATCH0 - 0x8000) / 4);
    GfxEmit(C, GFX_SCRATCH_DONE);
    GfxEmit(C, PM4(0x18, 1)); /* MODE_CONTROL: DX10/11 */
    GfxEmit(C, 1);
    GfxEmit(C, PM4(0x32, 3)); /* INDIRECT_BUFFER, VMID 0, no byte swap */
    GfxEmit(C, (ULONG)Ib & ~3u);
    GfxEmit(C, (ULONG)(Ib >> 32) & 0xff);
    GfxEmit(C, GFX_COUNT(GfxIb));
    for (i = 0; i < 2; ++i)
    {
        GfxEmit(C, PM4(0x43, 4)); /* SURFACE_SYNC, whole address space */
        GfxEmit(C, GFX_IB_SYNC);
        GfxEmit(C, ~0u);
        GfxEmit(C, 0);
        GfxEmit(C, 10);
    }
    GfxEmit(C, PM4(0x47, 5));
    GfxEmit(C, 0x514); /* CACHE_FLUSH_AND_INV_EVENT_TS, index 5 */
    GfxEmit(C, (ULONG)Fence);
    GfxEmit(C, (ULONG)(Fence >> 32) | (1u << 29)); /* DATA_SEL 32-bit, INT_SEL none */
    GfxEmit(C, GFX_IB_EOP);
    GfxEmit(C, 0);
    GfxPad(C);
}

static int
GfxBuild(GFX_CONTEXT *C)
{
    static const ULONG Init[] = {
        PM4(0x44, 6), 1, 0, 7, 1u << 16, 0, 0 /* ME_INITIALIZE, 8 contexts */
    };
    static const ULONG Context[] = {
        PM4(0x4a, 1), 3u << 28,   /* end clear state */
        PM4(0x12, 1), 0,          /* CLEAR_STATE */
        PM4(0x6f, 3), 0, 0, 0,    /* vertex and instance bases */
        PM4(0x6f, 4), 0xbc4, ~0u, ~0u, ~0u,
        PM4(0x69, 3), 0x316, 14, 16,
        PM4(0x28, 2), 0x80000000u, 0x80000000u, /* CONTEXT_CONTROL */
        PM4(0x6e, 4), 0, 0x12, 0, 0,             /* point sampler */
        PM4(0x18, 1), 1                           /* DX10/11 mode */
    };
    static const ULONG Draw[] = {
        PM4(0x68, 2), (0x8958 - 0x8000) / 4, 4, /* VGT_PRIMITIVE_TYPE = TRILIST */
        PM4(0x2a, 1), 0, PM4(0x2f, 1), 1,       /* 16-bit indices, 1 instance */
        PM4(0x2d, 2), 3, 2                       /* DRAW_INDEX_AUTO */
    };
    /* Pretransformed (x,y) and unnormalized (s,t). The constant texture
     * makes the expected color independent of interpolation precision. */
    static const ULONG Vertices[] = {
        0x41000000, 0x41000000, 0x41000000, 0x41000000, /* 8,8 */
        0x41000000, 0x42600000, 0x41000000, 0x42600000, /* 8,56 */
        0x42600000, 0x41000000, 0x42600000, 0x41000000  /* 56,8 */
    };
    const ULONG Swizzle = (1 << 3) | (2 << 6) | (3 << 9);
    ULONGLONG Vb = GFX_VA(C, Vertices);
    ULONGLONG Fence = GFX_VA(C, Writeback) + 4 * GFX_FENCE;
    ULONG i;

    C->Used = 0;
    C->Checksum = 2166136261u;
    for (i = 0; i < GFX_COUNT(C->Mem->Writeback); ++i)
        C->Mem->Writeback[i] = 0;
    for (i = 0; i < GFX_COUNT(cayman_vs); ++i)
        C->Mem->Vs[i] = cayman_vs[i];
    for (i = 0; i < GFX_COUNT(cayman_ps); ++i)
        C->Mem->Ps[i] = cayman_ps[i];
    for (i = 0; i < GFX_COUNT(Vertices); ++i)
        C->Mem->Vertices[i] = Vertices[i];
    for (i = 0; i < GFX_COUNT(C->Mem->Ib); ++i)
        C->Mem->Ib[i] = i < GFX_COUNT(GfxIb) ? GfxIb[i] : 0x80000000u;
    for (i = 0; i < ARUBA_PIXELS; ++i)
    {
        C->Mem->Texture[i] = GFX_INK;
        C->Mem->Color[i] = C->Mem->Tiled[i] = GFX_BG;
    }
    for (i = 0; i < GFX_COUNT(C->Mem->Before); ++i)
        C->Mem->Before[i] = C->Mem->After[i] = C->Mem->Beyond[i] = GFX_GUARD;

    for (i = 0; i < GFX_COUNT(Init); ++i)
        GfxEmit(C, Init[i]);
    GfxPad(C);
    C->InitEnd = C->Used;
    GfxIndirectStage(C);
    C->IbEnd = C->Used;
    GfxEmit(C, PM4(0x4a, 1));
    GfxEmit(C, 2u << 28); /* begin clear state */
    for (i = 0; i < GFX_COUNT(cayman_default_state); ++i)
        GfxEmit(C, cayman_default_state[i]);
    for (i = 0; i < GFX_COUNT(Context); ++i)
        GfxEmit(C, Context[i]);

    GfxEmit(C, PM4(0x69, 4));
    GfxEmit(C, (0x2885c - 0x28000) / 4);
    GfxEmit(C, GFX_PAGE(C, Vs));
    GfxEmit(C, 2);
    GfxEmit(C, 0);
    GfxEmit(C, PM4(0x69, 5));
    GfxEmit(C, (0x28840 - 0x28000) / 4);
    GfxEmit(C, GFX_PAGE(C, Ps));
    GfxEmit(C, 1);
    GfxEmit(C, 0);
    GfxEmit(C, 2);
    GfxSync(C, 1u << 27, 512, GFX_PAGE(C, Vs)); /* SH */

    /* SQ texture 0 is single-sample, linear-aligned RGBA8, 64 x 64 pixels
     * with 256 byte pitch. No tiling or mipmaps. */
    GfxSync(C, 1u << 23, sizeof(C->Mem->Texture), GFX_PAGE(C, Texture));
    GfxEmit(C, PM4(0x6d, 9));
    GfxEmit(C, 0);
    GfxEmit(C, 1 | (7 << 6) | (63 << 18));
    GfxEmit(C, 63 | (1 << 28));
    GfxEmit(C, GFX_PAGE(C, Texture));
    GfxEmit(C, GFX_PAGE(C, Texture));
    GfxEmit(C, Swizzle << 16);
    GfxEmit(C, 0);
    GfxEmit(C, 0);
    GfxEmit(C, 0x8000001a);

    GfxTarget(C, GFX_PAGE(C, Color), 1, GFX_NON_DISP_TILING_ORDER);
    GfxScissor(C, 0x28030, 0);
    GfxScissor(C, 0x28240, 1u << 31);
    GfxScissor(C, 0x28204, 1u << 31);

    GfxEmit(C, PM4(0x6d, 9));
    GfxEmit(C, 0x580); /* VS buffer 0 */
    GfxEmit(C, (ULONG)Vb);
    GfxEmit(C, sizeof(Vertices) - 1);
    GfxEmit(C, (ULONG)(Vb >> 32) | (16 << 8));
    GfxEmit(C, Swizzle << 3);
    GfxEmit(C, 0);
    GfxEmit(C, 0);
    GfxEmit(C, 0);
    GfxEmit(C, 0xc0000000);
    GfxSync(C, (1u << 23) | (1u << 24), sizeof(Vertices), GFX_PAGE(C, Vertices));
    for (i = 0; i < GFX_COUNT(Draw); ++i)
        GfxEmit(C, Draw[i]);

    GfxSync(C, (1u << 25) | (1u << 6), sizeof(C->Mem->Color), GFX_PAGE(C, Color));
    /* Draw it again into a 1D-tiled target, the array mode Linux used for
     * every blit. This is the target the probe is judged by. */
    GfxTarget(C, GFX_PAGE(C, Tiled), 2, 0);
    for (i = 0; i < GFX_COUNT(Draw); ++i)
        GfxEmit(C, Draw[i]);
    GfxSync(C, (1u << 25) | (1u << 6), sizeof(C->Mem->Tiled), GFX_PAGE(C, Tiled));
    GfxEmit(C, PM4(0x47, 5)); /* EVENT_WRITE_EOP, no interrupt */
    GfxEmit(C, 0x514); /* CACHE_FLUSH_AND_INV_EVENT_TS, index 5 */
    GfxEmit(C, (ULONG)Fence);
    GfxEmit(C, (ULONG)(Fence >> 32) | (1u << 29));
    GfxEmit(C, GFX_EOP);
    GfxEmit(C, 0);
    GfxPad(C);
    GfxBarrier();
    for (i = 0; i < GFX_COUNT(cayman_vs); ++i)
        if (C->Mem->Vs[i] != cayman_vs[i])
            return 0;
    for (i = 0; i < GFX_COUNT(cayman_ps); ++i)
        if (C->Mem->Ps[i] != cayman_ps[i])
            return 0;
    for (i = 0; i < GFX_COUNT(Vertices); ++i)
        if (C->Mem->Vertices[i] != Vertices[i])
            return 0;
    return GfxIbIntact(C) && C->Used < ARUBA_CP_DWORDS && C->Mem->Writeback[GFX_FENCE] == 0 &&
           C->Mem->Writeback[GFX_IB_FENCE] == 0 && C->Mem->Color[16 * ARUBA_SIDE + 16] == GFX_BG;
}

/* Masked graphics-only subset of the DVST golden sequence, followed by
 * cayman_gpu_init for the 990D (one SE, two pipes, two TCCs, four SIMDs).
 * Leave the firmware MC, display, DMA, UVD, IH and power policy intact.
 * The RLC is not started: no interrupts, GFX power gating or context saves. */
typedef struct
{
    ULONG Register, Mask, Bits;
} GFX_SETTING;

static const GFX_SETTING GfxSettings[] = {
    {0x802c, ~0u, 0xc0000000}, /* GRBM_GFX_INDEX, broadcast */
    {0x3fc4, ~0u, 0xc0000000}, /* RLC_GFX_INDEX */
    {0x8000, ~0u, 0xff},       /* GRBM_READ_TIMEOUT */
    {0x918c, 0x0fff0fff, 0x00010006},
    {0x91a8, 0x0fff0fff, 0x00010006},
    {0x9150, 0xffffdfff, 0x6e944040},
    {0x917c, 0x0fff0fff, 0x00030002},
    {0x9198, 0x0fff0fff, 0x00030002},
    {0x915c, 0x0fff0fff, 0x00010000},
    {0x9178, 0x0fff0fff, 0x00070000},
    {0x9194, 0x0fff0fff, 0x00070000},
    {0x9190, 0x0fff0fff, 0x00090008},
    {0x91ac, 0x0fff0fff, 0x00090008},
    {0x929c, 0x00000fff, 0x00000001},
    {0x8a18, 0xff000fff, 0x00000100},
    {0x8b28, 0xff000fff, 0x00000100},
    {0x9144, 0xfffc0fff, 0x00000100},
    {0x9830, ~0u, 0},
    {0x9834, 0xf00fffff, 0x400},
    {0x9838, 0xfffffffe, 0},
    {0x9b7c, 0x00ff0000, 0x00fc0000},
    {0x8030, 0x00001f0f, 0x100a},
    {0xa008, ~0u, 0x10000},
    {0x960c, ~0u, 0x54763210},
    {0x8978, 0x3fffffff, 0x04050140},
    {0x98f8, ~0u, 0x12010001}, /* GB_ADDR_CONFIG */
    {0x9148, ~0u, 0xfffc0000}, /* CGTS_TCC_DISABLE */
    {0x914c, ~0u, 0xfffc0000},
    {0x3f90, ~0u, 0xfffc0000},
    {0x3f94, ~0u, 0xfffc0000},
    {0x8764, ~0u, 0x6030}, /* MEQ thresholds */
    {0x9058, 1 << 16, 1 << 16},
    {0xa020, 0x3fe, 8 << 1}, /* SMX sets */
    {0x913c, ~0u, 0x104},   /* SPI_CONFIG_CNTL_1 */
    {0x89b4, ~0u, 0},       /* no LDS or temporary rings */
    {0x8e10, ~0u, 0}, {0x8e18, ~0u, 0}, {0x8c50, ~0u, 0},
    {0x8c58, ~0u, 0}, {0x8c60, ~0u, 0}, {0x8c68, ~0u, 0},
    {0x9508, ~0u, 2},
    {0x900c, ~0u, 0x002f0f3f}, /* SX export buffers */
    {0x8bcc, ~0u, 0x13030040}, /* PA_SC_FIFO_SIZE */
    {0x8974, ~0u, 1},
    {0x87fc, ~0u, 0},
    {0x8cf0, ~0u, 0x08e00420}, /* SQ_MS_FIFO_SIZES */
    {0x8c04, ~0u, 4u << 28},   /* clause temp GPRs */
    {0x8c00, ~0u, 0x43},       /* SQ_CONFIG */
    {0x8d8c, ~0u, 0x100},      /* dynamic GPRs */
    {0x8b24, ~0u, 0x00ff0fff},
    {0x88c4, ~0u, 0xc2},       /* VC/TC invalidation */
    {0x88d4, ~0u, 16},
    {0x8b10, ~0u, 0},
    {0x8a14, ~0u, 7},          /* PA_CL_ENHANCE */
    {0x85e8, ~0u, 0},          /* CP_COHER_CNTL2 */
    /* HDP_MISC_CNTL.HDP_FLUSH_INVALIDATE_CACHE, as cayman_gpu_init: an HDP
     * flush must also drop what the host path cached for CPU reads. */
    {0x2f4c, 1, 1}
};

/* CP reset can discard these values. Program them only after deassertion. */
static const GFX_SETTING CpSettings[] = {
    {0x85bc, ~0u, 0}, {0x85c8, ~0u, 0}, /* semaphore timers */
    {0x8704, ~0u, 0}, {0xc1fc, ~0u, 1 << 27} /* WPTR delay, CP_DEBUG */
};

typedef struct
{
    ULONG Settings[GFX_COUNT(GfxSettings)];
    ULONG Cp[GFX_COUNT(CpSettings)];
    ULONG Backend, Scratch, CgIndex, Cg[2], ScratchReg[2];
} GFX_SAVED;

static int
GfxConflict(GFX_CONTEXT *C, ULONG Register, ULONG Value)
{
    C->Result->ConflictRegister = Register;
    C->Result->ConflictValue = Value;
    return 1;
}

static int
GfxBusy(GFX_CONTEXT *C, ULONG Register, ULONG Mask)
{
    ULONG Value = GFX_RD(C, Register);
    return (Value & Mask) && GfxConflict(C, Register, Value);
}

static ULONG
GfxRbRegister(ULONG Index, ULONG Field)
{
    const GFX_RB *R = &GfxRb[Index];
    switch (Field)
    {
    case RbBase: return R->Base;
    case RbControl: return R->Control;
    case RbRead: return R->Read;
    case RbWrite: return R->Write;
    case RbLow: return R->Address;
    default: return R->Address + 4;
    }
}

/* The CP is idle and nobody is mid-way through programming a ring:
 * ME and PFP halted exactly, no GRBM activity or soft reset, RLC off,
 * no scratch or interrupt setup, and no RB_RPTR_WR_ENA (nid.h bit 31 of
 * CP_RBn_CNTL). That bit is only set transiently, while a driver writes the
 * read pointer in cayman_cp_resume (with the ME halted), so seeing it means
 * another agent is resetting that ring right now. */
static int
GfxIdle(GFX_CONTEXT *C)
{
    ULONG i;
    if (GfxBusy(C, 0x8010, GFX_ACTIVE) || GfxBusy(C, 0x8020, ~0u) ||
        GfxBusy(C, 0x3f00, 1) || GfxBusy(C, 0x8540, ~0u) || GfxBusy(C, 0xc124, ~0u) ||
        GfxBusy(C, 0x0e44, ~0u) || GfxBusy(C, 0x86d8, ~GFX_HALT))
        return 0;
    for (i = 0; i < 3; ++i)
        if (GfxBusy(C, GfxRb[i].Control, 1u << 31))
            return 0;
    return 1;
}

/* Every ring register still holds what preflight recorded. A difference
 * means another agent programmed the CP; report the first one. */
static int
GfxUnchanged(GFX_CONTEXT *C)
{
    ULONG i, j;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < RbFields; ++j)
        {
            ULONG Value = GFX_RD(C, GfxRbRegister(i, j));
            if (Value != C->Found[i][j])
                return !GfxConflict(C, GfxRbRegister(i, j), Value);
        }
    return 1;
}

/* First preflight pass: idle, then record the rings. */
static int
GfxVacant(GFX_CONTEXT *C)
{
    ULONG i, j;
    if (!GfxIdle(C))
        return 0;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < RbFields; ++j)
            C->Found[i][j] = GFX_RD(C, GfxRbRegister(i, j));
    return 1;
}

static void
GfxSetup(GFX_CONTEXT *C, GFX_SAVED *S, ULONG Disabled)
{
    ULONG i, Value;
    S->Backend = GFX_RD(C, 0x98fc);
    S->Scratch = GFX_RD(C, 0x8544);
    S->ScratchReg[0] = GFX_RD(C, GFX_SCRATCH0);
    S->ScratchReg[1] = GFX_RD(C, GFX_SCRATCH0 + 4);
    S->CgIndex = GFX_RD(C, 0x8f8);
    for (i = 0; i < GFX_COUNT(CpSettings); ++i)
        S->Cp[i] = GFX_RD(C, CpSettings[i].Register);
    for (i = 0; i < GFX_COUNT(GfxSettings); ++i)
    {
        const GFX_SETTING *P = &GfxSettings[i];
        S->Settings[i] = GFX_RD(C, P->Register);
        GFX_WR(C, P->Register, (S->Settings[i] & ~P->Mask) | P->Bits);
    }
    GFX_WR(C, 0x98fc, Disabled == 1 ? 0x11 : Disabled == 2 ? 0 : 0x10);
    Value = GFX_RD(C, 0x9150);
    for (i = 0; i < 16; ++i)
        GFX_WR(C, 0x9150, 1u << 21);
    GFX_WR(C, 0x9150, Value);
    GfxDelay(50);
    for (i = 0; i < 2; ++i)
    {
        GFX_WR(C, 0x8f8, i);
        S->Cg[i] = GFX_RD(C, 0x8fc);
        GFX_WR(C, 0x8fc, S->Cg[i] & ~(i ? 0x0e000000u : 0x00380000u));
    }
    GFX_WR(C, 0x8f8, S->CgIndex);
}

static int
GfxLoad(GFX_CONTEXT *C)
{
    ULONG i;
    GFX_WR(C, 0xc150, 0);
    for (i = 0; i < ARUBA_UCODE_DWORDS; ++i)
        GFX_WR(C, 0xc154, C->Pfp[i]);
    GFX_WR(C, 0xc150, 0);
    GFX_WR(C, 0xc15c, 0);
    for (i = 0; i < ARUBA_UCODE_DWORDS; ++i)
        GFX_WR(C, 0xc160, C->Me[i]);
    GFX_WR(C, 0xc150, 0);
    GFX_WR(C, 0xc15c, 0);
    GFX_WR(C, 0xc158, 0);

    GFX_WR(C, 0x8020, GFX_RESET);
    if ((GFX_RD(C, 0x8020) & GFX_RESET) != GFX_RESET)
    {
        GFX_WR(C, 0x8020, 0);
        return 0;
    }
    GfxDelay(15000);
    GFX_WR(C, 0x8020, 0);
    if (GFX_RD(C, 0x8020))
        return 0;
    GFX_WR(C, 0x86d8, GFX_HALT);
    return GFX_RD(C, 0x86d8) == GFX_HALT;
}

static ULONG
GfxRingBase(GFX_CONTEXT *C, ULONG Index)
{
    return GFX_PAGE(C, Ring) + Index * (sizeof(C->Mem->Ring[0]) / 256);
}

static int
GfxRings(GFX_CONTEXT *C)
{
    ULONG i;
    for (i = 0; i < GFX_COUNT(CpSettings); ++i)
        GFX_WR(C, CpSettings[i].Register, CpSettings[i].Bits);
    /* SCRATCH_UMSK stays zero, even though its base is private too. */
    GFX_WR(C, 0x8544, GFX_PAGE(C, Writeback) + 3);
    GFX_WR(C, GFX_SCRATCH0, GFX_SCRATCH_IDLE);
    GFX_WR(C, GFX_SCRATCH0 + 4, GFX_SCRATCH_IDLE);
    for (i = 0; i < 3; ++i)
    {
        const GFX_RB *R = &GfxRb[i];
        ULONGLONG Address = GFX_VA(C, Writeback) + i * 256;
        GFX_WR(C, R->Control, GFX_RB_CNTL);
        GFX_WR(C, R->Address, (ULONG)Address);
        GFX_WR(C, R->Address + 4, (ULONG)(Address >> 32));
        if (GFX_RD(C, R->Address) != (ULONG)Address ||
            GFX_RD(C, R->Address + 4) != (ULONG)(Address >> 32))
            return 0;
    }
    for (i = 0; i < 3; ++i)
        GFX_WR(C, GfxRb[i].Base, GfxRingBase(C, i));
    for (i = 0; i < 3; ++i)
    {
        const GFX_RB *R = &GfxRb[i];
        GFX_WR(C, R->Control, GFX_RB_CNTL | (1u << 31));
        GFX_WR(C, R->Read, 0);
        GFX_WR(C, R->Write, 0);
        GfxDelay(1000);
        GFX_WR(C, R->Control, GFX_RB_CNTL);
        if (GFX_RD(C, R->Control) != GFX_RB_CNTL || GFX_RD(C, R->Read) ||
            GFX_RD(C, R->Write) || GFX_RD(C, R->Base) != GfxRingBase(C, i))
            return 0;
    }
    return GFX_RD(C, 0x86d8) == GFX_HALT;
}

static int
GfxOwns(GFX_CONTEXT *C)
{
    ULONG i;
    for (i = 0; i < 3; ++i)
    {
        const GFX_RB *R = &GfxRb[i];
        ULONGLONG Address = GFX_VA(C, Writeback) + i * 256;
        if (GFX_RD(C, R->Control) != GFX_RB_CNTL ||
            GFX_RD(C, R->Base) != GfxRingBase(C, i) ||
            GFX_RD(C, R->Address) != (ULONG)Address ||
            GFX_RD(C, R->Address + 4) != (ULONG)(Address >> 32))
            return 0;
    }
    return 1;
}

static int
GfxRestore(GFX_CONTEXT *C, GFX_SAVED *S, int Published)
{
    ULONG i;
    /* Never reset a replacement owner. A wedged ring remains halted with
     * all its pages quarantined. No path returns them to the framebuffer. */
    if (Published && !GfxOwns(C))
        return 0;
    for (i = 0; i < 3; ++i)
    {
        ULONG Base = GFX_RD(C, GfxRb[i].Base);
        if (Base != C->Found[i][RbBase] && Base != GfxRingBase(C, i))
            return 0;
    }
    GFX_WR(C, 0x86d8, GFX_HALT);
    if (GFX_RD(C, 0x86d8) != GFX_HALT || GFX_RD(C, 0x8020) ||
        (GFX_RD(C, 0x8010) & GFX_ACTIVE))
        return 0;
    /* A ring we installed must have drained. One we never reached still
     * holds the found base, whose pointers mean nothing to anyone. */
    for (i = 0; i < 3; ++i)
        if (GFX_RD(C, GfxRb[i].Base) == GfxRingBase(C, i) &&
            GFX_RD(C, GfxRb[i].Read) != GFX_RD(C, GfxRb[i].Write))
            return 0;
    /* Put back what preflight found, in cayman_cp_resume order: a base
     * write resets all three rings, so the pointers follow the bases. */
    for (i = 0; i < 3; ++i)
        GFX_WR(C, GfxRb[i].Base, C->Found[i][RbBase]);
    for (i = 0; i < 3; ++i)
    {
        const GFX_RB *R = &GfxRb[i];
        const ULONG *F = C->Found[i];
        GFX_WR(C, R->Control, F[RbControl] | (1u << 31));
        GFX_WR(C, R->Read, F[RbRead]);
        GFX_WR(C, R->Write, F[RbWrite]);
        GFX_WR(C, R->Control, F[RbControl]);
        GFX_WR(C, R->Address, F[RbLow]);
        GFX_WR(C, R->Address + 4, F[RbHigh]);
    }
    GFX_WR(C, 0x8544, S->Scratch);
    GFX_WR(C, GFX_SCRATCH0, S->ScratchReg[0]);
    GFX_WR(C, GFX_SCRATCH0 + 4, S->ScratchReg[1]);
    for (i = 0; i < GFX_COUNT(CpSettings); ++i)
        GFX_WR(C, CpSettings[i].Register, S->Cp[i]);
    for (i = 0; i < 2; ++i)
    {
        GFX_WR(C, 0x8f8, i);
        GFX_WR(C, 0x8fc, S->Cg[i]);
    }
    GFX_WR(C, 0x8f8, S->CgIndex);
    GFX_WR(C, 0x98fc, S->Backend);
    for (i = GFX_COUNT(GfxSettings); i > 0; --i)
        GFX_WR(C, GfxSettings[i - 1].Register, S->Settings[i - 1]);
    /* The CP now contains different microcode. Leave it halted. */
    return GfxIdle(C) && GfxUnchanged(C) && GFX_RD(C, 0x86d8) == GFX_HALT;
}

/* After a PASS: the ring drained, the CP runs and the rings are still
 * ours, so hand ring 0 to the KMS subset instead of halting it. Nothing
 * of the probe's configuration is put back; Linux keeps it too. */
static int
GfxKeep(GFX_CONTEXT *C, ARUBA_CP *Cp)
{
    if (!GfxOwns(C) || GFX_RD(C, 0x86d8) || GFX_RD(C, 0x8020) ||
        (GFX_RD(C, 0x8010) & GFX_ACTIVE) || GFX_RD(C, 0x8700) != C->Used)
        return 0;
    Cp->Regs = C->Regs;
    Cp->Ring = C->Mem->Ring[0];
    Cp->Fence = &C->Mem->Writeback[GFX_DRM_FENCE];
    Cp->Ib = 0;
    Cp->RingVa = GFX_VA(C, Ring);
    Cp->FenceVa = GFX_VA(C, Writeback) + 4 * GFX_DRM_FENCE;
    Cp->IbVa = 0;
    Cp->Size = ARUBA_CP_DWORDS;
    Cp->Slots = Cp->SlotDwords = 0;
    Cp->Wptr = C->Used;
    Cp->Running = 1;
    return 1;
}

/* Publish the IB stage and wait for its fence, then for both scratch
 * registers as r600_ring_test and r600_ib_test do. This is the yes/no for
 * the GFX ring: nothing after it runs unless it passed. */
static int
GfxIndirect(GFX_CONTEXT *C)
{
    ULONG i, Fence = 0, Ring = 0, Ib = 0;
    int Passed = 0;
    C->Result->Stage = ArubaIndirect;
    GFX_WR(C, 0xc114, C->IbEnd);
    if (GFX_RD(C, 0xc114) == C->IbEnd)
    {
        for (i = 0; i < 20000; ++i)
        {
            Fence = C->Mem->Writeback[GFX_IB_FENCE];
            if (Fence == GFX_IB_EOP && GFX_RD(C, 0x8700) == C->IbEnd)
                break;
            GfxDelay(1);
        }
        for (i = 0; i < 1000; ++i)
        {
            Ring = GFX_RD(C, GFX_SCRATCH0);
            Ib = GFX_RD(C, GFX_SCRATCH0 + 4);
            if (Fence != GFX_IB_EOP || (Ring == GFX_SCRATCH_DONE && Ib == GFX_SCRATCH_DONE))
                break;
            GfxDelay(1);
        }
        GfxBarrier();
        Passed = Fence == GFX_IB_EOP && Ring == GFX_SCRATCH_DONE && Ib == GFX_SCRATCH_DONE &&
                 GFX_RD(C, 0x8700) == C->IbEnd && GfxOwns(C);
    }
    C->Result->IbFence = Fence;
    C->Result->RingScratch = Ring;
    C->Result->IbScratch = Ib;
    if (Passed)
        GfxLog("radeonfb: Aruba GFX IB passed\n");
    else
        GfxLog("radeonfb: Aruba GFX IB failed, ring scratch %08lx IB scratch %08lx fence %08lx "
               "rptr %lu wptr %lu GRBM %08lx\n", Ring, Ib, Fence, GFX_RD(C, 0x8700),
               GFX_RD(C, 0xc114), GFX_RD(C, 0x8010));
    return Passed;
}

static int
GfxSubmit(GFX_CONTEXT *C)
{
    ULONG i, Checksum = 2166136261u;
    GfxBarrier();
    GFX_WR(C, 0x5480, 1); /* HDP_MEM_COHERENCY_FLUSH_CNTL */
    (void)GFX_RD(C, 0x5480);
    /* Check every command dword through the aperture before allowing the
     * processor to fetch any of them. This detects lost or aliased writes. */
    for (i = 0; i < C->Used; ++i)
        Checksum = (Checksum ^ C->Mem->Ring[0][i]) * 16777619u;
    if (Checksum != C->Checksum || !GfxIbIntact(C) || !GfxOwns(C) ||
        GFX_RD(C, 0x86d8) != GFX_HALT || C->Mem->Writeback[GFX_FENCE] ||
        C->Mem->Writeback[GFX_IB_FENCE])
        return 0;
    GFX_WR(C, 0xc114, C->InitEnd); /* CP pointers are dwords, unlike DMA0 */
    if (GFX_RD(C, 0xc114) != C->InitEnd)
        return 0;
    GFX_WR(C, 0x86d8, 0);
    for (i = 0; i < 5000; ++i)
    {
        if (GFX_RD(C, 0x8700) == C->InitEnd)
            break;
        GfxDelay(1);
    }
    if (i == 5000 || !GfxOwns(C))
        return 0;
    GfxLog("radeonfb: Aruba CP0 ME_INITIALIZE consumed\n");
    if (!GfxIndirect(C))
        return 0;
    C->Result->Stage = ArubaDraw;
    GFX_WR(C, 0xc114, C->Used);
    if (GFX_RD(C, 0xc114) != C->Used)
        return 0;
    for (i = 0; i < 20000; ++i)
    {
        if (C->Mem->Writeback[GFX_FENCE] == GFX_EOP &&
            GFX_RD(C, 0x8700) == C->Used && !(GFX_RD(C, 0x8010) & GFX_ACTIVE))
        {
            GfxBarrier();
            return GfxOwns(C);
        }
        GfxDelay(1);
    }
    return 0;
}

/* The triangle covers pixel centers with x, y >= 8 and x + y < 63. The
 * diagonal x + y == 63 goes through pixel centers; either edge convention
 * may fill it, but no third color is valid anywhere. */
static int
GfxInside(ULONG x, ULONG y)
{
    return x >= 8 && y >= 8 && x + y < 63;
}

static int
GfxOutside(ULONG x, ULONG y)
{
    return x < 8 || y < 8 || x + y > 63;
}

/* ARRAY_1D_TILED_THIN1, 32 bpp, pitch 64: 8 x 8 micro tiles of 256 bytes in
 * row order. Within a tile, the displayable order of AMD addrlib for
 * Evergreen: x0 x1 y0 x2 y1 y2 from the least significant bit. */
static ULONG
GfxTiledIndex(ULONG x, ULONG y)
{
    ULONG Tile = (y / 8) * (ARUBA_SIDE / 8) + x / 8;
    ULONG Pixel = (x & 3) | ((y & 1) << 2) | (((x >> 2) & 1) << 3) | (((y >> 1) & 3) << 4);
    return Tile * 64 + Pixel;
}

static ULONG
GfxInk(volatile const ULONG *Surface)
{
    ULONG i, Ink = 0;
    for (i = 0; i < ARUBA_PIXELS; ++i)
        Ink += Surface[i] == GFX_INK;
    return Ink;
}

static ULONG
GfxDamage(volatile const ULONG *Words, ULONG Count, ULONG Expected)
{
    ULONG i, Damage = 0;
    for (i = 0; i < Count; ++i)
        Damage += Words[i] != Expected;
    return Damage;
}

/* Everything the next boot needs to tell lost, displaced, recolored and
 * stale pixels apart: bitmaps of ink and of anything else, the first
 * mismatches, the commonest foreign values and per-tile counts. */
static void
GfxInspect(volatile const ULONG *Surface, int Tiled, ARUBA_SURFACE_REPORT *R)
{
    ULONG Seen[8], Times[8], Distinct = 0;
    ULONG TileInk[64], TileOdd[64];
    static const ARUBA_SURFACE_REPORT Empty;
    ULONG x, y, i, j, X0 = ~0u, Y0 = ~0u, X1 = 0, Y1 = 0;
    *R = Empty;
    for (i = 0; i < 64; ++i)
        TileInk[i] = TileOdd[i] = 0;
    for (y = 0; y < ARUBA_SIDE; ++y)
    {
        for (x = 0; x < ARUBA_SIDE; ++x)
        {
            ULONG Pixel = Surface[Tiled ? GfxTiledIndex(x, y) : y * ARUBA_SIDE + x];
            ULONG Tile = (y / 8) * 8 + x / 8;
            ULONG Bit = 1u << (x % 32);
            int Bad;
            if (Pixel == GFX_INK)
            {
                ++R->Pixels;
                ++TileInk[Tile];
                R->Ink[y][x / 32] |= Bit;
                ++R->Phase[((x >> 2) & 1) | ((y >> 1) & 2)];
                X0 = x < X0 ? x : X0;
                Y0 = y < Y0 ? y : Y0;
                X1 = x > X1 ? x : X1;
                Y1 = y > Y1 ? y : Y1;
                Bad = GfxOutside(x, y);
            }
            else if (Pixel != GFX_BG)
            {
                ++R->Other;
                ++TileOdd[Tile];
                R->Odd[y][x / 32] |= Bit;
                for (i = 0; i < Distinct && Seen[i] != Pixel; ++i)
                    ;
                if (i < Distinct)
                    ++Times[i];
                else if (Distinct < GFX_COUNT(Seen))
                {
                    Seen[Distinct] = Pixel;
                    Times[Distinct++] = 1;
                }
                Bad = 1;
            }
            else
                Bad = GfxInside(x, y);
            if (Bad)
            {
                if (R->Errors < GFX_COUNT(R->Where))
                {
                    R->Where[R->Errors] = x | (y << 8);
                    R->What[R->Errors] = Pixel;
                }
                ++R->Errors;
            }
        }
    }
    R->Box = R->Pixels ? X0 | (Y0 << 8) | (X1 << 16) | (Y1 << 24) : ~0u;
    /* Independent of the order of pixels within a tile. */
    for (i = 0; i < 64; ++i)
    {
        ULONG Inside = 0, Edge = 0;
        for (y = (i / 8) * 8; y < (i / 8) * 8 + 8; ++y)
            for (x = (i % 8) * 8; x < (i % 8) * 8 + 8; ++x)
            {
                Inside += GfxInside(x, y);
                Edge += !GfxInside(x, y) && !GfxOutside(x, y);
            }
        R->TileErrors += TileOdd[i];
        if (TileInk[i] < Inside)
            R->TileErrors += Inside - TileInk[i];
        else if (TileInk[i] > Inside + Edge)
            R->TileErrors += TileInk[i] - Inside - Edge;
    }
    for (j = 0; j < GFX_COUNT(R->Value); ++j)
    {
        ULONG Best = Distinct;
        for (i = 0; i < Distinct; ++i)
            if (Times[i] && (Best == Distinct || Times[i] > Times[Best]))
                Best = i;
        if (Best == Distinct)
            break;
        R->Value[j] = Seen[Best];
        R->Count[j] = Times[Best];
        Times[Best] = 0;
    }
}

/* Reads memory only. Both targets must match the triangle pixel for pixel
 * (boot 36 confirmed the displayable micro tile order); TileErrors stays
 * as the order-independent cross-check. Nothing else may have changed. */
static int
GfxVerify(GFX_CONTEXT *C)
{
    ARUBA_TEST_RESULT *T = C->Result;
    static const ULONG Linear[6][2] = {{0, 0}, {8, 8}, {12, 8}, {8, 12}, {16, 16}, {20, 20}};
    ULONG i;
    T->Guard = GfxDamage(C->Mem->Before, GFX_COUNT(C->Mem->Before), GFX_GUARD) +
               GfxDamage(C->Mem->After, GFX_COUNT(C->Mem->After), GFX_GUARD) +
               GfxDamage(C->Mem->Beyond, GFX_COUNT(C->Mem->Beyond), GFX_GUARD);
    T->Texture = GfxDamage(C->Mem->Texture, ARUBA_PIXELS, GFX_INK);
    GfxInspect(C->Mem->Color, 0, &T->Linear);
    GfxInspect(C->Mem->Tiled, 1, &T->Tiled);
    for (i = 0; i < 6; ++i)
        T->Raw[i] = C->Mem->Color[Linear[i][1] * ARUBA_SIDE + Linear[i][0]];
    T->Raw[6] = C->Mem->Tiled[0];
    T->Raw[7] = C->Mem->Tiled[576];
    T->Pixels = T->Tiled.Pixels;
    T->Errors = T->Tiled.Errors;
    GfxLog("radeonfb: Aruba CP0 EOP, tiled pixels %lu, mismatches %lu, tile errors %lu, other %lu\n",
           T->Pixels, T->Errors, T->Tiled.TileErrors, T->Tiled.Other);
    GfxLog("radeonfb: Aruba CP0 linear pixels %lu errors %lu box %08lx phase "
           "%lu/%lu/%lu/%lu other %lu; guard %lu texture %lu\n",
           T->Linear.Pixels, T->Linear.Errors, T->Linear.Box, T->Linear.Phase[0],
           T->Linear.Phase[1], T->Linear.Phase[2], T->Linear.Phase[3], T->Linear.Other,
           T->Guard, T->Texture);
    return !T->Tiled.Errors && !T->Tiled.TileErrors && !T->Linear.Errors && !T->Linear.TileErrors &&
           !T->Guard && !T->Texture;
}

/* Count the tiled ink once before the host path is flushed, as Linux
 * radeon_gem_wait_idle_ioctl does (r600_mmio_hdp_flush) before the CPU
 * reads VRAM the GPU wrote, then inspect, then count again 1 ms later.
 * Early < Pixels means stale host reads; Late != Pixels, late writes. */
static int
GfxReadback(GFX_CONTEXT *C)
{
    int Passed;
    C->Result->Early = GfxInk(C->Mem->Tiled);
    GFX_WR(C, 0x5480, 1);
    (void)GFX_RD(C, 0x5480);
    GfxBarrier();
    Passed = GfxVerify(C);
    GfxDelay(1000);
    C->Result->Late = GfxInk(C->Mem->Tiled);
    return Passed && C->Result->Late == C->Result->Pixels;
}

/* The legacy linux-firmware images are big-endian dwords with no header.
 * Linux radeon accepts exactly the expected size and nothing else. */
static int
GfxLoadImage(ARUBA_FIRMWARE_DIRECTORY Directory, const char *Name, ULONG *Words)
{
    const unsigned char *Bytes = (const unsigned char *)Words;
    ULONG i, Size = 0;
    int Found = RadeonArubaReadFile(Directory, Name, Words, ARUBA_UCODE_DWORDS * 4, &Size);
    if (!Found)
    {
        GfxLog("radeonfb: Aruba CP firmware not found in " ARUBA_FIRMWARE_FORMAT ", GFX ring disabled\n",
               Directory);
        return 0;
    }
    if (Found < 0 || Size != ARUBA_UCODE_DWORDS * 4)
    {
        GfxLog("radeonfb: Aruba CP firmware %s in " ARUBA_FIRMWARE_FORMAT
               " unreadable or %lu bytes, expected %lu, GFX ring disabled\n",
               Name, Directory, Size, ARUBA_UCODE_DWORDS * 4);
        return 0;
    }
    for (i = 0; i < ARUBA_UCODE_DWORDS; ++i, Bytes += 4)
        Words[i] = ((ULONG)Bytes[0] << 24) | ((ULONG)Bytes[1] << 16) |
                   ((ULONG)Bytes[2] << 8) | Bytes[3];
    return 1;
}

int
RadeonArubaGraphicsPrepare(ARUBA_GFX *G, ULONG Probe, ARUBA_FIRMWARE_DIRECTORY Directory)
{
    G->Enabled = Probe != 0;
    G->Microcode = 0;
    if (!G->Enabled)
    {
        GfxLog("radeonfb: Aruba GFX probe disabled by Parameters\\GfxProbe\n");
        return 0;
    }
    G->Microcode = GfxLoadImage(Directory, "ARUBA_pfp.bin", G->Pfp) &&
                   GfxLoadImage(Directory, "ARUBA_me.bin", G->Me);
    return G->Microcode;
}

int
RadeonArubaGraphicsTest(ARUBA_GFX *G, ARUBA_DMA *A)
{
    static const ULONG Config[ARUBA_CONFIG_COUNT] = ARUBA_CONFIG_REGISTERS;
    GFX_CONTEXT C;
    GFX_SAVED Saved;
    ULONG Backends, Shaders, Disabled, i;
    int Published = 0, Passed = 0;
    if (!G || !A || G->Result.Stage != ArubaNoDma)
        return 0;
    C.Result = &G->Result;
    C.Result->Stage = ArubaDisabled;
    if (!G->Enabled)
        return 0;
    C.Result->Stage = ArubaNoMicrocode;
    if (!G->Microcode)
        return 0;
    C.Pfp = G->Pfp;
    C.Me = G->Me;
    C.Result->Stage = ArubaNoReservation;
    if (!G->Memory || !A->Regs || !A->Offset ||
        (G->Offset & 4095) || (A->VramBase & 4095) || A->VramBase >= (1ULL << 40) ||
        G->Offset >= A->Offset || A->Offset - G->Offset != sizeof(*G->Memory) ||
        A->VramBase + A->Offset > (1ULL << 40) ||
        A->Queue.Family != CHIP_ARUBA || A->Queue.Surface != A->VramBase ||
        (ULONGLONG)A->Queue.Height * A->Queue.Pitch > G->Offset ||
        !RadeonArubaReady(A))
        return 0;
    C.Result->Stage = ArubaPreflight;
    C.Regs = A->Regs;
    C.Mem = G->Memory;
    C.Base = A->VramBase + G->Offset;
    C.Result->Grbm = GFX_RD(&C, 0x8010);
    C.Result->Me = GFX_RD(&C, 0x86d8);
    C.Result->Rlc = GFX_RD(&C, 0x3f00);
    C.Result->Occupied = (!!GFX_RD(&C, 0xc100)) | ((!!GFX_RD(&C, 0xc180)) << 1) |
                         ((!!GFX_RD(&C, 0xc194)) << 2);
    Backends = GFX_RD(&C, 0x98f4);
    Shaders = GFX_RD(&C, 0x8950);
    Disabled = (Backends >> 16) & 3;
    GfxLog("radeonfb: Aruba CP0 preflight GRBM %08lx ME %08lx RLC %08lx RB %08lx/%08lx/%08lx disabled %lu\n",
           GFX_RD(&C, 0x8010), GFX_RD(&C, 0x86d8), GFX_RD(&C, 0x3f00),
           GFX_RD(&C, 0xc100), GFX_RD(&C, 0xc180), GFX_RD(&C, 0xc194), Disabled);
    if ((Disabled == 3 && GfxConflict(&C, 0x98f4, Backends)) ||
        (((Shaders >> 16) & 15) == 15 && GfxConflict(&C, 0x8950, Shaders)) ||
        !GfxVacant(&C) || !GfxBuild(&C) || !GfxIdle(&C) || !GfxUnchanged(&C))
    {
        GfxLog("radeonfb: Aruba CP0 preflight rejected, no graphics registers written\n");
        return 0;
    }
    C.Result->Stage = ArubaHalt;
    GFX_WR(&C, 0x86d8, GFX_HALT);
    if (GFX_RD(&C, 0x86d8) != GFX_HALT)
        return 0;
    GfxSetup(&C, &Saved, Disabled);
    C.Result->Stage = ArubaFirmware;
    if (GfxLoad(&C))
    {
        C.Result->Stage = ArubaRings;
        if (GfxRings(&C) && GfxOwns(&C) && RadeonArubaReady(A))
        {
            C.Result->Stage = ArubaInitialize;
            Published = 1;
            if (GfxSubmit(&C))
            {
                C.Result->Stage = ArubaReadback;
                Passed = GfxReadback(&C);
            }
            for (i = 0; i < ARUBA_CONFIG_COUNT; ++i)
                C.Result->Config[i] = GFX_RD(&C, Config[i]);
        }
    }
    C.Result->Grbm = GFX_RD(&C, 0x8010);
    C.Result->Rptr = GFX_RD(&C, 0x8700);
    C.Result->Wptr = GFX_RD(&C, 0xc114);
    C.Result->Fence = C.Mem->Writeback[GFX_FENCE];
    if (!Passed)
        GfxLog("radeonfb: Aruba CP0 failed published=%d GRBM=%08lx rptr=%lu wptr=%lu fence=%08lx\n",
               Published, GFX_RD(&C, 0x8010), GFX_RD(&C, 0x8700), GFX_RD(&C, 0xc114),
               C.Mem->Writeback[GFX_FENCE]);
    if (Passed && G->Keep && GfxKeep(&C, &G->Cp))
    {
        C.Result->Stage = ArubaPassed;
        GfxLog("radeonfb: Aruba CP0 offscreen triangle PASS, ring 0 kept running at %lu\n",
               G->Cp.Wptr);
        return 1;
    }
    if (!GfxRestore(&C, &Saved, Published))
    {
        C.Result->Stage = ArubaCleanup;
        GfxLog("radeonfb: Aruba CP0 cleanup uncertain, private pages quarantined until reboot\n");
        return 0;
    }
    if (Passed)
    {
        C.Result->Stage = ArubaPassed;
        GfxLog("radeonfb: Aruba CP0 offscreen triangle PASS\n");
    }
    return Passed;
}
