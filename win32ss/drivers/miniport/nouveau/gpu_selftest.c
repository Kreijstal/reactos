/* SPDX-License-Identifier: GPL-2.0-or-later
 * GF114 engine self-test on a private kernel channel.
 *
 * Methods and packet headers follow Mesa 25.0.7 nvc0 (nvc0_winsys.h,
 * nvc0_screen.c, nvc0_surface.c nvc0_clear_render_target, nvc0_transfer.c
 * nvc0_m2mf_copy_linear) and the fence follows Linux nvc0_fence.c.
 * Only VRAM written through PRAMIN feeds the GPU; results are read back the
 * same way. Every wait is bounded and every failure ends in nv_gpu_fini().
 */
#include "gpu_selftest.h"

#define NV_SQ(Subc, Mthd, Count) (0x20000000u | (Count) << 16 | (Subc) << 13 | (Mthd) >> 2)
#define NV_NI(Subc, Mthd, Count) (0x60000000u | (Count) << 16 | (Subc) << 13 | (Mthd) >> 2)
#define NV_IL(Subc, Mthd, Data)  (0x80000000u | (Data) << 16 | (Subc) << 13 | (Mthd) >> 2)
#define SUBC_3D   0
#define SUBC_M2MF 2

#define U(x) ((unsigned int)(x))

const char *
NvStageName(NV_STAGE Stage)
{
    switch (Stage)
    {
        case NvStageInit: return "PFIFO/PGRAPH init";
        case NvStageChannel: return "channel";
        case NvStageFence: return "fence";
        case NvStageObjects: return "GR objects";
        case NvStageM2mf: return "M2MF copy";
        case NvStageClear: return "3D clear";
        case NvStagePass: return "pass";
    }
    return "?";
}

static void
Push(NV_SELFTEST *T, u32 Word)
{
    if (T->PushPos < NVT_PUSH_BYTES / 4)
        nv_vram_wr32(T->Gpu.disp, T->Ring + (NVT_PUSH_VA - NVT_GPFIFO_VA) + T->PushPos * 4, Word);
    T->PushPos++;
}

static void
Push3dState(NV_SELFTEST *T, u32 Mthd, u32 Data)
{
    Push(T, NV_SQ(SUBC_3D, Mthd, 1));
    Push(T, Data);
}

/* NV906F semaphore release: wait-for-idle, 16-byte report (nvc0_fence). */
static void
PushFence(NV_SELFTEST *T)
{
    T->Sequence++;
    Push(T, NV_SQ(0, 0x0010, 4));
    Push(T, U(NVT_FENCE_VA >> 32));
    Push(T, U(NVT_FENCE_VA));
    Push(T, T->Sequence);
    Push(T, 0x00000002);
}

/* One GPFIFO entry for everything pushed since the last submission. */
static bool
Submit(NV_SELFTEST *T)
{
    u64 Va = NVT_PUSH_VA + T->PushStart * 4;
    u32 Words = T->PushPos - T->PushStart, Slot = T->Put % NVT_GPFIFO_NR;

    if (!Words || T->PushPos > NVT_PUSH_BYTES / 4 || T->Put + 1 >= NVT_GPFIFO_NR)
        return false;
    nv_vram_wr32(T->Gpu.disp, T->Ring + Slot * 8 + 0, U(Va));
    nv_vram_wr32(T->Gpu.disp, T->Ring + Slot * 8 + 4, U(Va >> 32) | Words << 10);
    T->PushStart = T->PushPos;
    T->Put++;
    nv_chan_kick(&T->Gpu, &T->Chan, T->Put % NVT_GPFIFO_NR);
    return true;
}

/* Poll the semaphore; stop early on any PFIFO/PGRAPH error. */
static bool
WaitFence(NV_SELFTEST *T)
{
    struct nvkm_device *Dev = T->Gpu.device;
    struct nv_gpu_fault F;
    u64 Start = Dev->hw->nsec(Dev->ctx);
    u32 i;

    for (i = 0;; i++)
    {
        T->Fence = nv_vram_rd32(T->Gpu.disp, T->Ring + (NVT_FENCE_VA - NVT_GPFIFO_VA));
        if (T->Fence == T->Sequence)
            return true;
        if (!(i & 63) && nv_gpu_faulted(&T->Gpu, &F))
            return false;
        if (Dev->hw->nsec(Dev->ctx) - Start > (u64)T->WaitUsec * 1000)
            return false;
        udelay_dev(Dev, 10);
    }
}

