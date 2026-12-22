/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test of the radeon KMS subset (drm/), the ported command stream
 * checker and the CP0 submission path (aruba_cp.c). Real Mesa r600
 * streams (mesa/aruba_streams.h) go through GEM_CREATE, CS and the ring
 * into the CP model (test_pm4.h); an independent oracle checks every
 * address the checker patched. Crafted streams must be refused.
 *
 *   cc -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -I. \
 *      test_drm.c drm/rdrm.c drm/rdrm_info.c drm/evergreen_cs.c \
 *      drm/radeon_cs_util.c -o "$TMPDIR/drm" -Wno-sign-compare \
 *      -Wno-unused-parameter && "$TMPDIR/drm"
 */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef int32_t LONG;
#define RADEON_HOST_TEST
static void HostWrite(volatile ULONG *P, ULONG Value);
static void HostDelay(ULONG Us);
#define CpRead(P) (*(P))
#define CpWrite(P, V) HostWrite(P, V)
#define CpBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define CpDelay(Us) HostDelay(Us)
#include "aruba_cp.c"
#include "drm/rdrm.h"
#include "test_pm4.h"
#include "mesa/aruba_streams.h"

/* One change to a captured stream that the checker must refuse. */
typedef struct
{
    unsigned short Stream;
    unsigned char Kind;
    unsigned Index, Value;
} ARUBA_CRAFTED;
/* Kind | CRAFT_ACCEPT: the checker must accept it (as written for the
 * snippets); a build without one of its checks refuses it. */
enum { CRAFT_IB, CRAFT_BO_SIZE, CRAFT_FLAGS, CRAFT_SNIPPET,
       CRAFT_ACCEPT = 0x80, CRAFT_NONE = 0xff };

/* Packets Mesa does not send on ARUBA, valid as written, for
 * CRAFT_SNIPPET: appended to the stream, with dword (Index & 0xffff)
 * set to Value, or 0xffff for none, or 0xfffe to size the extra buffer
 * that SNIP_RELOC names. Index >> 16 picks the snippet; it goes on the
 * stream its entry in Snippets[] names. */
#define SNIP_HDR(Op, N) (0xc0000000u | (((N) - 1u) << 16) | ((Op) << 8))
#define SNIP_RELOC 0xc0001000u, 0xffffffffu
#define SNIP_EXTRA_BYTES (1u << 20)
static const u32 Snip0[] = {SNIP_HDR(0x20, 2), 0x100, 1u << 16, SNIP_RELOC};   /* SET_PREDICATION */
static const u32 Snip1[] = {SNIP_HDR(0x28, 2), 0x80000000u, 0x80000000u};       /* CONTEXT_CONTROL */
static const u32 Snip2[] = {SNIP_HDR(0x2a, 1), 0, SNIP_HDR(0x2f, 1), 1,          /* INDEX_TYPE, NUM_INSTANCES */
                            SNIP_HDR(0x12, 1), 0, SNIP_HDR(0x14, 1), 0};         /* CLEAR_STATE, DEALLOC_STATE */
static const u32 Snip3[] = {SNIP_HDR(0x26, 2), 0x100, 0, SNIP_RELOC,             /* INDEX_BASE */
                            SNIP_HDR(0x13, 1), 16};                              /* INDEX_BUFFER_SIZE */
static const u32 Snip4[] = {SNIP_HDR(0x2b, 4), 0x100, 0, 3, 0, SNIP_RELOC};     /* DRAW_INDEX */
static const u32 Snip5[] = {SNIP_HDR(0x27, 5), 16, 0x100, 0, 3, 0, SNIP_RELOC}; /* DRAW_INDEX_2 */
static const u32 Snip6[] = {SNIP_HDR(0x2d, 2), 3, 2, SNIP_HDR(0x30, 3), 0, 3, 2, /* DRAW_INDEX_AUTO, MULTI_AUTO */
                            SNIP_HDR(0x2e, 3), 3, 0, 0x00010000,                 /* DRAW_INDEX_IMMD */
                            SNIP_HDR(0x29, 3), 3, 0, 0,                          /* DRAW_INDEX_OFFSET */
                            SNIP_HDR(0x35, 4), 16, 0, 3, 0};                     /* DRAW_INDEX_OFFSET_2 */
static const u32 Snip7[] = {SNIP_HDR(0x11, 3), 1, 0, 0x80000000u, SNIP_RELOC,             /* SET_BASE */
                            SNIP_HDR(0x24, 2), 0, 2, SNIP_HDR(0x25, 2), 0x20, 0}; /* DRAW_(INDEX_)INDIRECT */
static const u32 Snip8[] = {SNIP_HDR(0x15, 4), 1, 1, 1, 1,                       /* DISPATCH_DIRECT */
                            SNIP_HDR(0x16, 2), 0x100, 0x80000000u, SNIP_RELOC};  /* DISPATCH_INDIRECT */
static const u32 Snip9[] = {SNIP_HDR(0x3c, 6), 0x13, 0x100, 0, 1, 1, 10, SNIP_RELOC, /* WAIT_REG_MEM mem */
                            SNIP_HDR(0x3c, 6), 0x03, 0x8010 >> 2, 0, 0, 1, 10}; /* reg */
static const u32 Snip10[] = {SNIP_HDR(0x41, 5), 0x100, 0, 0x1000, 0, 64,         /* CP_DMA mem to mem */
                             SNIP_RELOC, SNIP_RELOC};
static const u32 Snip11[] = {SNIP_HDR(0x42, 1), 0,                               /* PFP_SYNC_ME */
                             SNIP_HDR(0x46, 1), 0x16,                            /* EVENT_WRITE */
                             SNIP_HDR(0x46, 3), 0x16, 0x100, 0, SNIP_RELOC,
                             SNIP_HDR(0x47, 5), 0x514, 0x100, 1u << 29, 1, 0x80000000u, SNIP_RELOC, /* EOP */
                             SNIP_HDR(0x48, 4), 0x515, 0x100, 0, 0x80000000u, SNIP_RELOC}; /* EOS */
static const u32 Snip12[] = {SNIP_HDR(0x6b, 2), 0, 1, SNIP_HDR(0x6c, 2), 0, 1,   /* BOOL, LOOP const */
                             SNIP_HDR(0x6f, 2), 0, 1,                            /* CTL_CONST */
                             SNIP_HDR(0x6e, 4), 0, 0, 0, 0};                     /* SET_SAMPLER */
static const u32 Snip13[] = {SNIP_HDR(0x34, 5), 1 | (2 << 1), 0x100, 0, 0x200, 0, /* STRMOUT_BUFFER_UPDATE */
                             SNIP_RELOC, SNIP_RELOC};
static const u32 Snip14[] = {SNIP_HDR(0x3d, 4), 0x100, 0, 1, 0x80000000u, SNIP_RELOC}; /* MEM_WRITE */
static const u32 Snip15[] = {SNIP_HDR(0x3b, 5), 3, 0x100, 0, 0x200, 0,           /* COPY_DW mem to mem */
                             SNIP_RELOC, SNIP_RELOC,
                             SNIP_HDR(0x3b, 5), 0, 0x28030 >> 2, 0, 0x28034 >> 2, 0}; /* reg to reg */
static const u32 Snip16[] = {SNIP_HDR(0x75, 3), (((0x2872cu - 0x28000) >> 2) << 16) | 3, 0x100, 0x80000000u, /* SET_APPEND_CNT */
                             SNIP_RELOC};
/* State the captured streams leave unused, checked at the next draw or at
 * once: stencil on the gears depth buffer, streamout, 3D, mipmapped and
 * MSAA textures. */
#define SNIP_CTX(Reg, Value) SNIP_HDR(0x69, 2), ((Reg) - 0x28000) >> 2, (Value)
#define SNIP_DRAW SNIP_HDR(0x2d, 2), 3, 2
static const u32 Snip17[] = {SNIP_CTX(0x28044, 1), SNIP_CTX(0x2804c, 0), SNIP_RELOC, /* gears */
                             SNIP_CTX(0x28054, 0), SNIP_RELOC, SNIP_CTX(0x28800, 0x17), SNIP_DRAW};
static const u32 Snip18[] = {SNIP_CTX(0x28ad0, 16), SNIP_CTX(0x28ad8, 0), SNIP_RELOC,
                             SNIP_CTX(0x28b98, 1), SNIP_CTX(0x28b94, 1), SNIP_DRAW};
static const u32 Snip19[] = {SNIP_HDR(0x6d, 9), 0x90, 0xfc01c2, 0x3f | (3 << 14), 0, 0, /* tex */
                             0x6880000, 2, 0x80000000u, 0x800200dau, SNIP_RELOC, SNIP_RELOC};
static const u32 Snip20[] = {SNIP_HDR(0x6d, 9), 0x90, 0xfc01c6, 0x3f, 0, 0,
                             0x6880000, 0, 0x80000000u, 0x800200dau, SNIP_RELOC, SNIP_RELOC};
/* One register each; test_drm_fuzz.py moves them out of their range. */
static const u32 Snip21[] = {SNIP_HDR(0x68, 2), 0x363, 0x100};                  /* SET_CONFIG_REG */
static const u32 Snip22[] = {SNIP_HDR(0x69, 2), (0x28030 - 0x28000) >> 2, 0};   /* SET_CONTEXT_REG */
/* kill_all_prims: a colour target without a buffer is fine then. */
static const u32 Snip23[] = {SNIP_CTX(0x28350, 1), SNIP_CTX(0x28cac, 0x1a << 2),
                             SNIP_CTX(0x28238, 0xff), SNIP_DRAW};
/* Streamout, then each kind of draw that checks the state. */
#define SNIP_STRMOUT SNIP_CTX(0x28ad0, 16), SNIP_CTX(0x28ad8, 0), SNIP_RELOC, \
                     SNIP_CTX(0x28b98, 1), SNIP_CTX(0x28b94, 1)
static const u32 Snip24[] = {SNIP_STRMOUT, SNIP_HDR(0x2b, 4), 0x100, 0, 3, 0, SNIP_RELOC};
static const u32 Snip25[] = {SNIP_STRMOUT, SNIP_HDR(0x27, 5), 16, 0x100, 0, 3, 0, SNIP_RELOC};
static const u32 Snip26[] = {SNIP_STRMOUT, SNIP_HDR(0x30, 3), 0, 3, 2};
static const u32 Snip27[] = {SNIP_STRMOUT, SNIP_HDR(0x2e, 3), 3, 0, 0x00010000};
static const u32 Snip28[] = {SNIP_STRMOUT, SNIP_HDR(0x29, 3), 3, 0, 0};
static const u32 Snip29[] = {SNIP_STRMOUT, SNIP_HDR(0x35, 4), 16, 0, 3, 0};
static const u32 Snip30[] = {SNIP_STRMOUT, SNIP_HDR(0x11, 3), 1, 0, 0, SNIP_RELOC, SNIP_HDR(0x24, 2), 0, 2};
static const u32 Snip31[] = {SNIP_STRMOUT, SNIP_HDR(0x11, 3), 1, 0, 0, SNIP_RELOC, SNIP_HDR(0x25, 2), 0x20, 0};
static const u32 Snip32[] = {SNIP_STRMOUT, SNIP_HDR(0x15, 4), 1, 1, 1, 1};
static const u32 Snip33[] = {SNIP_STRMOUT, SNIP_HDR(0x16, 2), 0x100, 1, SNIP_RELOC};
/* An MSAA texture needs no mip relocation when its mip address is 0 and
 * no NOP follows; predication clear (op 0) needs none either. */
static const u32 Snip34[] = {SNIP_HDR(0x6d, 9), 0x90, 0xfc01c6, 0x3f, 0, 0,
                             0x6880000, 0, 0x80000000u, 0x800200dau, SNIP_RELOC};
static const u32 Snip35[] = {SNIP_HDR(0x6d, 9), 0x90, 0xfc01c6, 0x3f, 0, 0,
                             0x6880000, 0, 0x80000000u, 0x800200dau, SNIP_RELOC,
                             SNIP_HDR(0x28, 2), 0x80000000u, 0x80000000u};
static const u32 Snip36[] = {SNIP_HDR(0x20, 2), 0, 0, SNIP_HDR(0x28, 2), 0x80000000u, 0x80000000u};
static const struct { const u32 *Words; unsigned Dwords; unsigned short Stream; } Snippets[] = {
#define SNIP(x, s) {x, sizeof(x) / sizeof(x[0]), s}
    SNIP(Snip0, 0), SNIP(Snip1, 0), SNIP(Snip2, 0), SNIP(Snip3, 0), SNIP(Snip4, 0), SNIP(Snip5, 0),
    SNIP(Snip6, 0), SNIP(Snip7, 0), SNIP(Snip8, 0), SNIP(Snip9, 0), SNIP(Snip10, 0), SNIP(Snip11, 0),
    SNIP(Snip12, 0), SNIP(Snip13, 0), SNIP(Snip14, 0), SNIP(Snip15, 0), SNIP(Snip16, 0),
    SNIP(Snip17, 3), SNIP(Snip18, 0), SNIP(Snip19, 7), SNIP(Snip20, 7), SNIP(Snip21, 0),
    SNIP(Snip22, 0), SNIP(Snip23, 0), SNIP(Snip24, 0), SNIP(Snip25, 0), SNIP(Snip26, 0),
    SNIP(Snip27, 0), SNIP(Snip28, 0), SNIP(Snip29, 0), SNIP(Snip30, 0), SNIP(Snip31, 0),
    SNIP(Snip32, 0), SNIP(Snip33, 0), SNIP(Snip34, 7), SNIP(Snip35, 7), SNIP(Snip36, 0),
#undef SNIP
};
#include "mesa/aruba_crafted.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "test_drm.c:%d: %s\n", __LINE__, #x); abort(); } } while (0)

/* Simulated VRAM: ring, fence and IB slots in the first MiB, as radeonfb
 * keeps them out of the heap; buffers above. The GPU address of VRAM is
 * above 4 GiB so the high address bits are exercised. */
