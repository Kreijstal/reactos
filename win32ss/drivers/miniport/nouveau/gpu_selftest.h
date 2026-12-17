/* SPDX-License-Identifier: GPL-2.0-or-later
 * GF114 engine self-test: PFIFO, PGRAPH (nouveau's fuc), M2MF and a 3D
 * clear on a private kernel channel, checked by reading VRAM back.
 */
#pragma once
#include "nvkm/nvkm_glue.h"

#if defined(__GNUC__)
#define NV_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define NV_PRINTF(a, b)
#endif

typedef void (*NV_LOG_FN)(void *Ctx, const char *Fmt, ...) NV_PRINTF(2, 3);

/* Stages, in order; the log names the first that failed. */
typedef enum
{
    NvStageInit = 1, NvStageChannel, NvStageFence, NvStageObjects, NvStageM2mf,
    NvStageClear, NvStagePass
} NV_STAGE;

/* GPU VAs of the self-test channel. */
#define NVT_GPFIFO_VA  0x00100000ull
#define NVT_GPFIFO_NR  512u
#define NVT_PUSH_VA    0x00101000ull
#define NVT_PUSH_BYTES 0x10000u
#define NVT_FENCE_VA   0x00111000ull
#define NVT_SRC_VA     0x00200000ull
#define NVT_DST_VA     0x00201000ull
#define NVT_COPY_BYTES 0x1000u
#define NVT_RT_VA      0x00210000ull
#define NVT_RT_W       64u
#define NVT_RT_H       64u
#define NVT_RT_ROWS    80u /* 16 guard rows below the cleared rectangle */
#define NVT_RT_PITCH   512u /* guard columns right of the clear */
#define NVT_GR_VA      0x01000000ull
#define NVT_GUARD      0x5a5a5a5au
#define NVT_CLEAR      0xffff00ffu /* BGRA8: R=1 G=0 B=1 A=1 */

typedef struct
{
    struct nv_gpu Gpu;
    struct nv_chan Chan;
    NV_LOG_FN Log;
    void *LogCtx;
    u64 Ring;       /* VRAM: GPFIFO, push buffer, fence page */
    u64 Copy;       /* VRAM: M2MF source and destination */
    u64 Rt;         /* VRAM: render target */
    u32 PushPos;    /* words written to the push buffer */
    u32 PushStart;  /* first word not yet submitted */
    u32 Put;        /* GPFIFO entries submitted */
    u32 Sequence;   /* last fence value submitted */
    u32 Fence;      /* last fence value read back */
    u32 WaitUsec;   /* per-fence timeout */
    NV_STAGE Stage; /* stage reached; NvStagePass after a full pass */
    u32 Mismatches;
    bool Up;        /* PFIFO/PGRAPH left running after a pass */
} NV_SELFTEST;

/* Runs every stage; on a failure logs a register snapshot and puts PFIFO and
 * PGRAPH back into reset. The display is never touched. Returns the stage
 * reached (NvStagePass on success). */
NV_STAGE NvSelfTest(NV_SELFTEST *T, struct nvkm_device *Device, struct nv_disp *Disp,
                    u64 HeapBase, u32 UserdBar1, NV_LOG_FN Log, void *LogCtx);
const char *NvStageName(NV_STAGE Stage);