static bool
Run(NV_SELFTEST *T)
{
    return Submit(T) && WaitFence(T);
}

static void
Snapshot(NV_SELFTEST *T)
{
    struct nvkm_device *Dev = T->Gpu.device;
    struct nv_gpu_fault F;

    nv_gpu_faulted(&T->Gpu, &F);
    T->Log(T->LogCtx, "gpu: PMC %08x PFIFO intr %08x mmu %08x pbdma %08x engine %08x\n",
           U(nvkm_rd32(Dev, 0x000200)), U(F.fifo_intr), U(F.mmu_units), U(F.pbdma_intr),
           U(F.engine_status));
    T->Log(T->LogCtx, "gpu: PGRAPH intr %08x status %08x 40060c %08x FECS %08x %08x %08x\n",
           U(F.gr_intr), U(F.gr_status), U(nvkm_rd32(Dev, 0x40060c)),
           U(nvkm_rd32(Dev, 0x409800)), U(nvkm_rd32(Dev, 0x409804)),
           U(nvkm_rd32(Dev, 0x409b00)));
    if (F.mmu_units)
        T->Log(T->LogCtx, "gpu: MMU fault unit %02x inst %08x addr %08x%08x type %08x\n",
               U(F.unit), U(F.inst), U(F.addr >> 32), U(F.addr), U(F.type));
    if (F.pbdma_intr)
        T->Log(T->LogCtx, "gpu: PBDMA stat %08x addr %08x data %08x\n", U(F.pbdma_stat),
               U(F.pbdma_addr), U(F.pbdma_data));
    if (T->Chan.id >= 0 && T->Chan.started)
        T->Log(T->LogCtx, "gpu: channel %d GET %u PUT %u fence %08x want %08x\n", T->Chan.id,
               U(nv_chan_get(&T->Gpu, &T->Chan)), U(T->Put % NVT_GPFIFO_NR), U(T->Fence),
               U(T->Sequence));
}

static bool
SetupChannel(NV_SELFTEST *T)
{
    struct nv_gpu *Gpu = &T->Gpu;
    struct nv_vmm *Vmm = &T->Chan.vmm;
    u32 Ring = (u32)(NVT_FENCE_VA + 0x1000 - NVT_GPFIFO_VA);
    u32 RtBytes = NVT_RT_PITCH * NVT_RT_ROWS;

    if (nv_chan_new(Gpu, &T->Chan, NVT_GPFIFO_VA, NVT_GPFIFO_NR))
        return false;
    T->Ring = nv_heap_alloc(Gpu, Ring, 0x1000);
    T->Copy = nv_heap_alloc(Gpu, 2 * NVT_COPY_BYTES, 0x1000);
    T->Rt = nv_heap_alloc(Gpu, RtBytes, 0x1000);
    if (!T->Ring || !T->Copy || !T->Rt)
        return false;
    nv_vram_zero(Gpu, T->Ring, Ring);
    if (nv_vmm_map(Gpu, Vmm, NVT_GPFIFO_VA, T->Ring, Ring, NV_MEM_VRAM, false) ||
        nv_vmm_map(Gpu, Vmm, NVT_SRC_VA, T->Copy, 2 * NVT_COPY_BYTES, NV_MEM_VRAM, false) ||
        nv_vmm_map(Gpu, Vmm, NVT_RT_VA, T->Rt, (RtBytes + 0xfff) & ~0xfffu, NV_MEM_VRAM, false) ||
        nv_vmm_flush(Gpu, Vmm))
        return false;
    if (nv_chan_gr(Gpu, &T->Chan, NVT_GR_VA))
        return false;
    return nv_chan_start(Gpu, &T->Chan) == 0;
}