#define VRAM_VA 0xf400000000ull
#define VRAM_BYTES (64u << 20)
#define RING_OFF 0x0u
#define FENCE_OFF 0x8000u
#define IB_OFF 0x10000u
#define SLOT_DWORDS RDRM_MAX_IB_DWORDS
#define HEAP_OFF (1u << 20)
/* With GttOn the top half of the simulated VRAM is the GTT instead: an
 * identity GART whose pages the CP model reaches like VRAM. */
#define GTT_VA (VRAM_VA + VRAM_BYTES / 2)
#define GTT_BYTES (VRAM_BYTES / 2)
static int GttOn, GttBindFails;
static unsigned GttBinds, GttUnbinds;
static ULONG *Vram;
static ULONG Regs[0x10000 / 4];
static PM4_CP Cp;
static ARUBA_CP Ring;
static RDRM_DEVICE Dev;

enum { GPU_RUN, GPU_LAZY, GPU_STALL };
static int GpuMode, Halted, HaltWorks = 1, MapFails, AllocFails, WptrSticks = 1;
static unsigned Lazy, Pauses, Maps, Unmaps, Flushes, Executed;
static ULONGLONG Clock;
static char LastLog[512], FirstLog[512];

void
RcsLog(const char *Format, ...)
{
    va_list Args;
    va_start(Args, Format);
    vsnprintf(LastLog, sizeof(LastLog), Format, Args);
    va_end(Args);
    if (!FirstLog[0])
        memcpy(FirstLog, LastLog, sizeof(FirstLog));
    if (getenv("TEST_DRM_VERBOSE"))
        fputs(LastLog, stderr);
}

static int ZallocFails;

void *
RcsZalloc(u64 Size)
{
    if (ZallocFails)
    {
        --ZallocFails;
        return NULL;
    }
    return calloc(1, Size);
}

void
RcsFree(void *Pointer)
{
    free(Pointer);
}

static void
HostWrite(volatile ULONG *P, ULONG Value)
{
    ULONG Offset = (ULONG)(P - Regs) * 4;
    CHECK(P >= Regs && Offset < sizeof(Regs));
    if (Offset == 0x5480)
    {
        CHECK(Value == 1);
        ++Flushes;
        return;
    }
    if (Offset == 0x8020)
    {
        CHECK(Halted || Regs[0x86d8 / 4] == 0x14000000u);
        if (Value == 0)
            Regs[0x8010 / 4] &= ~PM4_GUI_ACTIVE;
        Regs[0x8020 / 4] = Value;
        return;
    }
    if (Offset == 0x86d8 && Value == 0x14000000u)
        Halted = 1;
    if (Offset == 0xc114 && !WptrSticks)
        return; /* a dead register aperture */
    *P = Value;
    if (!HaltWorks && Offset == 0x86d8)
        *P = 0;
}

static void
HostDelay(ULONG Us)
{
    Clock += Us;
}

/* The CP model runs whatever the ring holds when the driver looks. */
static void
GpuStep(void)
{
    if (GpuMode == GPU_STALL || Halted)
        return;
    if (GpuMode == GPU_LAZY && ++Lazy % 4)
        return;
    if (Regs[PM4_RB0_RPTR / 4] != Regs[PM4_RB0_WPTR / 4])
    {
        int Status = Pm4Ring(&Cp);
        if (Status)
            fprintf(stderr, "CP fault %d at %u: %s\n", Status, Cp.FaultAt, LastLog);
        CHECK(!Status);
        ++Executed;
    }
}

static int
OpMap(void *Context, RDRM_BO *Bo, u64 *Address)
{
    (void)Context;
    if (Bo->Gtt)
        CHECK(Bo->Backing && Bo->Offset - RDRM_GTT_OFFSET + Bo->Size <= GTT_BYTES);
    else
        CHECK(Bo->Offset >= HEAP_OFF && Bo->Offset + Bo->Size <= (GttOn ? VRAM_BYTES - GTT_BYTES : VRAM_BYTES));
    if (MapFails)
        return 0;
    ++Maps;
    *Address = Bo->Gtt ? (u64)(uintptr_t)Bo->Backing : (u64)(uintptr_t)((char *)Vram + Bo->Offset);
    return 1;
}

static void
OpUnmap(void *Context, RDRM_BO *Bo)
{
    (void)Context;
    CHECK(Bo->Address == (Bo->Gtt ? (u64)(uintptr_t)Bo->Backing : (u64)(uintptr_t)((char *)Vram + Bo->Offset)));
    ++Unmaps;
}

/* The pages of a GTT buffer: its slice of the top half, zeroed. */
static int
OpGttBind(void *Context, RDRM_BO *Bo, u64 Address)
{
    (void)Context;
    CHECK(GttOn && !Bo->Gtt && !Bo->Backing && Bo->Offset >= RDRM_GTT_OFFSET);
    CHECK(Address == GTT_VA + (Bo->Offset - RDRM_GTT_OFFSET) && Address % 4096 == 0);
    CHECK(Address + Bo->Size <= GTT_VA + GTT_BYTES);
    if (GttBindFails)
    {
        --GttBindFails;
        return 0;
    }
    Bo->Backing = (char *)Vram + (Address - VRAM_VA);
    memset(Bo->Backing, 0, Bo->Size);
    ++GttBinds;
    return 1;
}

/* The GPU is done with it: poison the pages so a late use shows. */
static void
OpGttUnbind(void *Context, RDRM_BO *Bo)
{
    (void)Context;
    CHECK(Bo->Gtt && Bo->Backing == (char *)Vram + (GTT_VA - VRAM_VA) + (Bo->Offset - RDRM_GTT_OFFSET));
    CHECK(!Bo->Address);
    CHECK(!Bo->Fenced || Dev.Lost || (int)(Bo->Fence - Dev.Signaled) <= 0);
    memset(Bo->Backing, 0xcc, Bo->Size);
    ++GttUnbinds;
}

/* The GPU address of a buffer, as the GART places it. */
static u64
GpuOf(const RDRM_BO *Bo)
{
    return Bo->Gtt ? GTT_VA + (Bo->Offset - RDRM_GTT_OFFSET) : VRAM_VA + Bo->Offset;
}

static u32
OpFence(void *Context)
{
    (void)Context;
    GpuStep();
    return RadeonArubaCpFence(&Ring);
}

static int
OpSubmit(void *Context, u32 Slot, const u32 *Ib, u32 Dwords, u32 Sequence)
{
    (void)Context;
    return RadeonArubaCpSubmit(&Ring, Slot, Ib, Dwords, Sequence);
}

static int
OpHalt(void *Context)
{
    (void)Context;
    return RadeonArubaCpHalt(&Ring);
}

static void
OpFlush(void *Context)
{
    (void)Context;
    RadeonArubaCpFlush(&Ring);
}

static u64
OpNow(void *Context)
{
    (void)Context;
    return Clock;
}

static void
OpPause(void *Context, u32 Us)
{
    (void)Context;
    ++Pauses;
    Clock += Us;
}

static void *
OpAlloc(void *Context, u64 Bytes)
{
    (void)Context;
    if (AllocFails)
    {
        --AllocFails; /* fail this many calls */
        return NULL;
    }
    return malloc(Bytes);
}

static void
OpFree(void *Context, void *Pointer)
{
    (void)Context;
    free(Pointer);
}

/* The screen PRESENT copies to: 64 x 48 pixels, rows of 80. */
#define SCREEN_W 64
#define SCREEN_H 48
#define SCREEN_PITCH 80
static u32 Screen[SCREEN_H * SCREEN_PITCH];
static int PresentResult;
static unsigned Presents;

static int
OpPresent(void *Context, u64 Source, const RDRM_PRESENT *P, const RDRM_RECT *Rects)
{
    u32 i;
    int x, y;
    (void)Context;
    ++Presents;
    /* The GPU must be done with the buffer. */
    CHECK(Dev.Signaled == Dev.Emitted);
    CHECK(Source >= VRAM_VA + HEAP_OFF && Source < VRAM_VA + VRAM_BYTES);
    if (PresentResult)
        return PresentResult;
    for (i = 0; i < P->Count; ++i)
    {
        CHECK(Rects[i].Left >= 0 && Rects[i].Top >= 0 && Rects[i].Right <= SCREEN_W &&
              Rects[i].Bottom <= SCREEN_H);
        for (y = Rects[i].Top; y < Rects[i].Bottom; ++y)
            for (x = Rects[i].Left; x < Rects[i].Right; ++x)
            {
                u64 At = Source - VRAM_VA + (u64)(y - P->Y) * P->Pitch + 4ull * (x - P->X);
                CHECK(At + 4 <= VRAM_BYTES);
                Screen[y * SCREEN_PITCH + x] = Vram[At / 4];
            }
    }
    return 0;
}

static const RDRM_OPS Ops = {
    OpMap, OpUnmap, OpFence, OpSubmit, OpHalt, OpFlush, OpNow, OpPause, OpAlloc, OpFree, OpPresent,
    OpGttBind, OpGttUnbind
};

/* A GPU that finishes everything at once and runs nothing: for streams
 * the CP model does not know, judged by the checker alone. */
static u32 NoGpuSequence;

static u32
NoGpuFence(void *Context)
{
    (void)Context;
    return NoGpuSequence;
}

static int
NoGpuSubmit(void *Context, u32 Slot, const u32 *Ib, u32 Dwords, u32 Sequence)
{
    (void)Context;
    (void)Slot;
    (void)Ib;
    (void)Dwords;
    NoGpuSequence = Sequence;
    return 1;
}

static const RDRM_OPS NoGpuOps = {
    OpMap, OpUnmap, NoGpuFence, NoGpuSubmit, OpHalt, OpFlush, OpNow, OpPause, OpAlloc, OpFree, NULL, NULL, NULL
};

static const RDRM_CONFIG Aruba = {
    .DeviceId = 0x990d, .Family = CHIP_ARUBA,
    .GbAddrConfig = 0x12010001, .BackendMap = 0x10,
    .Backends = 2, .TilePipes = 2, .Simds = 4, .PipesPerSimd = 4, .ShaderEngines = 1,
    .CrystalKHz = 100000, .MaxSclkKHz = 497000, .Igp = 1,
};

/* The address oracle: what each relocation in the stream under test
 * must have turned into. Independent of evergreen_cs.c. */
typedef struct
{
    u32 Ib[RDRM_MAX_IB_DWORDS];  /* the stream as sent */
    u32 Handles[64];             /* GEM handle per relocation */
    unsigned Count, Dwords;
} ORACLE_SLOT;
static ORACLE_SLOT OracleSlot[RDRM_IB_SLOTS];
static const u32 *OracleIb, *OracleHandles;
static unsigned OracleCount, OracleDwords, OraclePatched, OracleDraws;

/* Record what the next submission sends; the GPU may run it after the
 * caller changed its copy, and several may be queued. */
static void
OracleArm(const u32 *Ib, u32 Dwords, const u32 *Handles, unsigned Count)
{
    ORACLE_SLOT *O = &OracleSlot[Dev.NextSlot];
    CHECK(Dwords <= RDRM_MAX_IB_DWORDS && Count <= 64);
    memcpy(O->Ib, Ib, 4u * Dwords);
    memcpy(O->Handles, Handles, 4u * Count);
    O->Count = Count;
    O->Dwords = Dwords;
}

static RDRM_BO *
OracleBo(unsigned Reloc)
{
    RDRM_BO *Bo;
    for (Bo = Dev.Bos; Bo; Bo = Bo->Next)
        if (Bo->Handle == OracleHandles[Reloc]) /* closed while busy too */
            return Bo;
    return NULL;
}

/* Every dword the checker changed must be a relocated address inside a
 * buffer the packet's relocations name: either a 256-byte aligned base
 * (value += gpu >> 8) or a 40-bit byte address split low/high. */
static int
OracleHook(PM4_CP *Model, ULONG Op, const ULONG *P, ULONG N, int Ib)
{
    ULONG At, i, Changed = 0, Relocs[8], R = 0, Next, Skip = ~0u;
    (void)Model;
    if (!Ib)
        return PM4_OPCODE;
    {
        const ULONG *First = Vram + IB_OFF / 4;
        ULONG Offset = (ULONG)(P - First) - 1, Slot = Offset / SLOT_DWORDS;
        CHECK(P > First && Slot < RDRM_IB_SLOTS);
        OracleIb = OracleSlot[Slot].Ib;
        OracleHandles = OracleSlot[Slot].Handles;
        OracleCount = OracleSlot[Slot].Count;
        OracleDwords = OracleSlot[Slot].Dwords;
        At = Offset % SLOT_DWORDS;
    }
    CHECK(At + 1 + N <= OracleDwords);
    CHECK((OracleIb[At] & 0xffff00ffu) == (P[-1] & 0xffff00ffu) || OracleIb[At] == P[-1]);
    /* The relocations are the NOP packets that follow. */
    for (Next = At + 1 + N; Next + 1 < OracleDwords && OracleIb[Next] == 0xc0001000u; Next += 2)
    {
        CHECK(R < 8);
        CHECK(OracleIb[Next + 1] % 4 == 0 && OracleIb[Next + 1] / 4 < OracleCount);
        Relocs[R++] = OracleIb[Next + 1] / 4;
    }
    for (i = 0; i < N; ++i)
    {
        ULONG Old = OracleIb[At + 1 + i], New = P[i], k;
        int Ok = 0;
        if (i == Skip || Old == New)
            continue;
        /* A vertex buffer's size clamped to its BO. */
        if (Op == 0x6d && i > 0 && (i - 1) % 8 == 1 && (P[i + 6] >> 30) == 3 && New < Old)
            continue;
        /* evergreen_cs_handle_reg forces 8x8 HTILE: not an address. */
        if (Op == 0x69 && i > 0 && 0x28000 + 4 * (P[0] + i - 1) == 0x28abc && New == (Old | 3))
            continue;
        ++Changed;
        for (k = 0; k < R && !Ok; ++k)
        {
            RDRM_BO *Bo = OracleBo(Relocs[k]);
            CHECK(Bo);
            ULONGLONG Gpu = GpuOf(Bo);
            if (New - Old == (ULONG)(Gpu >> 8))
            {
                ULONGLONG Address = (ULONGLONG)New << 8;
                Ok = Address >= Gpu && Address < Gpu + Bo->Size;
            }
            else
            {
                /* The high byte follows, or (vertex buffer resources)
                 * skips the size dword. */
                ULONG Hi;
                for (Hi = i + 1; Hi <= i + 2 && Hi < N && !Ok; ++Hi)
                {
                    ULONGLONG Was = Old | ((ULONGLONG)(OracleIb[At + 1 + Hi] & 0xff) << 32);
                    ULONGLONG Is = New | ((ULONGLONG)(P[Hi] & 0xff) << 32);
                    if (Is - Was == Gpu && Is >= Gpu && Is < Gpu + Bo->Size &&
                        (P[Hi] & ~0xffu) == (OracleIb[At + 1 + Hi] & ~0xffu) &&
                        (Hi == i + 1 || P[i + 1] == OracleIb[At + 2 + i] || Op == 0x6d))
                    {
                        Ok = 1;
                        Skip = Hi;
                    }
                }
            }
        }
        if (!Ok)
            fprintf(stderr, "oracle: op %02x dword %u of packet at %u: %08x -> %08x\n",
                    Op, i, At, Old, New);
        CHECK(Ok);
    }
    OraclePatched += Changed;
    switch (Op)
    {
    case 0x10: /* NOP: the relocation marker itself is left alone */
        return PM4_OK;
    case 0x2b: case 0x2d: /* DRAW_INDEX, DRAW_INDEX_AUTO */
        ++OracleDraws;
        return PM4_OK;
    case 0x28: case 0x2a: case 0x2f: case 0x41: case 0x46: case 0x6a: case 0x6b:
    case 0x6c: case 0x6d: case 0x6e: case 0x6f:
        return PM4_OK; /* framed; addresses checked above */
    default:
        return PM4_OPCODE;
    }
}

static void
Fresh(void)
{
    if (Dev.Ops)
    {
        RDRM_BO *Bo = Dev.Bos, *Next;
        for (; Bo; Bo = Next)
        {
            Next = Bo->Next;
            free(Bo);
        }
    }
    memset(Vram, 0, VRAM_BYTES);
    memset(Regs, 0, sizeof(Regs));
    memset(&Cp, 0, sizeof(Cp));
    Cp.Regs = Regs;
    Cp.Mem = Vram;
    Cp.Base = VRAM_VA;
    Cp.Bytes = VRAM_BYTES;
    Cp.Hook = OracleHook;
    /* As the CP0 probe leaves it: ring 0 running, 4096 dwords, at the
     * dword the probe stopped at. */
    Regs[PM4_RB0_BASE / 4] = (ULONG)((VRAM_VA + RING_OFF) >> 8);
    Regs[PM4_RB0_CNTL / 4] = 11 | (9 << 8);
    Regs[PM4_RB0_RPTR_ADDR / 4] = (ULONG)(VRAM_VA + FENCE_OFF + 256);
    Regs[PM4_RB0_RPTR_ADDR_HI / 4] = (ULONG)((VRAM_VA + FENCE_OFF + 256) >> 32);
    Regs[PM4_RB0_RPTR / 4] = Regs[PM4_RB0_WPTR / 4] = 4000;
    memset(&Ring, 0, sizeof(Ring));
    Ring.Regs = Regs;
    Ring.Ring = Vram + RING_OFF / 4;
    Ring.Fence = Vram + FENCE_OFF / 4;
    Ring.Ib = Vram + IB_OFF / 4;
    Ring.RingVa = VRAM_VA + RING_OFF;
    Ring.FenceVa = VRAM_VA + FENCE_OFF;
    Ring.IbVa = VRAM_VA + IB_OFF;
    Ring.Size = 4096;
    Ring.Slots = RDRM_IB_SLOTS;
    Ring.SlotDwords = SLOT_DWORDS;
    Ring.Wptr = 4000;
    Ring.Running = 1;
    GpuMode = GPU_RUN;
    Halted = MapFails = AllocFails = 0;
    HaltWorks = WptrSticks = 1;
    Clock = 1000;
    RdrmInit(&Dev, &Ops, NULL, &Aruba, VRAM_VA, HEAP_OFF, GttOn ? VRAM_BYTES - GTT_BYTES : VRAM_BYTES, 1);
    if (GttOn)
        RdrmEnableGtt(&Dev, GTT_VA, GTT_BYTES);
    GttBinds = GttUnbinds = 0;
    GttBindFails = 0;
}

/* One request through the escape format. */
static unsigned char Message[RDRM_MAX_REQUEST + 256];
static int Stale = 0xa5;

static int
Request(unsigned long long Owner, u32 Command, void *Payload, u32 Size, u32 ReplySize)
{
    RDRM_HEADER H = {RDRM_PROTOCOL, Command, Size, 12345};
    u32 Out;
    memset(Message, Stale, sizeof(Message)); /* stale bytes must not leak back */
    memcpy(Message, &H, sizeof(H));
    memcpy(Message + sizeof(H), Payload, Size);
    Out = RdrmRequest(&Dev, Owner, Message, sizeof(H) + Size, sizeof(Message));
    CHECK(Out >= sizeof(H));
    memcpy(&H, Message, sizeof(H));
    CHECK(H.Protocol == RDRM_PROTOCOL && H.Command == Command && Out == sizeof(H) + H.Size);
    if (ReplySize)
    {
        CHECK(H.Size == ReplySize);
        memcpy(Payload, Message + sizeof(H), ReplySize);
    }
    return H.Result;
}