/* nvc0_m2mf_copy_linear() */
static bool
TestM2mf(NV_SELFTEST *T)
{
    u32 i, Got;

    for (i = 0; i < NVT_COPY_BYTES; i += 4)
    {
        nv_vram_wr32(T->Gpu.disp, T->Copy + i, 0x9e3779b9u * (i / 4 + 1));
        nv_vram_wr32(T->Gpu.disp, T->Copy + NVT_COPY_BYTES + i, 0);
    }
    Push(T, NV_SQ(SUBC_M2MF, 0x0238, 2)); /* OFFSET_OUT_HIGH */
    Push(T, U(NVT_DST_VA >> 32));
    Push(T, U(NVT_DST_VA));
    Push(T, NV_SQ(SUBC_M2MF, 0x030c, 2)); /* OFFSET_IN_HIGH */
    Push(T, U(NVT_SRC_VA >> 32));
    Push(T, U(NVT_SRC_VA));
    Push(T, NV_SQ(SUBC_M2MF, 0x031c, 2)); /* LINE_LENGTH_IN, LINE_COUNT */
    Push(T, NVT_COPY_BYTES);
    Push(T, 1);
    Push(T, NV_SQ(SUBC_M2MF, 0x0300, 1)); /* EXEC: QUERY_SHORT | LINEAR_IN | LINEAR_OUT */
    Push(T, 0x00100110);
    PushFence(T);
    if (!Run(T))
        return false;
    for (i = 0; i < NVT_COPY_BYTES; i += 4)
    {
        Got = nv_vram_rd32(T->Gpu.disp, T->Copy + NVT_COPY_BYTES + i);
        if (Got != 0x9e3779b9u * (i / 4 + 1))
        {
            if (!T->Mismatches++)
                T->Log(T->LogCtx, "gpu: M2MF byte %u: %08x, expected %08x\n", U(i), U(Got),
                       U(0x9e3779b9u * (i / 4 + 1)));
        }
    }
    return !T->Mismatches;
}

/* State nvc0_screen_create() sets before any clear, then
 * nvc0_clear_render_target() on a linear BGRA8 surface. */
static bool
TestClear(NV_SELFTEST *T)
{
    u32 x, y, Got, Want;

    for (y = 0; y < NVT_RT_ROWS; y++)
        for (x = 0; x < NVT_RT_PITCH; x += 4)
            nv_vram_wr32(T->Gpu.disp, T->Rt + y * NVT_RT_PITCH + x, NVT_GUARD);

    Push3dState(T, 0x1558, 1);          /* COND_MODE: ALWAYS */
    Push3dState(T, 0x121c, 1);          /* RT_CONTROL: one target */
    Push3dState(T, 0x15b4, 0);          /* CSAA_ENABLE */
    Push3dState(T, 0x1534, 0);          /* MULTISAMPLE_ENABLE */
    Push3dState(T, 0x15d0, 0);          /* MULTISAMPLE_MODE: MS1 */
    Push3dState(T, 0x13ac, 0);          /* SCREEN_Y_CONTROL */
    Push(T, NV_SQ(SUBC_3D, 0x0df8, 2)); /* WINDOW_OFFSET_X, _Y */
    Push(T, 0);
    Push(T, 0);
    Push3dState(T, 0x1590, 0x3f);       /* ZCULL_REGION: off */
    Push3dState(T, 0x194c, 0);          /* CLIP_RECTS_EN */
    Push3dState(T, 0x197c, 0);          /* CLIPID_ENABLE */
    Push3dState(T, 0x10f8, 0);          /* CLEAR_FLAGS */
    Push(T, NV_SQ(SUBC_3D, 0x0e00, 3)); /* SCISSOR_ENABLE(0), HORIZ, VERT */
    Push(T, 1);
    Push(T, 16384u << 16);
    Push(T, 16384u << 16);
    Push3dState(T, 0x135c, 0);          /* BLEND_ENABLE_COMMON */
    Push3dState(T, 0x1360, 0);          /* BLEND_ENABLE(0) */
    Push3dState(T, 0x0f90, 1);          /* COLOR_MASK_COMMON */
    Push3dState(T, 0x1a00, 0x1111);     /* COLOR_MASK(0): RGBA */

    Push(T, NV_SQ(SUBC_3D, 0x0d80, 4)); /* CLEAR_COLOR: 1, 0, 1, 1 */
    Push(T, 0x3f800000);
    Push(T, 0x00000000);
    Push(T, 0x3f800000);
    Push(T, 0x3f800000);
    Push(T, NV_SQ(SUBC_3D, 0x0ff4, 2)); /* SCREEN_SCISSOR_HORIZ, _VERT */
    Push(T, NVT_RT_W << 16 | 0);
    Push(T, NVT_RT_H << 16 | 0);
    Push(T, NV_SQ(SUBC_3D, 0x0800, 9)); /* RT_ADDRESS_HIGH(0) .. RT_LAYER */
    Push(T, U(NVT_RT_VA >> 32));
    Push(T, U(NVT_RT_VA));
    Push(T, NVT_RT_PITCH);
    Push(T, NVT_RT_H);
    Push(T, 0xcf);                      /* BGRA8_UNORM */
    Push(T, 1 << 12);                   /* linear */
    Push(T, 1);
    Push(T, 0);
    Push(T, 0);
    Push(T, NV_IL(SUBC_3D, 0x1538, 0)); /* ZETA_ENABLE */
    Push(T, NV_IL(SUBC_3D, 0x15d0, 0)); /* MULTISAMPLE_MODE */
    Push(T, NV_NI(SUBC_3D, 0x19d0, 1)); /* CLEAR_BUFFERS: RGBA, RT 0, layer 0 */
    Push(T, 0x3c);
    PushFence(T);
    if (!Run(T))
        return false;

    for (y = 0; y < NVT_RT_ROWS; y++)
    {
        for (x = 0; x < NVT_RT_PITCH / 4; x++)
        {
            Want = y < NVT_RT_H && x < NVT_RT_W ? NVT_CLEAR : NVT_GUARD;
            Got = nv_vram_rd32(T->Gpu.disp, T->Rt + y * NVT_RT_PITCH + x * 4);
            if (Got != Want && !T->Mismatches++)
                T->Log(T->LogCtx, "gpu: 3D pixel (%u,%u) %08x, expected %08x\n", U(x), U(y),
                       U(Got), U(Want));
        }
    }
    return !T->Mismatches;
}