static u32
Create(unsigned long long Owner, u64 Size, u64 Align, u32 Domain)
{
    RDRM_GEM_CREATE C = {Size, Align, 0, Domain, 0, 0};
    CHECK(Request(Owner, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == 0);
    CHECK(C.Handle && C.Size >= Size && C.Size % 4096 == 0);
    return C.Handle;
}

static int
Gem(unsigned long long Owner, u32 Command, u32 Handle, u32 Value, u32 Extra)
{
    RDRM_GEM_ARGS A = {Handle, Value, Extra, 0};
    return Request(Owner, Command, &A, sizeof(A), sizeof(A));
}

static RDRM_BO *
Find(u32 Handle)
{
    RDRM_BO *Bo;
    for (Bo = Dev.Bos; Bo; Bo = Bo->Next)
        if (Bo->Handle == Handle)
            return Bo;
    return NULL;
}

static u64
Info(u32 Request_, u64 In, int *Result)
{
    RDRM_INFO I = {Request_, 0, In};
    *Result = Request(1, RDRM_CMD_INFO, &I, sizeof(I), sizeof(I));
    return I.Value;
}

/* Build a CS request: IB, relocations, flags. */
static u32 CsWords[RDRM_MAX_REQUEST / 4];

static int
Submit(unsigned long long Owner, const u32 *Ib, u32 Dwords, const u32 *Relocs, u32 RelocDwords,
       const u32 *Flags, u32 FlagDwords, u64 *Sequence)
{
    RDRM_CS *Cs = (RDRM_CS *)CsWords;
    RDRM_CS_CHUNK *Chunk = (RDRM_CS_CHUNK *)(Cs + 1);
    u32 *Data, n = 0;
    int r;
    Chunk[n].Id = RADEON_CHUNK_ID_IB;
    Chunk[n++].Dwords = Dwords;
    if (Relocs)
    {
        Chunk[n].Id = RADEON_CHUNK_ID_RELOCS;
        Chunk[n++].Dwords = RelocDwords;
    }
    if (Flags)
    {
        Chunk[n].Id = RADEON_CHUNK_ID_FLAGS;
        Chunk[n++].Dwords = FlagDwords;
    }
    Cs->Chunks = n;
    Cs->Reserved = 0;
    Data = (u32 *)(Chunk + n);
    memcpy(Data, Ib, 4u * Dwords);
    Data += Dwords;
    if (Relocs)
    {
        memcpy(Data, Relocs, 4u * RelocDwords);
        Data += RelocDwords;
    }
    if (Flags)
    {
        memcpy(Data, Flags, 4u * FlagDwords);
        Data += FlagDwords;
    }
    r = Request(Owner, RDRM_CMD_CS, CsWords, (u32)((char *)Data - (char *)CsWords),
                sizeof(RDRM_CS_REPLY));
    if (Sequence)
        *Sequence = ((RDRM_CS_REPLY *)CsWords)->Sequence;
    return r;
}

/* Buffers for a captured stream, created as Mesa created them. */
typedef struct
{
    u32 Handle[64];
    u32 Relocs[64 * 4];
} STREAM_BOS;

static void
StreamBuffers(const ARUBA_STREAM *S, unsigned long long Owner, STREAM_BOS *B)
{
    unsigned i, j;
    CHECK(S->Count <= 64);
    for (i = 0; i < S->Count; ++i)
    {
        const ARUBA_STREAM_RELOC *R = &S->Relocs[i];
        for (j = 0; j < i && S->Relocs[j].Handle != R->Handle; ++j)
            ;
        if (j < i)
            B->Handle[i] = B->Handle[j];
        else
        {
            B->Handle[i] = Create(Owner, R->Size, 4096, R->Domain);
            if (R->Tiling || R->Pitch)
                CHECK(Gem(Owner, RDRM_CMD_GEM_SET_TILING, B->Handle[i], R->Tiling, R->Pitch) == 0);
        }
        B->Relocs[4 * i] = B->Handle[i];
        B->Relocs[4 * i + 1] = R->Read;
        B->Relocs[4 * i + 2] = R->Write;
        B->Relocs[4 * i + 3] = R->Flags;
    }
}

static void
StreamFree(const ARUBA_STREAM *S, unsigned long long Owner, STREAM_BOS *B)
{
    unsigned i, j;
    for (i = 0; i < S->Count; ++i)
    {
        for (j = 0; j < i && B->Handle[j] != B->Handle[i]; ++j)
            ;
        if (j == i)
            CHECK(Gem(Owner, RDRM_CMD_GEM_CLOSE, B->Handle[i], 0, 0) == 0);
    }
}

static int
Replay(const ARUBA_STREAM *S, const u32 *Ib, unsigned long long Owner, STREAM_BOS *B, u64 *Sequence)
{
    OracleArm(Ib ? Ib : S->Ib, S->Dwords, B->Handle, S->Count);
    return Submit(Owner, Ib ? Ib : S->Ib, S->Dwords, B->Relocs, 4 * S->Count,
                  S->Flags, S->FlagCount, Sequence);
}

static void
InfoTests(void)
{
    static const struct { u32 Request; u64 In, Value; int Result; } Want[] = {
        /* Linux radeon_info_ioctl on ARUBA 990D after cayman_gpu_init */
        {RADEON_INFO_DEVICE_ID, 0, 0x990d, 0},
        {RADEON_INFO_NUM_BACKENDS, 0, 2, 0},
        {RADEON_INFO_NUM_TILE_PIPES, 0, 2, 0},
        {RADEON_INFO_TILING_CONFIG, 0, 0x1011, 0},  /* 2 pipes, 8 banks, 256 B, 2 KiB rows */
        {RADEON_INFO_BACKEND_MAP, 0, 0x10, 0},
        {RADEON_INFO_MAX_PIPES, 0, 4, 0},
        {RADEON_INFO_MAX_SE, 0, 1, 0},
        {RADEON_INFO_ACTIVE_CU_COUNT, 0, 4, 0},
        {RADEON_INFO_CLOCK_CRYSTAL_FREQ, 0, 100000, 0},
        {RADEON_INFO_ACCEL_WORKING2, 0, 1, 0},
        {RADEON_INFO_RING_WORKING, RADEON_CS_RING_GFX, 1, 0},
        {RADEON_INFO_RING_WORKING, RADEON_CS_RING_COMPUTE, 1, 0},
        {RADEON_INFO_RING_WORKING, RADEON_CS_RING_DMA, 0, 0},
        {RADEON_INFO_RING_WORKING, RADEON_CS_RING_UVD, 0, 0},
        {RADEON_INFO_RING_WORKING, 9, 0, -RDRM_EINVAL},
        {RADEON_INFO_WANT_HYPERZ, 1, 0, 0},
        {RADEON_INFO_WANT_HYPERZ, 2, 0, -RDRM_EINVAL},
        {RADEON_INFO_WANT_CMASK, 1, 0, 0},
        {RADEON_INFO_VA_START, 0, 0, -RDRM_EINVAL},
        {RADEON_INFO_IB_VM_MAX_SIZE, 0, 0, -RDRM_EINVAL},
        {RADEON_INFO_MAX_SH_PER_SE, 0, 0, -RDRM_EINVAL},
        {RADEON_INFO_SI_TILE_MODE_ARRAY, 0, 0, -RDRM_EINVAL},
        {RADEON_INFO_GPU_RESET_COUNTER, 0, 0, 0},
        {RADEON_INFO_NUM_GB_PIPES, 0, 0, 0},
        {RADEON_INFO_VA_UNMAP_WORKING, 0, 1, 0},
        {RADEON_INFO_FUSION_GART_WORKING, 0, 1, 0},
        {RADEON_INFO_FASTFB_WORKING, 0, 0, 0},
        {RADEON_INFO_SI_CP_DMA_COMPUTE, 0, 1, 0},
        {RADEON_INFO_MAX_SCLK, 0, 497000, 0},
        {RADEON_INFO_VCE_FW_VERSION, 0, 0, 0},
        {RADEON_INFO_VCE_FB_VERSION, 0, 0, 0},
        {RADEON_INFO_NUM_BYTES_MOVED, 0, 0, 0},
        {RADEON_INFO_GTT_USAGE, 0, 0, 0},
        {RADEON_INFO_VRAM_USAGE, 0, 0, 0},
        {RADEON_INFO_CURRENT_GPU_TEMP, 0, 0, 0},
        {RADEON_INFO_CURRENT_GPU_SCLK, 0, 497, 0},
        {RADEON_INFO_CURRENT_GPU_MCLK, 0, 0, 0},
        {0x7f, 0, 0, -RDRM_EINVAL},
    };
    RDRM_VERSION V;
    RDRM_GEM_INFO G;
    unsigned i;
    int r;
    Fresh();
    for (i = 0; i < sizeof(Want) / sizeof(Want[0]); ++i)
    {
        u64 Value = Info(Want[i].Request, Want[i].In, &r);
        CHECK(r == Want[i].Result);
        if (!r)
            CHECK(Value == Want[i].Value);
    }
    memset(&V, 0xa5, sizeof(V));
    CHECK(Request(1, RDRM_CMD_VERSION, &V, 0, sizeof(V)) == 0);
    CHECK(V.Major == 2 && V.Minor == 50 && V.Patch == 0 && !strcmp(V.Name, "radeon"));
    CHECK(Request(1, RDRM_CMD_GEM_INFO, &G, 0, sizeof(G)) == 0);
    CHECK(G.VramSize == VRAM_BYTES - HEAP_OFF && G.GartSize == G.VramSize);
    /* Mesa probes USERPTR and wants -EACCES to use it. */
    CHECK(Request(1, RDRM_CMD_GEM_USERPTR, &G, 0, 0) == -RDRM_EINVAL);
    CHECK(Request(1, RDRM_CMD_GEM_VA, &G, 0, 0) == -25);
    /* Malformed messages get no reply at all. */
    {
        RDRM_HEADER H = {RDRM_PROTOCOL + 1, RDRM_CMD_VERSION, 0, 0};
        memcpy(Message, &H, sizeof(H));
        CHECK(RdrmRequest(&Dev, 1, Message, sizeof(H), sizeof(Message)) == 0);
        H.Protocol = RDRM_PROTOCOL;
        H.Size = 4;
        memcpy(Message, &H, sizeof(H));
        CHECK(RdrmRequest(&Dev, 1, Message, sizeof(H), sizeof(Message)) == 0);
        H.Size = 0;
        memcpy(Message, &H, sizeof(H));
        CHECK(RdrmRequest(&Dev, 1, Message, sizeof(H), sizeof(H) + 8) == 0);
        CHECK(RdrmRequest(&Dev, 1, Message, sizeof(H) - 1, sizeof(Message)) == 0);
        CHECK(RdrmRequest(&Dev, 1, Message, sizeof(Message), sizeof(Message) - 8) == 0);
    }
    /* Short payloads are refused, not read past. */
    {
        RDRM_INFO I = {RADEON_INFO_DEVICE_ID, 0, 0};
        CHECK(Request(1, RDRM_CMD_INFO, &I, sizeof(I) - 1, 0) == -RDRM_EINVAL);
        CHECK(Request(1, RDRM_CMD_GEM_CREATE, &I, 8, 0) == -RDRM_EINVAL);
        CHECK(Request(1, RDRM_CMD_GEM_MMAP, &I, 8, 0) == -RDRM_EINVAL);
        CHECK(Request(1, RDRM_CMD_GEM_MUNMAP, &I, 8, 0) == -RDRM_EINVAL);
        CHECK(Request(1, RDRM_CMD_GEM_CLOSE, &I, 8, 0) == -RDRM_EINVAL);
        CHECK(Request(1, RDRM_CMD_GEM_OP, &I, 8, 0) == -RDRM_EINVAL);
    }
    puts("drm: INFO, VERSION and GEM_INFO answer as Linux does for ARUBA 990D");
}

static void
GemTests(void)
{
    RDRM_GEM_CREATE C;
    RDRM_GEM_MMAP M;
    RDRM_GEM_MUNMAP U;
    RDRM_GEM_OP O;
    RDRM_GEM_ARGS A;
    u32 a, b, c, d, h[64];
    RDRM_BO *Bo;
    unsigned i;
    Fresh();
    a = Create(1, 1, 0, RADEON_GEM_DOMAIN_VRAM);
    b = Create(1, 5000, 65536, RADEON_GEM_DOMAIN_GTT);
    c = Create(2, 4096, 0x3000, RADEON_GEM_DOMAIN_VRAM);
    CHECK(a != b && b != c && a != c);
    CHECK(Find(a)->Size == 4096 && Find(a)->Offset == HEAP_OFF);
    CHECK(Find(b)->Size == 8192 && Find(b)->Offset % 65536 == 0);
    CHECK(Find(c)->Offset % 0x4000 == 0); /* rounded up to a power of two */
    CHECK(Dev.Used == 4096 + 8192 + 4096 && Dev.Count == 3);
    /* Bad sizes, alignments and domains. */
    C = (RDRM_GEM_CREATE){0, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_EINVAL);
    C = (RDRM_GEM_CREATE){VRAM_BYTES, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_EINVAL);
    C = (RDRM_GEM_CREATE){VRAM_BYTES - HEAP_OFF - 4096, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_ENOMEM);
    C = (RDRM_GEM_CREATE){4096, 1u << 25, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_EINVAL);
    C = (RDRM_GEM_CREATE){4096, 0, 0, 0x8, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_EINVAL);
    C = (RDRM_GEM_CREATE){4096, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    CHECK(Request(0, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_EINVAL);
    CHECK(Dev.Count == 3);

    /* Another process sees none of them. */
    CHECK(Gem(2, RDRM_CMD_GEM_BUSY, a, 0, 0) == -RDRM_ENOENT);
    CHECK(Gem(2, RDRM_CMD_GEM_CLOSE, a, 0, 0) == -RDRM_ENOENT);
    CHECK(Gem(1, RDRM_CMD_GEM_WAIT_IDLE, c, 0, 0) == -RDRM_ENOENT);
    M = (RDRM_GEM_MMAP){a, 0, 0, 0, 0};
    CHECK(Request(2, RDRM_CMD_GEM_MMAP, &M, sizeof(M), sizeof(M)) == -RDRM_ENOENT);

    /* Mapping: once per buffer, the whole buffer. */
    M = (RDRM_GEM_MMAP){b, 0, 0, 8192, 0};
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, sizeof(M), sizeof(M)) == 0);
    CHECK(M.Address == (u64)(uintptr_t)((char *)Vram + Find(b)->Offset) && M.Size == 8192 && Maps == 1);
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, sizeof(M), sizeof(M)) == 0 && Maps == 1);
    M = (RDRM_GEM_MMAP){b, 0, 4096, 8193, 0};
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, sizeof(M), sizeof(M)) == -RDRM_EINVAL);
    M = (RDRM_GEM_MMAP){a, 0, 0, 0, 0};
    MapFails = 1;
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, sizeof(M), sizeof(M)) == -RDRM_ENOMEM && !Find(a)->Address);
    MapFails = 0;
    U = (RDRM_GEM_MUNMAP){b, 0, (u64)(uintptr_t)((char *)Vram + Find(b)->Offset) + 4096};
    CHECK(Request(1, RDRM_CMD_GEM_MUNMAP, &U, sizeof(U), 0) == -RDRM_EINVAL);
    U.Address -= 4096;
    CHECK(Request(2, RDRM_CMD_GEM_MUNMAP, &U, sizeof(U), 0) == -RDRM_EINVAL);
    CHECK(Request(1, RDRM_CMD_GEM_MUNMAP, &U, sizeof(U), 0) == 0 && Unmaps == 1 && !Find(b)->Address);
    CHECK(Request(1, RDRM_CMD_GEM_MUNMAP, &U, sizeof(U), 0) == -RDRM_EINVAL);

    /* Tiling: radeon_bo_set_tiling_flags limits. */
    CHECK(Gem(1, RDRM_CMD_GEM_SET_TILING, a, (8 << 8) | (4 << 12) | (2 << 16) | (6 << 24) | (6u << 28), 256) == 0);
    A = (RDRM_GEM_ARGS){a, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_GET_TILING, &A, sizeof(A), sizeof(A)) == 0);
    CHECK(A.Value == ((8 << 8) | (4 << 12) | (2 << 16) | (6 << 24) | (6u << 28)) && A.Extra == 256);
    CHECK(Gem(1, RDRM_CMD_GEM_SET_TILING, a, 3 << 8, 0) == -RDRM_EINVAL);
    CHECK(Gem(1, RDRM_CMD_GEM_SET_TILING, a, 9 << 12, 0) == -RDRM_EINVAL);
    CHECK(Gem(1, RDRM_CMD_GEM_SET_TILING, a, 6 << 16, 0) == -RDRM_EINVAL);
    CHECK(Gem(1, RDRM_CMD_GEM_SET_TILING, a, 7 << 24, 0) == -RDRM_EINVAL);
    CHECK(Gem(1, RDRM_CMD_GEM_SET_TILING, a, 7u << 28, 0) == -RDRM_EINVAL);
    CHECK(Find(a)->Pitch == 256);

    /* GEM_OP */
    O = (RDRM_GEM_OP){b, RADEON_GEM_OP_GET_INITIAL_DOMAIN, 0};
    CHECK(Request(1, RDRM_CMD_GEM_OP, &O, sizeof(O), sizeof(O)) == 0 && O.Value == RADEON_GEM_DOMAIN_GTT);
    O = (RDRM_GEM_OP){b, RADEON_GEM_OP_SET_INITIAL_DOMAIN, RADEON_GEM_DOMAIN_VRAM};
    CHECK(Request(1, RDRM_CMD_GEM_OP, &O, sizeof(O), sizeof(O)) == 0 && Find(b)->Domain == RADEON_GEM_DOMAIN_VRAM);
    O = (RDRM_GEM_OP){b, RADEON_GEM_OP_SET_INITIAL_DOMAIN, 8};
    CHECK(Request(1, RDRM_CMD_GEM_OP, &O, sizeof(O), sizeof(O)) == -RDRM_EINVAL);
    O = (RDRM_GEM_OP){b, 7, 0};
    CHECK(Request(1, RDRM_CMD_GEM_OP, &O, sizeof(O), sizeof(O)) == -RDRM_EINVAL);
    O = (RDRM_GEM_OP){c, RADEON_GEM_OP_GET_INITIAL_DOMAIN, 0};
    CHECK(Request(1, RDRM_CMD_GEM_OP, &O, sizeof(O), sizeof(O)) == -RDRM_ENOENT);

    /* Idle buffers: BUSY, WAIT_IDLE and SET_DOMAIN return at once. */
    A = (RDRM_GEM_ARGS){a, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_BUSY, &A, sizeof(A), sizeof(A)) == 0 && A.Value == RADEON_GEM_DOMAIN_VRAM);
    CHECK(Gem(1, RDRM_CMD_GEM_WAIT_IDLE, a, 0, 0) == 0);
    CHECK(Gem(1, RDRM_CMD_GEM_SET_DOMAIN, a, RADEON_GEM_DOMAIN_CPU, 0) == 0);

    /* Close frees the memory and the hole is reused. */
    M = (RDRM_GEM_MMAP){a, 0, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, sizeof(M), sizeof(M)) == 0);
    Unmaps = 0;
    CHECK(Gem(1, RDRM_CMD_GEM_CLOSE, a, 0, 0) == 0 && Unmaps == 1 && !Find(a) && Dev.Count == 2);
    CHECK(Gem(1, RDRM_CMD_GEM_CLOSE, a, 0, 0) == -RDRM_ENOENT);
    d = Create(1, 4096, 0, RADEON_GEM_DOMAIN_VRAM);
    CHECK(Find(d)->Offset == HEAP_OFF);
    /* Fill the heap, then release one owner. */
    for (i = 0; i < 64; ++i)
        h[i] = Create(3, (VRAM_BYTES - HEAP_OFF) / 128, 0, RADEON_GEM_DOMAIN_VRAM);
    C = (RDRM_GEM_CREATE){(VRAM_BYTES - HEAP_OFF) / 2, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_ENOMEM);
    for (Bo = Dev.Bos; Bo && Bo->Next; Bo = Bo->Next)
        CHECK(Bo->Offset + Bo->Size <= Bo->Next->Offset);
    RdrmRelease(&Dev, 3);
    CHECK(!Find(h[0]) && Dev.Count == 3);
    C = (RDRM_GEM_CREATE){(VRAM_BYTES - HEAP_OFF) / 2, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == 0);
    RdrmRelease(&Dev, 1);
    RdrmRelease(&Dev, 2);
    CHECK(!Dev.Bos && !Dev.Used && !Dev.Count);
    puts("drm: GEM create, map, tiling, close and per-process isolation");
}

static void
StreamTests(void)
{
    static STREAM_BOS B;
    unsigned s, Total = 0;
    u64 Seq, Last = 0;
    Fresh();
    for (s = 0; s < sizeof(ArubaStreams) / sizeof(ArubaStreams[0]); ++s)
    {
        const ARUBA_STREAM *S = &ArubaStreams[s];
        unsigned Draws = OracleDraws, Patched = OraclePatched, Ibs = Cp.Ibs;
        StreamBuffers(S, 7, &B);
        CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
        CHECK(Seq == Last + 1);
        Last = Seq;
        /* Every buffer the stream names waits for this submission. */
        CHECK(Gem(7, RDRM_CMD_GEM_WAIT_IDLE, B.Handle[0], 0, 0) == 0);
        CHECK(Cp.Ibs == Ibs + 1 && !Cp.Fault);
        CHECK(Vram[FENCE_OFF / 4] == Seq);
        CHECK(OraclePatched > Patched);
        printf("drm: %s: %u dwords, %u relocations, %u addresses relocated, %u draws\n",
               S->Name, S->Dwords, S->Count, OraclePatched - Patched, OracleDraws - Draws);
        Total += OracleDraws - Draws;
        StreamFree(S, 7, &B);
    }
    CHECK(Total >= 6 && !Dev.Bos);
    CHECK(Dev.Stats.Submitted == s && Dev.Stats.Rejected == 0);
    puts("drm: every captured Mesa stream accepted, relocated and executed");
}

/* With a GART: GTT-only buffers in the GTT, VRAM ones in VRAM, the
 * radeon_gem_object_create fallback to GTT when VRAM is full, and every
 * captured stream relocated against both. */
static void
GttTests(void)
{
    static STREAM_BOS B;
    RDRM_GEM_INFO G;
    RDRM_GEM_CREATE C;
    RDRM_GEM_MMAP M;
    RDRM_GEM_ARGS A;
    RDRM_STATS St;
    RDRM_BO *Bo;
    u32 a, b, c, d, e;
    unsigned s, InGtt = 0;
    u64 Seq;
    int r;

    GttOn = 1;
    Fresh();
    CHECK(Dev.GttBase == GTT_VA && Dev.GttSize == GTT_BYTES);
    CHECK(Request(1, RDRM_CMD_GEM_INFO, &G, 0, sizeof(G)) == 0);
    CHECK(G.GartSize == GTT_BYTES && G.VramSize == VRAM_BYTES - GTT_BYTES - HEAP_OFF &&
          G.VramVisible == G.VramSize);

    a = Create(1, 5000, 0, RADEON_GEM_DOMAIN_GTT);
    b = Create(1, 4096, 0, RADEON_GEM_DOMAIN_VRAM | RADEON_GEM_DOMAIN_GTT);
    c = Create(1, 4096, 0, RADEON_GEM_DOMAIN_CPU);
    CHECK(Find(a)->Gtt && Find(a)->Offset == RDRM_GTT_OFFSET && Find(a)->Size == 8192);
    CHECK(!Find(b)->Gtt && Find(b)->Offset == HEAP_OFF);
    CHECK(Find(c)->Gtt && Find(c)->Offset == RDRM_GTT_OFFSET + 8192);
    CHECK(GttBinds == 2 && Dev.GttUsed == 8192 + 4096 && Dev.Used == 4096 && Dev.Count == 3);
    CHECK(Info(RADEON_INFO_GTT_USAGE, 0, &r) == 8192 + 4096 && !r);
    CHECK(Info(RADEON_INFO_VRAM_USAGE, 0, &r) == 4096 && !r);
    A = (RDRM_GEM_ARGS){a, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_BUSY, &A, sizeof(A), sizeof(A)) == 0 && A.Value == RADEON_GEM_DOMAIN_GTT);
    A = (RDRM_GEM_ARGS){b, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_BUSY, &A, sizeof(A), sizeof(A)) == 0 && A.Value == RADEON_GEM_DOMAIN_VRAM);
    CHECK(Request(1, RDRM_CMD_STATS, &St, 0, sizeof(St)) == 0);
    CHECK(St.GttUsed == 8192 + 4096 && St.GttSize == GTT_BYTES && St.VramUsed == 4096);

    /* The CPU sees the pages the GPU does. */
    M = (RDRM_GEM_MMAP){a, 0, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, sizeof(M), sizeof(M)) == 0);
    CHECK(M.Address == (u64)(uintptr_t)Find(a)->Backing && M.Size == 8192);
    CHECK(Find(a)->Backing == (char *)Vram + (GTT_VA - VRAM_VA));

    /* Close gives the pages back; the GTT hole is reused. */
    CHECK(Gem(1, RDRM_CMD_GEM_CLOSE, a, 0, 0) == 0 && GttUnbinds == 1 && Unmaps && !Find(a));
    CHECK(Dev.GttUsed == 4096);
    d = Create(1, 4096, 0, RADEON_GEM_DOMAIN_GTT);
    CHECK(Find(d)->Offset == RDRM_GTT_OFFSET);

    /* A failed bind leaves nothing behind. */
    GttBindFails = 2; /* the first try and the one after reaping */
    C = (RDRM_GEM_CREATE){4096, 0, 0, RADEON_GEM_DOMAIN_GTT, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_ENOMEM);
    CHECK(Dev.GttUsed == 8192 && Dev.Count == 3);

    /* Bigger than the VRAM heap, not than the GTT: only GTT takes it. */
    C = (RDRM_GEM_CREATE){GTT_BYTES - 4096, 0, 0, RADEON_GEM_DOMAIN_GTT, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_ENOMEM);
    CHECK(Gem(1, RDRM_CMD_GEM_CLOSE, c, 0, 0) == 0 && Gem(1, RDRM_CMD_GEM_CLOSE, d, 0, 0) == 0);
    C = (RDRM_GEM_CREATE){GTT_BYTES, 0, 0, RADEON_GEM_DOMAIN_GTT, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == 0);
    e = C.Handle;
    CHECK(Find(e)->Gtt && Dev.GttUsed == GTT_BYTES);
    C = (RDRM_GEM_CREATE){GTT_BYTES + 4096, 0, 0, RADEON_GEM_DOMAIN_GTT, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_EINVAL);
    CHECK(Gem(1, RDRM_CMD_GEM_CLOSE, e, 0, 0) == 0 && !Dev.GttUsed);

    /* VRAM full: a VRAM buffer goes to GTT, as Linux retries it. */
    C = (RDRM_GEM_CREATE){VRAM_BYTES - GTT_BYTES - HEAP_OFF - 4096, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == 0 && !Find(C.Handle)->Gtt);
    e = Create(1, 65536, 0, RADEON_GEM_DOMAIN_VRAM);
    CHECK(Find(e)->Gtt && Dev.GttUsed == 65536);
    for (Bo = Dev.Bos; Bo && Bo->Next; Bo = Bo->Next)
        CHECK(Bo->Offset + Bo->Size <= Bo->Next->Offset);
    RdrmRelease(&Dev, 1);
    CHECK(!Dev.Bos && !Dev.Used && !Dev.GttUsed && GttUnbinds == GttBinds);

    /* Every captured stream, its GTT buffers behind the GART. */
    Fresh();
    for (s = 0; s < sizeof(ArubaStreams) / sizeof(ArubaStreams[0]); ++s)
    {
        const ARUBA_STREAM *S = &ArubaStreams[s];
        unsigned Patched = OraclePatched, Ibs = Cp.Ibs, i;
        StreamBuffers(S, 7, &B);
        for (i = 0; i < S->Count; ++i)
        {
            Bo = Find(B.Handle[i]);
            CHECK(Bo->Gtt == !(S->Relocs[i].Domain & RADEON_GEM_DOMAIN_VRAM));
            InGtt += Bo->Gtt;
        }
        CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
        CHECK(Gem(7, RDRM_CMD_GEM_WAIT_IDLE, B.Handle[0], 0, 0) == 0);
        CHECK(Cp.Ibs == Ibs + 1 && !Cp.Fault && Vram[FENCE_OFF / 4] == Seq);
        CHECK(OraclePatched > Patched);
        StreamFree(S, 7, &B);
    }
    CHECK(InGtt && !Dev.Bos && !Dev.GttUsed && GttUnbinds == GttBinds);
    CHECK(Dev.Stats.Rejected == 0);

    /* No GART without the ops, or once buffers exist. */
    GttOn = 0;
    Fresh();
    Create(1, 4096, 0, RADEON_GEM_DOMAIN_GTT);
    RdrmEnableGtt(&Dev, GTT_VA, GTT_BYTES);
    CHECK(!Dev.GttSize && !Find(1)->Gtt);
    RdrmRelease(&Dev, 1);
    RdrmInit(&Dev, &NoGpuOps, NULL, &Aruba, VRAM_VA, HEAP_OFF, VRAM_BYTES, 1);
    RdrmEnableGtt(&Dev, GTT_VA, GTT_BYTES);
    CHECK(!Dev.GttSize);
    Fresh();
    printf("drm: GTT: GTT-only buffers behind the GART, VRAM overflow to GTT, %u stream buffers in GTT\n",
           InGtt);
}

/* Run whatever the ring holds now, while the oracle still describes it. */
static void
Drain(void)
{
    while (Regs[PM4_RB0_RPTR / 4] != Regs[PM4_RB0_WPTR / 4])
        GpuStep();
}

/* A captured stream with one change must be refused, and nothing reaches
 * the ring. */
static u32 Crafted[RDRM_MAX_IB_DWORDS + 64];

static int
Refused(const ARUBA_STREAM *S, const u32 *Ib, u32 Dwords, const u32 *Relocs, u32 RelocDwords,
        const u32 *Flags, u32 FlagDwords, unsigned long long Owner)
{
    u32 Wptr = Regs[PM4_RB0_WPTR / 4], Emitted = Dev.Emitted;
    int r;
    (void)S;
    r = Submit(Owner, Ib, Dwords, Relocs, RelocDwords, Flags, FlagDwords, NULL);
    if (Regs[PM4_RB0_WPTR / 4] != Wptr || Dev.Emitted != Emitted)
    {
        CHECK(!r);
        return 0;
    }
    return r;
}

/* Submit a captured stream with the change C made; the buffers are
 * released again. */
static int
Craft(const ARUBA_CRAFTED *C)
{
    static STREAM_BOS B;
    static u32 Ib[RDRM_MAX_IB_DWORDS];
    const ARUBA_STREAM *S = &ArubaStreams[C->Stream];
    u32 Flags[3], Dwords, Count, Kind = C->Kind & ~CRAFT_ACCEPT;
    unsigned i, j;
    int r;
    memcpy(Ib, S->Ib, 4u * S->Dwords);
    memcpy(Flags, S->Flags, sizeof(Flags));
    for (i = 0; i < S->Count; ++i)
    {
        const ARUBA_STREAM_RELOC *R = &S->Relocs[i];
        for (j = 0; j < i && S->Relocs[j].Handle != R->Handle; ++j)
            ;
        if (j < i)
            B.Handle[i] = B.Handle[j];
        else
        {
            u32 Size = R->Size;
            if (Kind == CRAFT_BO_SIZE && S->Relocs[C->Index].Handle == R->Handle)
                Size = C->Value;
            B.Handle[i] = Create(7, Size, 4096, R->Domain);
            if (R->Tiling || R->Pitch)
                CHECK(Gem(7, RDRM_CMD_GEM_SET_TILING, B.Handle[i], R->Tiling, R->Pitch) == 0);
        }
        B.Relocs[4 * i] = B.Handle[i];
        B.Relocs[4 * i + 1] = R->Read;
        B.Relocs[4 * i + 2] = R->Write;
        B.Relocs[4 * i + 3] = R->Flags;
    }
    Dwords = S->Dwords;
    Count = S->Count;
    if (Kind == CRAFT_SNIPPET)
    {
        unsigned Id = C->Index >> 16, At = C->Index & 0xffff;
        CHECK(Id < sizeof(Snippets) / sizeof(Snippets[0]) && Count < 64);
        B.Handle[Count] = Create(7, At == 0xfffe ? C->Value : SNIP_EXTRA_BYTES, 4096, RADEON_GEM_DOMAIN_VRAM);
        B.Relocs[4 * Count] = B.Handle[Count];
        B.Relocs[4 * Count + 1] = RADEON_GEM_DOMAIN_VRAM;
        B.Relocs[4 * Count + 2] = RADEON_GEM_DOMAIN_VRAM;
        B.Relocs[4 * Count + 3] = 0;
        for (i = 0; i < Snippets[Id].Dwords; ++i)
        {
            u32 W = Snippets[Id].Words[i];
            if (W == 0xffffffffu && i && Snippets[Id].Words[i - 1] == 0xc0001000u)
                W = 4 * Count;
            Ib[Dwords + i] = W;
        }
        CHECK(At >= 0xfffe || At < Snippets[Id].Dwords);
        if (At < Snippets[Id].Dwords)
            Ib[Dwords + At] = C->Value;
        Dwords += Snippets[Id].Dwords;
        /* PACKET2 after it, so a longer count still frames */
        for (i = 0; i < 8; ++i)
            Ib[Dwords++] = 0x80000000u;
        ++Count;
    }
    if (Kind == CRAFT_IB)
        Ib[C->Index] = C->Value;
    if (Kind == CRAFT_FLAGS)
        Flags[0] = C->Value;
    OracleArm(Ib, Dwords, B.Handle, Count);
    FirstLog[0] = 0;
    r = Submit(7, Ib, Dwords, B.Relocs, 4 * Count, Flags, S->FlagCount, NULL);
    RdrmRelease(&Dev, 7);
    return r;
}

/* Index of the first packet with opcode Op (and, for register sets,
 * first register Reg). */
static unsigned
FindPacket(const ARUBA_STREAM *S, ULONG Op, ULONG Reg)
{
    unsigned i = 0;
    while (i < S->Dwords)
    {
        ULONG h = S->Ib[i];
        if (h == 0x80000000u)
        {
            ++i;
            continue;
        }
        if (((h >> 8) & 0xff) == Op && (Reg == ~0u || S->Ib[i + 1] == Reg))
            return i;
        i += 2 + ((h >> 16) & 0x3fff);
    }
    return ~0u;
}

static void
CraftedTests(void)
{
    static STREAM_BOS B;
    const ARUBA_STREAM *Tri = &ArubaStreams[0], *Gears = NULL, *Tex = NULL;
    u32 Flags[3] = {RADEON_CS_KEEP_TILING_FLAGS, 0, 0}, Relocs[64 * 4];
    unsigned s, At;
    int r;
    for (s = 0; s < sizeof(ArubaStreams) / sizeof(ArubaStreams[0]); ++s)
    {
        if (!strcmp(ArubaStreams[s].Name, "gears/cs-001.txt"))
            Gears = &ArubaStreams[s];
        if (!strcmp(ArubaStreams[s].Name, "tex/cs-000.txt"))
            Tex = &ArubaStreams[s];
    }
    CHECK(Gears && Tex && !strcmp(Tri->Name, "tri/cs-000.txt"));
    Fresh();
    StreamBuffers(Tri, 7, &B);
#define BASE() memcpy(Crafted, Tri->Ib, 4u * Tri->Dwords)
#define REFUSE(why, ...) do { r = Refused(Tri, __VA_ARGS__); \
        if (!r) { fprintf(stderr, "accepted: %s\n", why); } CHECK(r); } while (0)