static NV_STAGE
Fail(NV_SELFTEST *T, int Error)
{
    int Stop;

    T->Log(T->LogCtx, "gpu: self-test FAIL at %s (%d, %u mismatches)\n", NvStageName(T->Stage),
           Error, U(T->Mismatches));
    Snapshot(T);
    Stop = T->Chan.id >= 0 ? nv_chan_stop(&T->Gpu, &T->Chan) : 0;
    nv_gpu_fini(&T->Gpu);
    T->Log(T->LogCtx, "gpu: teardown: channel stop %d, PFIFO/PGRAPH reset, PMC %08x, "
           "display untouched\n", Stop, U(nvkm_rd32(T->Gpu.device, 0x000200)));
    T->Up = false;
    return T->Stage;
}

NV_STAGE
NvSelfTest(NV_SELFTEST *T, struct nvkm_device *Device, struct nv_disp *Disp,
           u64 HeapBase, u32 UserdBar1, NV_LOG_FN Log, void *LogCtx)
{
    int Ret;

    memset(T, 0, sizeof(*T));
    T->Chan.id = -1;
    T->Log = Log;
    T->LogCtx = LogCtx;
    T->WaitUsec = 2000 * 1000;

    T->Stage = NvStageInit;
    Ret = nv_gpu_init(&T->Gpu, Device, Disp, HeapBase, UserdBar1);
    if (Ret)
        return Fail(T, Ret);

    T->Stage = NvStageChannel;
    if (!SetupChannel(T))
        return Fail(T, -1);
    T->Log(T->LogCtx, "gpu: channel %d up, inst %08x, golden context %08x (%u bytes)\n",
           T->Chan.id, U(T->Chan.inst), U(T->Gpu.golden), U(T->Gpu.size));

    /* Host methods only: PFIFO, the channel's VM and the semaphore. */
    T->Stage = NvStageFence;
    PushFence(T);
    if (!Run(T))
        return Fail(T, -1);

    /* Binding classes loads the PGRAPH context; the WFI release proves it. */
    T->Stage = NvStageObjects;
    Push(T, NV_SQ(SUBC_3D, 0x0000, 1));
    Push(T, 0x9097); /* FERMI_A */
    Push(T, NV_SQ(SUBC_M2MF, 0x0000, 1));
    Push(T, 0x9039); /* FERMI_MEMORY_TO_MEMORY_FORMAT_A */
    PushFence(T);
    if (!Run(T))
        return Fail(T, -1);

    T->Stage = NvStageM2mf;
    if (!TestM2mf(T))
        return Fail(T, -1);

    T->Stage = NvStageClear;
    if (!TestClear(T))
        return Fail(T, -1);

    T->Stage = NvStagePass;
    T->Up = true;
    T->Log(T->LogCtx, "gpu: self-test PASS: fence, FERMI_A + M2MF objects, M2MF %u bytes, "
           "3D clear %ux%u, %u fences, %u VM flush timeouts\n", U(NVT_COPY_BYTES),
           U(NVT_RT_W), U(NVT_RT_H), U(T->Sequence), U(T->Gpu.flush_timeouts));
    return NvStagePass;
}