#define TRI Crafted, Tri->Dwords, B.Relocs, 4 * Tri->Count, Flags, 2, 7

    /* Sanity: the unchanged stream passes, from a copy too. */
    BASE();
    CHECK(Replay(Tri, Crafted, 7, &B, NULL) == 0);
    Drain();
    /* Registers outside the allowed ranges. */
    BASE();
    Crafted[7] = 0xc0016800u; /* SET_CONFIG_REG GRBM_SOFT_RESET */
    Crafted[8] = (0x8020 - 0x8000) / 4;
    REFUSE("SET_CONFIG_REG GRBM_SOFT_RESET", TRI);
    CHECK(strstr(LastLog, "orbidden register 0x00008020"));
    BASE();
    Crafted[8] = (0xac00 - 0x8000) / 4; /* just past the config range */
    REFUSE("SET_CONFIG_REG past the range", TRI);
    BASE();
    Crafted[8] = (0x86d8 - 0x8000) / 4; /* CP_ME_CNTL */
    REFUSE("SET_CONFIG_REG CP_ME_CNTL", TRI);
    BASE();
    Crafted[7] = 0x00000000u | ((0xc100 >> 2) & 0xffff); /* PACKET0 CP_RB0_BASE */
    REFUSE("PACKET0 CP_RB0_BASE", TRI);
    BASE();
    At = FindPacket(Tri, 0x69, ~0u);
    Crafted[At + 1] = (0x29000 - 0x28000) / 4; /* past the context range */
    REFUSE("SET_CONTEXT_REG past the range", TRI);
    BASE();
    Crafted[7] = 0x40000000u; /* PACKET1 */
    REFUSE("type 1 packet", TRI);

    /* Privileged or unknown packets. */
    BASE();
    Crafted[7] = PM4_HDR(0x32, 3); /* INDIRECT_BUFFER from userspace */
    Crafted[8] = (u32)(VRAM_VA + IB_OFF);
    Crafted[9] = (u32)((VRAM_VA + IB_OFF) >> 32);
    Crafted[10] = 4;
    REFUSE("nested INDIRECT_BUFFER", TRI);
    BASE();
    Crafted[7] = PM4_HDR(0x44, 3); /* ME_INITIALIZE */
    REFUSE("ME_INITIALIZE", TRI);
    BASE();
    Crafted[7] = PM4_HDR(0x3d, 3); /* MEM_WRITE */
    REFUSE("MEM_WRITE", TRI);
    BASE();
    Crafted[7] = PM4_HDR(0x7f, 3);
    REFUSE("unknown opcode", TRI);

    /* Framing. */
    BASE();
    Crafted[Tri->Dwords - 2] = PM4_HDR(0x69, 8); /* runs past the end */
    REFUSE("packet past the end", TRI);
    REFUSE("empty IB", Crafted, 0, B.Relocs, 4 * Tri->Count, Flags, 2, 7);
    memset(Crafted, 0, sizeof(Crafted));
    for (s = 0; s < RDRM_MAX_IB_DWORDS + 1; ++s)
        Crafted[s] = 0x80000000u;
    CHECK(Submit(7, Crafted, RDRM_MAX_IB_DWORDS, NULL, 0, Flags, 2, NULL) == 0);
    Drain();
    REFUSE("IB too large", Crafted, RDRM_MAX_IB_DWORDS + 1, NULL, 0, Flags, 2, 7);

    /* Relocations. */
    BASE();
    At = FindPacket(Tri, 0x10, ~0u);
    Crafted[At + 1] = 4 * Tri->Count; /* one past the list */
    REFUSE("relocation index past the list", TRI);
    BASE();
    Crafted[At] = 0xc0001100u; /* the NOP carries two dwords: not a reloc */
    REFUSE("malformed relocation NOP", TRI);
    BASE();
    REFUSE("no relocation chunk", Crafted, Tri->Dwords, NULL, 0, Flags, 2, 7);
    REFUSE("partial relocation", Crafted, Tri->Dwords, B.Relocs, 4 * Tri->Count - 1, Flags, 2, 7);
    memcpy(Relocs, B.Relocs, sizeof(Relocs));
    Relocs[0] = 0x7777;
    CHECK(Refused(Tri, Crafted, Tri->Dwords, Relocs, 4 * Tri->Count, Flags, 2, 7) == -RDRM_ENOENT);
    /* Another process's buffers */
    CHECK(Refused(Tri, Crafted, Tri->Dwords, B.Relocs, 4 * Tri->Count, Flags, 2, 8) == -RDRM_ENOENT);
    memcpy(Relocs, B.Relocs, sizeof(Relocs));
    Relocs[1] = RADEON_GEM_DOMAIN_CPU;
    Relocs[2] = 0;
    REFUSE("CPU domain", Crafted, Tri->Dwords, Relocs, 4 * Tri->Count, Flags, 2, 7);

    /* Flags: no VM, GFX ring only, no const IB. */
    {
        u32 Vm[2] = {RADEON_CS_KEEP_TILING_FLAGS | RADEON_CS_USE_VM, 0};
        u32 Dma[2] = {RADEON_CS_KEEP_TILING_FLAGS, RADEON_CS_RING_DMA};
        u32 Compute[2] = {RADEON_CS_KEEP_TILING_FLAGS, RADEON_CS_RING_COMPUTE};
        u32 NoKeep[2] = {0, 0};
        REFUSE("RADEON_CS_USE_VM", Crafted, Tri->Dwords, B.Relocs, 4 * Tri->Count, Vm, 2, 7);
        REFUSE("no KEEP_TILING_FLAGS", Crafted, Tri->Dwords, B.Relocs, 4 * Tri->Count, NoKeep, 2, 7);
        REFUSE("DMA ring", Crafted, Tri->Dwords, B.Relocs, 4 * Tri->Count, Dma, 2, 7);
        REFUSE("empty flags", Crafted, Tri->Dwords, B.Relocs, 4 * Tri->Count, Dma, 0, 7);
        /* Linux runs COMPUTE streams on the GFX ring before SI. */
        OracleArm(Crafted, Tri->Dwords, B.Handle, Tri->Count);
        CHECK(Submit(7, Crafted, Tri->Dwords, B.Relocs, 4 * Tri->Count, Compute, 2, NULL) == 0);
        Drain();
    }

    /* Surfaces and buffers larger than the buffer they live in. */
    BASE();
    At = FindPacket(Tri, 0x69, (0x28c60 - 0x28000) / 4); /* CB_COLOR0_BASE */
    CHECK(At != ~0u);
    Crafted[At + 2] += (u32)(Tri->Relocs[0].Size >> 8); /* colour buffer moved past its BO */
    REFUSE("CB_COLOR0_BASE beyond the buffer", TRI);
    BASE();
    At = FindPacket(Tri, 0x69, (0x28c64 - 0x28000) / 4); /* CB_COLOR0_PITCH */
    if (At != ~0u)
    {
        Crafted[At + 2] = Crafted[At + 2] * 4 + 3;
        REFUSE("CB_COLOR0_PITCH beyond the buffer", TRI);
    }
    /* A vertex buffer past its BO is clamped to it, as Linux does. */
    BASE();
    At = FindPacket(Tri, 0x6d, ~0u); /* SET_RESOURCE */
    CHECK(At != ~0u && (Crafted[At + 9] >> 30) == 3 && Crafted[At + 10] == 0xc0001000u);
    Crafted[At + 3] = 0x7fffffff;
    {
        u32 Slot = Dev.NextSlot;
        RDRM_BO *Bo;
        CHECK(Replay(Tri, Crafted, 7, &B, NULL) == 0);
        Drain();
        Bo = Find(B.Handle[Crafted[At + 11] / 4]);
        CHECK(Vram[IB_OFF / 4 + Slot * SLOT_DWORDS + At + 3] == Bo->Size - Crafted[At + 2]);
    }
    BASE();
    At = FindPacket(Tri, 0x43, ~0u); /* SURFACE_SYNC */
    if (At != ~0u && Crafted[At + 5] == 0xc0001000u)
    {
        Crafted[At + 3] = 0x10000; /* 16 MiB */
        REFUSE("SURFACE_SYNC larger than its buffer", TRI);
    }
    /* Shader and constant bases (SQ_PGM_START_*, SQ_ALU_CONST_CACHE_*) are
     * relocated but not bounds-checked, as in Linux: the GPU reads them. */
#undef TRI
    StreamFree(Tri, 7, &B);

    /* Tex: a texture taller than its BO. */
    StreamBuffers(Tex, 7, &B);
    memcpy(Crafted, Tex->Ib, 4u * Tex->Dwords);
    for (At = 0; At < Tex->Dwords; At += 2 + ((Crafted[At] >> 16) & 0x3fff))
    {
        while (At < Tex->Dwords && Crafted[At] == 0x80000000u)
            ++At;
        if (((Crafted[At] >> 8) & 0xff) == 0x6d && (Crafted[At + 9] >> 30) == 2)
            break;
    }
    CHECK(At < Tex->Dwords);
    Crafted[At + 3] |= 0x3fff;
    r = Refused(Tex, Crafted, Tex->Dwords, B.Relocs, 4 * Tex->Count, Flags, 2, 7);
    if (!r)
        fprintf(stderr, "accepted: texture beyond the buffer\n");
    CHECK(r == -RDRM_EINVAL);
    StreamFree(Tex, 7, &B);

    /* Gears: DRAW_INDEX without the relocation of its index buffer. As in
     * Linux the index count itself is not checked against the buffer. */
    StreamBuffers(Gears, 7, &B);
    memcpy(Crafted, Gears->Ib, 4u * Gears->Dwords);
    At = FindPacket(Gears, 0x2b, ~0u);
    CHECK(At != ~0u);
    At += 2 + ((Crafted[At] >> 16) & 0x3fff);
    CHECK(Crafted[At] == 0xc0001000u);
    Crafted[At] = Crafted[At + 1] = 0x80000000u;
    r = Refused(Gears, Crafted, Gears->Dwords, B.Relocs, 4 * Gears->Count, Flags, 2, 7);
    CHECK(r == -RDRM_EINVAL);
    StreamFree(Gears, 7, &B);
    CHECK(Dev.Stats.Rejected == 17); /* the ones evergreen_cs_parse refused */
    puts("drm: crafted streams refused before reaching the ring");

    /* The generated cases (test_drm_fuzz.py): one each for the checks in
     * evergreen_cs.c that the hand-written cases above do not reach. */
    Fresh();
    NoGpuSequence = 0;
    RdrmInit(&Dev, &NoGpuOps, NULL, &Aruba, VRAM_VA, HEAP_OFF, VRAM_BYTES, 1);
    for (s = At = 0; s < sizeof(ArubaCrafted) / sizeof(ArubaCrafted[0]); ++s)
    {
        int Accept = !!(ArubaCrafted[s].Kind & CRAFT_ACCEPT);
        u32 Emitted = Dev.Emitted;
        if (ArubaCrafted[s].Kind == CRAFT_NONE)
            continue;
        r = Craft(&ArubaCrafted[s]);
        if ((!r) != Accept)
            fprintf(stderr, "generated case %u: %s %d %s\n", s, Accept ? "refused" : "accepted", r, FirstLog);
        CHECK((!r) == Accept && Dev.Emitted == Emitted + Accept && !Dev.Bos);
        At += Accept;
    }
    printf("drm: %u generated changed streams refused, %u accepted\n", s - At, At);

    /* No memory for the checker's state. */
    Fresh();
    ZallocFails = 1;
    {
        ARUBA_CRAFTED Plain = {0, CRAFT_FLAGS, 0, RADEON_CS_KEEP_TILING_FLAGS};
        CHECK(Craft(&Plain) == -RDRM_ENOMEM && !Dev.Emitted && !ZallocFails);
    }
#undef BASE
#undef REFUSE
}

/* Fences: busy until the GPU writes back; IB slots recycle; a GPU that
 * stops is halted after the timeout and everything fails cleanly. */
static void
FenceTests(void)
{
    static STREAM_BOS B;
    const ARUBA_STREAM *S = &ArubaStreams[0];
    unsigned i, Before;
    u64 Seq;
    Fresh();
    StreamBuffers(S, 7, &B);
    GpuMode = GPU_LAZY;
    for (i = 0; i < 3 * RDRM_IB_SLOTS; ++i)
    {
        CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
        CHECK(Seq == i + 1);
    }
    CHECK(Dev.NextSlot == 0 && !Dev.Lost);
    while (Gem(7, RDRM_CMD_GEM_WAIT_IDLE, B.Handle[0], 0, 0) == -RDRM_EBUSY)
        ;
    CHECK(Dev.Signaled == 3 * RDRM_IB_SLOTS && Cp.Ibs == 3 * RDRM_IB_SLOTS);

    /* A stalled GPU: busy, then -EDEADLK once 2 s pass without progress. */
    GpuMode = GPU_STALL;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    CHECK(Gem(7, RDRM_CMD_GEM_BUSY, B.Handle[0], 0, 0) == -RDRM_EBUSY);
    CHECK(Gem(7, RDRM_CMD_GEM_WAIT_IDLE, B.Handle[0], 0, 0) == -RDRM_EBUSY);
    /* Close while busy: the handle goes, the memory stays until idle. */
    Before = Dev.Count;
    CHECK(Gem(7, RDRM_CMD_GEM_CLOSE, B.Handle[1], 0, 0) == 0);
    CHECK(Dev.Count == Before && Find(B.Handle[1])->Closed);
    for (i = 0; i < 2000 && Gem(7, RDRM_CMD_GEM_WAIT_IDLE, B.Handle[0], 0, 0) == -RDRM_EBUSY; ++i)
        ;
    CHECK(Dev.Lost && Halted && !Dev.Stopped && Dev.ResetCounter == 1);
    CHECK(Clock < 4000000 + 1000000);
    CHECK(Gem(7, RDRM_CMD_GEM_WAIT_IDLE, B.Handle[0], 0, 0) == 0);
    {
        int r;
        CHECK(Info(RADEON_INFO_GPU_RESET_COUNTER, 0, &r) == 1 && !r);
        CHECK(Info(RADEON_INFO_RING_WORKING, RADEON_CS_RING_GFX, &r) == 0 && !r);
    }
    CHECK(Replay(S, NULL, 7, &B, &Seq) == -RDRM_EDEADLK);
    /* After the halt nothing touches memory: closed buffers are freed. */
    CHECK(!Find(B.Handle[1]));
    RdrmRelease(&Dev, 7);
    CHECK(!Dev.Bos);

    /* A CP that will not halt: its memory is never handed out again. */
    Fresh();
    StreamBuffers(S, 7, &B);
    GpuMode = GPU_STALL;
    HaltWorks = 0;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    RdrmRelease(&Dev, 7);
    CHECK(Dev.Lost && Dev.Stopped && Dev.Bos && Dev.Count && !Dev.Bos->Owner);
    Before = Dev.Count;
    RdrmRelease(&Dev, 7);
    CHECK(Dev.Count == Before);
    {
        RDRM_GEM_CREATE C = {VRAM_BYTES - HEAP_OFF - 4096, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
        CHECK(Request(8, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_ENOMEM);
    }
    /* Process exit with work in flight waits for it. */
    Fresh();
    StreamBuffers(S, 7, &B);
    GpuMode = GPU_LAZY;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    RdrmRelease(&Dev, 7);
    CHECK(!Dev.Bos && Dev.Signaled == Seq && !Dev.Lost);
    /* Quiesce for a mode change. */
    StreamBuffers(S, 7, &B);
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    CHECK(RdrmQuiesce(&Dev) && Dev.Signaled == Seq);
    CHECK(Replay(S, NULL, 7, &B, &Seq) == -RDRM_EDEADLK);
    puts("drm: fences, IB slot reuse, busy close, timeout halt and process exit");
}

/* Each guard in rdrm.c and aruba_cp.c that the tests above do not reach. */
static void
EdgeTests(void)
{
    static STREAM_BOS B;
    const ARUBA_STREAM *S = &ArubaStreams[0];
    RDRM_CS *Cs = (RDRM_CS *)CsWords;
    RDRM_CS_CHUNK *Chunk = (RDRM_CS_CHUNK *)(Cs + 1);
    RDRM_GEM_CREATE C;
    RDRM_GEM_MMAP M;
    RDRM_STATS St;
    u64 Seq, Start;
    u32 h, i, Emitted;
    int r;

    /* VRAM_USAGE is 8 bytes and counts buffers. */
    Fresh();
    Create(1, 8192, 0, RADEON_GEM_DOMAIN_VRAM);
    {
        RDRM_INFO I = {RADEON_INFO_VRAM_USAGE, 0, 0};
        CHECK(Request(1, RDRM_CMD_INFO, &I, sizeof(I), sizeof(I)) == 0 && I.Value == 8192 && I.Size == 8);
        I = (RDRM_INFO){RADEON_INFO_DEVICE_ID, 77, 0};
        CHECK(Request(1, RDRM_CMD_INFO, &I, sizeof(I), sizeof(I)) == 0 && I.Size == 4);
    }

    /* Truncated payloads that would be valid if the rest were read as
     * the zeros the buffer happens to hold. */
    Stale = 0;
    C = (RDRM_GEM_CREATE){4096, 0, 0, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, 16, 0) == -RDRM_EINVAL);
    h = Create(1, 4096, 0, RADEON_GEM_DOMAIN_VRAM);
    M = (RDRM_GEM_MMAP){h, 0, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, 8, 0) == -RDRM_EINVAL && !Find(h)->Address);
    Stale = 0xa5;
    /* MUNMAP cut before its address, with the address left in the buffer. */
    M = (RDRM_GEM_MMAP){h, 0, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, sizeof(M), sizeof(M)) == 0);
    {
        RDRM_GEM_MUNMAP U = {h, 0, M.Address};
        RDRM_HEADER H = {RDRM_PROTOCOL, RDRM_CMD_GEM_MUNMAP, 8, 0};
        memcpy(Message, &H, sizeof(H));
        memcpy(Message + sizeof(H), &U, sizeof(U));
        CHECK(RdrmRequest(&Dev, 1, Message, sizeof(H) + 8, sizeof(Message)) == sizeof(H));
        memcpy(&H, Message, sizeof(H));
        CHECK(H.Result == -RDRM_EINVAL && Find(h)->Address == M.Address);
    }
    M = (RDRM_GEM_MMAP){h, 0, 0, 0, 0};
    CHECK(Request(1, RDRM_CMD_GEM_MMAP, &M, 8, 0) == -RDRM_EINVAL);
    /* A failure is recorded for STATS. */
    CHECK(Request(1, RDRM_CMD_STATS, &St, 0, sizeof(St)) == 0);
    CHECK(St.LastError == RDRM_EINVAL && St.LastCommand == RDRM_CMD_GEM_MMAP);

    /* Handles never wrap to 0. */
    Dev.NextHandle = 0xffffffffu;
    CHECK(Create(1, 4096, 0, RADEON_GEM_DOMAIN_VRAM) == 0xffffffffu);
    CHECK(Create(1, 4096, 0, RADEON_GEM_DOMAIN_VRAM) == 3); /* 1 and 2 are in use */

    /* Allocation failures: the buffer record, the relocation list. */
    AllocFails = 2; /* the allocation and its retry after reaping */
    C = (RDRM_GEM_CREATE){4096, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
    Emitted = Dev.Count;
    CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_ENOMEM && Dev.Count == Emitted);
    RdrmRelease(&Dev, 1);
    StreamBuffers(S, 7, &B);
    AllocFails = 1;
    CHECK(Replay(S, NULL, 7, &B, NULL) == -RDRM_ENOMEM && !Dev.Emitted);

    /* Malformed CS framing: two chunks, an IB of two PACKET2 and the flags. */
    Chunk[0] = (RDRM_CS_CHUNK){RADEON_CHUNK_ID_IB, 2};
    Chunk[1] = (RDRM_CS_CHUNK){RADEON_CHUNK_ID_FLAGS, 1};
    CsWords[6] = CsWords[7] = 0x80000000u;
    CsWords[8] = RADEON_CS_KEEP_TILING_FLAGS;
    Cs->Reserved = 0;
    Cs->Chunks = 0;
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 36, 0) == -RDRM_EINVAL);
    Cs->Chunks = RDRM_MAX_CHUNKS + 1;
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 36, 0) == -RDRM_EINVAL);
    Cs->Chunks = 4; /* the chunk table runs past the request */
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 36, 0) == -RDRM_EINVAL);
    Cs->Chunks = 2;
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 7, 0) == -RDRM_EINVAL);
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 34, 0) == -RDRM_EINVAL);
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 32, 0) == -RDRM_EINVAL); /* data shorter than the chunks */
    OracleArm(CsWords + 6, 2, B.Handle, 0);
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 36, sizeof(RDRM_CS_REPLY)) == 0 && Dev.Emitted == 1);
    Drain();
    Chunk[0].Id = RADEON_CHUNK_ID_CONST_IB;
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 36, 0) == -RDRM_EINVAL);
    Chunk[0].Id = 0x77; /* unknown chunks are ignored; no IB is nothing to do */
    CHECK(Request(7, RDRM_CMD_CS, CsWords, 36, 0) == 0 && Dev.Emitted == 1 && !Dev.Lost);
    StreamFree(S, 7, &B);

    /* A long idle period is not a hang. */
    Fresh();
    StreamBuffers(S, 7, &B);
    Clock += 10 * RDRM_HANG_US;
    GpuMode = GPU_STALL;
    Start = Clock;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    CHECK(Gem(7, RDRM_CMD_GEM_BUSY, B.Handle[0], 0, 0) == -RDRM_EBUSY && !Dev.Lost);
    /* SET_DOMAIN waits only for the CPU domain. */
    CHECK(Gem(7, RDRM_CMD_GEM_SET_DOMAIN, B.Handle[0], RADEON_GEM_DOMAIN_GTT, 0) == 0);
    CHECK(Gem(7, RDRM_CMD_GEM_SET_DOMAIN, B.Handle[0], RADEON_GEM_DOMAIN_CPU, 0) == -RDRM_EBUSY);
    CHECK(Gem(7, RDRM_CMD_GEM_SET_DOMAIN, B.Handle[0], 0, RADEON_GEM_DOMAIN_CPU) == -RDRM_EBUSY);
    /* A fence value the GPU was never given is ignored. */
    Vram[FENCE_OFF / 4] = (u32)Seq + 5;
    CHECK(Gem(7, RDRM_CMD_GEM_BUSY, B.Handle[0], 0, 0) == -RDRM_EBUSY && Dev.Signaled == Seq - 1);
    Vram[FENCE_OFF / 4] = (u32)Seq - 3;
    CHECK(Gem(7, RDRM_CMD_GEM_BUSY, B.Handle[0], 0, 0) == -RDRM_EBUSY && Dev.Signaled == Seq - 1);
    /* Every IB slot busy: the next CS waits, then the hang stops it. */
    for (i = 1; i < RDRM_IB_SLOTS; ++i)
        CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    CHECK(Replay(S, NULL, 7, &B, &Seq) == -RDRM_EDEADLK && Dev.Lost && Halted);
    CHECK(Dev.ResetCounter == 1); /* halted once, nothing submitted after */
    /* 2 s after the first submission, the one that never finished */
    CHECK(Clock - Start > RDRM_HANG_US && Clock - Start < RDRM_HANG_US + 1000);
    CHECK(Gem(7, RDRM_CMD_GEM_SET_DOMAIN, B.Handle[0], RADEON_GEM_DOMAIN_CPU, 0) == 0);
    RdrmRelease(&Dev, 7);
    CHECK(!Dev.Bos);

    /* Quiesce gives up at the hang; a CP that will not halt fails it. */
    Fresh();
    StreamBuffers(S, 7, &B);
    GpuMode = GPU_STALL;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    CHECK(RdrmQuiesce(&Dev) && Dev.Lost);
    Fresh();
    StreamBuffers(S, 7, &B);
    GpuMode = GPU_STALL;
    HaltWorks = 0;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    CHECK(!RdrmQuiesce(&Dev) && Dev.Lost && Dev.Stopped);
    CHECK(strstr(LastLog, "did not halt"));
    RdrmRelease(&Dev, 7);

    /* The ring refuses a write pointer that does not stick. */
    Fresh();
    StreamBuffers(S, 7, &B);
    WptrSticks = 0;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == -RDRM_EDEADLK && Dev.Lost && Halted && !Ring.Running);
    CHECK(Dev.Emitted == 0);
    RdrmRelease(&Dev, 7);
    CHECK(!Dev.Bos);

    /* A heap that does not exist. */
    {
        RDRM_GEM_INFO G;
        RdrmInit(&Dev, &Ops, NULL, &Aruba, VRAM_VA, VRAM_BYTES, HEAP_OFF, 1);
        CHECK(Request(1, RDRM_CMD_GEM_INFO, &G, 0, sizeof(G)) == 0 && G.VramSize == 0);
        C = (RDRM_GEM_CREATE){4096, 0, 0, RADEON_GEM_DOMAIN_VRAM, 0, 0};
        CHECK(Request(1, RDRM_CMD_GEM_CREATE, &C, sizeof(C), sizeof(C)) == -RDRM_EINVAL);
        Dev.Ops = NULL;
    }
    (void)r;
    puts("drm: malformed CS, allocation failures, idle gaps, bad fences, full slots, dead WPTR");
}

static void
StatsTests(void)
{
    static STREAM_BOS B;
    RDRM_STATS St;
    u64 Seq;
    Fresh();
    StreamBuffers(&ArubaStreams[2], 5, &B);
    CHECK(Replay(&ArubaStreams[2], NULL, 5, &B, &Seq) == 0);
    Create(6, 4096, 0, RADEON_GEM_DOMAIN_VRAM);
    CHECK(Request(5, RDRM_CMD_STATS, &St, 0, sizeof(St)) == 0);
    CHECK(St.Ready && !St.Lost && St.Submitted == 1 && St.Emitted == 1 && St.Signaled == 1);
    CHECK(St.Owners == 2 && St.Buffers == Dev.Count && St.VramUsed == Dev.Used);
    CHECK(St.Dwords == ArubaStreams[2].Dwords && St.VramSize == VRAM_BYTES - HEAP_OFF);
    puts("drm: STATS counts submissions, fences and buffers");
}

/* The submission the CP model sees, word for word. */
/* Where the miniport puts the IB slots and the heap on the ASUS: a 256 MiB
 * BAR, a 32 MiB framebuffer window and firmware at 448 MiB. */
static int
Present(unsigned long long Owner, u32 Handle, u32 Pitch, u32 W, u32 H, int X, int Y,
        const RDRM_RECT *Rects, u32 Count)
{
    static u32 Words[(sizeof(RDRM_PRESENT) + (RDRM_MAX_PRESENT_RECTS + 1) * sizeof(RDRM_RECT)) / 4];
    RDRM_PRESENT *P = (RDRM_PRESENT *)Words;
    P->Handle = Handle;
    P->Pitch = Pitch;
    P->Width = W;
    P->Height = H;
    P->X = X;
    P->Y = Y;
    P->Count = Count;
    P->Reserved = 0;
    memcpy(P + 1, Rects, Count * sizeof(*Rects));
    return Request(Owner, RDRM_CMD_PRESENT, P, sizeof(*P) + Count * sizeof(*Rects), 0);
}

/* The rectangles of a PRESENT, and nothing else, show the buffer. */
static int
ScreenShows(const RDRM_BO *Bo, u32 Pitch, int X, int Y, const RDRM_RECT *Rects, u32 Count)
{
    int x, y;
    u32 i;
    for (y = 0; y < SCREEN_H; ++y)
        for (x = 0; x < SCREEN_W; ++x)
        {
            u32 Want = 0;
            for (i = 0; i < Count; ++i)
                if (x >= Rects[i].Left && x < Rects[i].Right && y >= Rects[i].Top &&
                    y < Rects[i].Bottom)
                    Want = Vram[(Bo->Offset + (u64)(y - Y) * Pitch + 4ull * (x - X)) / 4];
            if (Screen[y * SCREEN_PITCH + x] != Want)
                return 0;
        }
    return 1;
}

static void
PresentTests(void)
{
    static STREAM_BOS B;
    const ARUBA_STREAM *S = &ArubaStreams[0];
    const RDRM_RECT Two[2] = {{12, 6, 30, 10}, {20, 10, 26, 30}};
    RDRM_RECT Bad[2] = {{12, 6, 30, 10}, {20, 10, 26, 30}}, Many[RDRM_MAX_PRESENT_RECTS + 1];
    u32 Handle, Pitch = 128, i, Unique;
    RDRM_BO *Bo;
    u64 Seq;
    int r;

    Fresh();
    memset(Screen, 0, sizeof(Screen));
    Presents = 0;
    PresentResult = 0;
    /* A 24 x 32 buffer at (10, 5), rows of 32 pixels, each pixel unique. */
    Handle = Create(7, Pitch * 32, 4096, RADEON_GEM_DOMAIN_VRAM);
    Bo = Find(Handle);
    for (i = 0; i < Pitch * 32 / 4; ++i)
        Vram[Bo->Offset / 4 + i] = 0x5a000000u | i;
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Two, 2) == 0);
    CHECK(Presents == 1 && ScreenShows(Bo, Pitch, 10, 5, Two, 2));
    CHECK(Dev.Stats.Presents == 1 && Dev.Stats.PresentRects == 2);

    /* Refusals copy nothing. */
    memset(Screen, 0, sizeof(Screen));
    CHECK(Present(8, Handle, Pitch, 24, 32, 10, 5, Two, 2) == -RDRM_ENOENT);
    CHECK(Present(7, Handle + 99, Pitch, 24, 32, 10, 5, Two, 2) == -RDRM_ENOENT);
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Two, 0) == -RDRM_EINVAL);
    for (i = 0; i <= RDRM_MAX_PRESENT_RECTS; ++i)
        Many[i] = Two[0];
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Many, RDRM_MAX_PRESENT_RECTS + 1) == -RDRM_EINVAL);
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Many, RDRM_MAX_PRESENT_RECTS) == 0);
    memset(Screen, 0, sizeof(Screen));
    {
        /* Size must match Count. */
        RDRM_PRESENT P = {Handle, Pitch, 24, 32, 10, 5, 2, 0};
        CHECK(Request(7, RDRM_CMD_PRESENT, &P, sizeof(P), 0) == -RDRM_EINVAL);
        CHECK(Request(7, RDRM_CMD_PRESENT, &P, sizeof(P) - 4, 0) == -RDRM_EINVAL);
    }
    CHECK(Present(7, Handle, 0, 24, 32, 10, 5, Two, 2) == -RDRM_EINVAL);       /* pitch */
    CHECK(Present(7, Handle, 92, 24, 32, 10, 5, Two, 2) == -RDRM_EINVAL);      /* < 24 * 4 */
    CHECK(Present(7, Handle, 98, 24, 32, 10, 5, Two, 2) == -RDRM_EINVAL);      /* unaligned */
    CHECK(Present(7, Handle, Pitch, 0, 32, 10, 5, Two, 2) == -RDRM_EINVAL);
    CHECK(Present(7, Handle, Pitch, 24, 0, 10, 5, Two, 2) == -RDRM_EINVAL);
    CHECK(Present(7, Handle, Pitch, 24, 33, 10, 5, Two, 2) == -RDRM_EINVAL);   /* past the end */
    CHECK(Present(7, Handle, Pitch, 32, 32, 10, 5, Two, 2) == 0);              /* exactly fits */
    memset(Screen, 0, sizeof(Screen));
    Bad[1].Left = 9;                                                            /* left of X */
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Bad, 2) == -RDRM_EINVAL);
    Bad[1].Left = 20, Bad[1].Top = 4;                                           /* above Y */
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Bad, 2) == -RDRM_EINVAL);
    Bad[1].Top = 10, Bad[1].Right = 35;                                         /* past W */
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Bad, 2) == -RDRM_EINVAL);
    Bad[1].Right = 26, Bad[1].Bottom = 38;                                      /* past H */
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Bad, 2) == -RDRM_EINVAL);
    Bad[1].Bottom = 10;                                                         /* empty */
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Bad, 2) == -RDRM_EINVAL);
    Bad[1].Bottom = 30, Bad[1].Right = 20;                                      /* empty */
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Bad, 2) == -RDRM_EINVAL);
    Bad[1].Right = 26;
    CHECK(Present(7, Handle, Pitch, 24, 32, 0x7fffffff, 5, Bad, 2) == -RDRM_EINVAL); /* no wrap */
    CHECK(Gem(7, RDRM_CMD_GEM_SET_TILING, Handle, RADEON_TILING_MACRO, Pitch / 4) == 0);
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Two, 2) == -RDRM_EINVAL);
    CHECK(Gem(7, RDRM_CMD_GEM_SET_TILING, Handle, RADEON_TILING_MICRO, Pitch / 4) == 0);
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Two, 2) == -RDRM_EINVAL);
    CHECK(Gem(7, RDRM_CMD_GEM_SET_TILING, Handle, 0, 0) == 0);
    for (i = 0; i < SCREEN_H * SCREEN_PITCH; ++i)
        CHECK(!Screen[i]);
    /* The device's refusal is the reply, and nothing is counted. */
    PresentResult = -RDRM_EBUSY;
    Unique = Dev.Stats.Presents;
    CHECK(Present(7, Handle, Pitch, 24, 32, 10, 5, Two, 2) == -RDRM_EBUSY);
    CHECK(Dev.Stats.Presents == Unique);
    PresentResult = 0;

    /* A buffer the GPU is still writing: busy, copied once it is done. */
    StreamBuffers(S, 7, &B);
    for (i = 0; i < S->Count && (Find(B.Handle[i])->Tiling || Find(B.Handle[i])->Size < 4096); ++i)
        ;
    CHECK(i < S->Count);
    Handle = B.Handle[i];
    Bo = Find(Handle);
    GpuMode = GPU_STALL;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0 && Bo->Fenced);
    Presents = 0;
    memset(Screen, 0, sizeof(Screen));
    CHECK(Present(7, Handle, 96, 24, 16, 12, 6, Two, 1) == -RDRM_EBUSY && !Presents);
    GpuMode = GPU_RUN;
    CHECK(Present(7, Handle, 96, 24, 16, 12, 6, Two, 1) == 0 && Presents == 1);
    CHECK(ScreenShows(Bo, 96, 12, 6, Two, 1));
    /* A hung GPU: -EDEADLK. */
    GpuMode = GPU_STALL;
    CHECK(Replay(S, NULL, 7, &B, &Seq) == 0);
    for (i = 0; i < 2000 && (r = Present(7, Handle, 96, 24, 16, 12, 6, Two, 1)) == -RDRM_EBUSY; ++i)
        ;
    CHECK(Dev.Lost && Present(7, Handle, 96, 24, 16, 12, 6, Two, 1) == -RDRM_EDEADLK);
    /* A device that cannot present. */
    Fresh();
    RdrmInit(&Dev, &NoGpuOps, NULL, &Aruba, VRAM_VA, HEAP_OFF, VRAM_BYTES, 1);
    Handle = Create(7, 4096, 4096, RADEON_GEM_DOMAIN_VRAM);
    CHECK(Present(7, Handle, 96, 24, 16, 12, 6, Two, 1) == -RDRM_ENODEV);
    puts("drm: PRESENT copies a finished linear buffer and refuses everything else");
}

static void
LayoutTests(void)
{
    const ULONGLONG MB = 1 << 20, Pool = RDRM_IB_SLOTS * RDRM_MAX_IB_DWORDS * 4;
    ULONGLONG Ib = 1, Start = 2, End = 3;
    CHECK(Pool == 512 * 1024);
    CHECK(RadeonArubaCpLayout(32 * MB, 256 * MB, 448 * MB - 20 * 1024, Pool, 16 * MB, &Ib, &Start, &End));
    CHECK(Ib == 32 * MB && Start == 32 * MB + Pool && End == 256 * MB);
    /* Firmware inside the BAR ends the heap there, page aligned. */
    CHECK(RadeonArubaCpLayout(32 * MB, 256 * MB, 200 * MB - 100, Pool, 16 * MB, &Ib, &Start, &End));
    CHECK(End == 200 * MB - 4096);
    /* An unaligned window or pool rounds up, never into the window. */
    CHECK(RadeonArubaCpLayout(32 * MB - 1, 256 * MB, 448 * MB, Pool - 1, 0, &Ib, &Start, &End));
    CHECK(Ib == 32 * MB && Start == 32 * MB + Pool);
    /* Exactly the minimum fits; a page less does not and leaves the outputs. */
    CHECK(RadeonArubaCpLayout(32 * MB, 48 * MB + Pool, 448 * MB, Pool, 16 * MB, &Ib, &Start, &End));
    Ib = Start = End = 7;
    CHECK(!RadeonArubaCpLayout(32 * MB, 48 * MB + Pool - 4096, 448 * MB, Pool, 16 * MB, &Ib, &Start, &End));
    CHECK(!RadeonArubaCpLayout(32 * MB, 32 * MB, 448 * MB, Pool, 0, &Ib, &Start, &End));
    CHECK(!RadeonArubaCpLayout(32 * MB, 256 * MB, 16 * MB, Pool, 0, &Ib, &Start, &End));
    CHECK(Ib == 7 && Start == 7 && End == 7);
    puts("drm: IB pool and heap layout past the window, below BAR end and firmware");
}

static void
RingTests(void)
{
    static const ULONG Ib[8] = {0xc0016800u, 0x140, 0xdeadbeef, 0x80000000u,
                                0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
    ULONG i, Start;
    Fresh();
    Cp.Hook = NULL;
    Start = Ring.Wptr;
    CHECK(RadeonArubaCpSubmit(&Ring, 3, Ib, 8, 0x1234));
    CHECK(Ring.Wptr == ((Start + ARUBA_CP_SUBMIT_DWORDS) & 4095) && Regs[PM4_RB0_WPTR / 4] == Ring.Wptr);
    CHECK(Flushes >= 1);
    for (i = 0; i < 8; ++i)
        CHECK(Vram[IB_OFF / 4 + 3 * SLOT_DWORDS + i] == Ib[i]);
    /* The emitted words, across the wrap at 4096. */
    {
        static const ULONG Want[22] = {
            0xc0001800u, 1, 0xc0023200u, 0, 0, 8,
            0xc0034300u, 0x88900000u, ~0u, 0, 10, 0xc0034300u, 0x88900000u, ~0u, 0, 10,
            0xc0044700u, 0x514, 0, 0, 0x1234, 0};
        ULONGLONG Va = VRAM_VA + IB_OFF + 3ull * 4 * SLOT_DWORDS;
        for (i = 0; i < 22; ++i)
        {
            ULONG W = Vram[RING_OFF / 4 + ((Start + i) & 4095)], E = Want[i];
            if (i == 3) E = (ULONG)Va;
            if (i == 4) E = (ULONG)(Va >> 32);
            if (i == 18) E = (ULONG)(VRAM_VA + FENCE_OFF);
            if (i == 19) E = (ULONG)((VRAM_VA + FENCE_OFF) >> 32) | (1u << 29);
            CHECK(W == E);
        }
        for (; i < ARUBA_CP_SUBMIT_DWORDS; ++i)
            CHECK(Vram[RING_OFF / 4 + ((Start + i) & 4095)] == 0x80000000u);
    }
    GpuStep();
    CHECK(RadeonArubaCpFence(&Ring) == 0x1234 && !Cp.Fault && Cp.Eops == 1 && Cp.Ibs == 1);
    CHECK(Regs[(0x8000 + 4 * 0x140) / 4] == 0xdeadbeef);
    /* A fence alone (aruba_gating.c's ring test): the fence part of the
     * submission, padded the same way. */
    Start = Ring.Wptr;
    CHECK(RadeonArubaCpPing(&Ring, 0x1235));
    CHECK(Ring.Wptr == ((Start + ARUBA_CP_SUBMIT_DWORDS) & 4095) && Regs[PM4_RB0_WPTR / 4] == Ring.Wptr);
    {
        static const ULONG Want[11] = {0xc0034300u, 0x88900000u, ~0u, 0, 10,
                                       0xc0044700u, 0x514, 0, 0, 0x1235, 0};
        for (i = 0; i < 11; ++i)
        {
            ULONG W = Vram[RING_OFF / 4 + ((Start + i) & 4095)], E = Want[i];
            if (i == 7) E = (ULONG)(VRAM_VA + FENCE_OFF);
            if (i == 8) E = (ULONG)((VRAM_VA + FENCE_OFF) >> 32) | (1u << 29);
            CHECK(W == E);
        }
        for (; i < ARUBA_CP_SUBMIT_DWORDS; ++i)
            CHECK(Vram[RING_OFF / 4 + ((Start + i) & 4095)] == 0x80000000u);
    }
    GpuStep();
    CHECK(RadeonArubaCpFence(&Ring) == 0x1235 && !Cp.Fault && Cp.Eops == 2 && Cp.Ibs == 1);
    /* Refusals: a bad slot, an oversized IB, a full ring, a stopped ring. */
    CHECK(!RadeonArubaCpSubmit(&Ring, RDRM_IB_SLOTS, Ib, 8, 1));
    CHECK(!RadeonArubaCpSubmit(&Ring, 0, Ib, SLOT_DWORDS + 1, 1));
    CHECK(!RadeonArubaCpSubmit(&Ring, 0, Ib, 0, 1));
    Regs[PM4_RB0_RPTR / 4] = (Ring.Wptr + 16) & 4095;
    CHECK(!RadeonArubaCpSubmit(&Ring, 0, Ib, 8, 1) && !RadeonArubaCpPing(&Ring, 1));
    Regs[PM4_RB0_RPTR / 4] = Ring.Wptr;
    Ring.Running = 0;
    CHECK(!RadeonArubaCpSubmit(&Ring, 0, Ib, 8, 1) && !RadeonArubaCpPing(&Ring, 1));
    /* Halt: ME halted, blocks reset, idle. */
    Ring.Running = 1;
    Regs[0x8010 / 4] = PM4_GUI_ACTIVE;
    CHECK(RadeonArubaCpHalt(&Ring) && !Ring.Running && Regs[0x86d8 / 4] == 0x14000000u);
    CHECK(Regs[0x8020 / 4] == 0 && !(Regs[0x8010 / 4] & PM4_GUI_ACTIVE));
    puts("drm: CP0 submission emits cayman_ring_ib_execute and the fence, a ping the fence alone");
}

#ifndef TEST_DRM_NO_MAIN
int
main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    Vram = calloc(1, VRAM_BYTES);
    CHECK(Vram);
    Pm4Tests();
    LayoutTests();
    RingTests();
    InfoTests();
    GemTests();
    StreamTests();
    GttTests();
    CraftedTests();
    FenceTests();
    EdgeTests();
    StatsTests();
    PresentTests();
    puts("drm: PASS");
    return 0;
}
#endif
