/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host model of radeonfb's KMS subset, as a Windows DLL for running Mesa
 * under Wine: rosdrm.c loads it when ROSDRM_MODEL names it. The requests go
 * to the same drm/rdrm.c, checker and aruba_cp.c as in radeonfb.sys. VRAM is
 * process memory and the ring runs on the CP model of test_pm4.h, which
 * frames the 3D packets but draws nothing.
 *
 * Laid out like the ASUS: ring 0 at the start of the CP0 private area, the
 * IB pool at 32 MiB, the heap from there to the end of a 256 MiB BAR.
 */
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Not windows.h: its ULONG is 32 bits but long, not the model's uint32_t. */
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
#define WINAPI __stdcall
__declspec(dllimport) void WINAPI AcquireSRWLockExclusive(void **Lock);
__declspec(dllimport) void WINAPI ReleaseSRWLockExclusive(void **Lock);
__declspec(dllimport) unsigned long long WINAPI GetTickCount64(void);
__declspec(dllimport) unsigned long WINAPI GetCurrentProcessId(void);
__declspec(dllimport) int WINAPI SwitchToThread(void);
#define RADEON_HOST_TEST
static void ModelWrite(volatile ULONG *P, ULONG Value);
static void ModelDelay(ULONG Us);
#define CpRead(P) (*(P))
#define CpWrite(P, V) ModelWrite(P, V)
#define CpBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define CpDelay(Us) ModelDelay(Us)
#include "aruba_cp.c"
#include "drm/rdrm.h"
#include "test_pm4.h"

#define MODEL_VA 0xf400000000ull
#define MODEL_BYTES (256u << 20)
#define MODEL_RING 0x1f00000u   /* as the CP0 probe's private pages */
#define MODEL_FENCE 0x1f0c600u
#define MODEL_WINDOW (32u << 20)
#define MODEL_IB_BYTES (RDRM_IB_SLOTS * RDRM_MAX_IB_DWORDS * 4)

static void *Lock;
static ULONG Regs[0x10000];
static ULONG *Vram;
static PM4_CP Cp;
static ARUBA_CP Ring;
static RDRM_DEVICE Dev;
static unsigned Logged, Faults;
static int Verbose;

void
RcsLog(const char *Format, ...)
{
    va_list Args;
    ++Logged;
    if (!Verbose)
        return;
    va_start(Args, Format);
    vfprintf(stderr, Format, Args);
    va_end(Args);
}

void *
RcsZalloc(u64 Size)
{
    return calloc(1, (size_t)Size);
}

void
RcsFree(void *Pointer)
{
    free(Pointer);
}

static void
ModelWrite(volatile ULONG *P, ULONG Value)
{
    *P = Value;
}

/* The CP runs whatever the ring holds when the driver waits or looks. */
static void
GpuStep(void)
{
    if (!Cp.Fault && Regs[PM4_RB0_RPTR / 4] != Regs[PM4_RB0_WPTR / 4] && Pm4Ring(&Cp))
    {
        ++Faults;
        fprintf(stderr, "rosdrm model: CP fault %u at %u\n", Cp.Fault, Cp.FaultAt);
    }
}

static void
ModelDelay(ULONG Us)
{
    (void)Us;
    GpuStep();
}

/* Accept the 3D packets the model only frames; it runs the rest. */
static int
ModelHook(PM4_CP *Model, ULONG Op, const ULONG *P, ULONG N, int Ib)
{
    (void)P;
    (void)N;
    switch (Op)
    {
    case 0x10: case 0x18: case 0x32: case 0x3d: case 0x43: case 0x44: case 0x46: case 0x47:
    case 0x68: case 0x69:
        return PM4_OPCODE;
    case 0x27: case 0x2b: case 0x2d: case 0x2e: case 0x30: /* DRAW_INDEX_2, _, AUTO, IMMD, MULTI_AUTO */
        if (Ib)
            ++Model->Draws;
        break;
    }
    return Ib ? PM4_OK : PM4_OPCODE;
}

static int
OpMap(void *Context, RDRM_BO *Bo, u64 *Address)
{
    (void)Context;
    *Address = (u64)(uintptr_t)((char *)Vram + Bo->Offset);
    return 1;
}

static void
OpUnmap(void *Context, RDRM_BO *Bo)
{
    (void)Context;
    (void)Bo;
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
    return RadeonArubaCpSubmit(&Ring, Slot, (const ULONG *)Ib, Dwords, Sequence);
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
    return GetTickCount64() * 1000;
}

static void
OpPause(void *Context, u32 Us)
{
    (void)Context;
    (void)Us;
    GpuStep();
    SwitchToThread();
}

static void *
OpAlloc(void *Context, u64 Bytes)
{
    (void)Context;
    return malloc((size_t)Bytes);
}

static void
OpFree(void *Context, void *Pointer)
{
    (void)Context;
    free(Pointer);
}

static const RDRM_OPS Ops = {
    OpMap, OpUnmap, OpFence, OpSubmit, OpHalt, OpFlush, OpNow, OpPause, OpAlloc, OpFree,
    NULL, /* no screen to present on: GDI draws the frames */
    NULL, NULL /* no GART: every buffer in the model's VRAM */
};

static const RDRM_CONFIG Aruba = {
    .DeviceId = 0x990d, .Family = CHIP_ARUBA,
    .GbAddrConfig = 0x12010001, .BackendMap = 0x10,
    .Backends = 2, .TilePipes = 2, .Simds = 4, .PipesPerSimd = 4, .ShaderEngines = 1,
    .CrystalKHz = 100000, .MaxSclkKHz = 497000, .Igp = 1,
};

/* As radeonfb after the probe kept CP0 running and RadeonDrmCreate ran. */
static int
ModelStart(void)
{
    ULONGLONG IbOffset, HeapStart, HeapEnd;
    Verbose = getenv("ROSDRM_MODEL_VERBOSE") != NULL;
    Vram = calloc(1, MODEL_BYTES);
    if (!Vram || !RadeonArubaCpLayout(MODEL_WINDOW, MODEL_BYTES, MODEL_BYTES, MODEL_IB_BYTES,
                                      16u << 20, &IbOffset, &HeapStart, &HeapEnd))
        return 0;
    Cp.Regs = Regs;
    Cp.Mem = Vram;
    Cp.Base = MODEL_VA;
    Cp.Bytes = MODEL_BYTES;
    Cp.Hook = ModelHook;
    Regs[PM4_RB0_BASE / 4] = (ULONG)((MODEL_VA + MODEL_RING) >> 8);
    Regs[PM4_RB0_CNTL / 4] = 11 | (9 << 8);
    Regs[PM4_RB0_RPTR_ADDR / 4] = (ULONG)(MODEL_VA + MODEL_FENCE - 0x600);
    Regs[PM4_RB0_RPTR_ADDR_HI / 4] = (ULONG)((MODEL_VA + MODEL_FENCE) >> 32);
    Regs[PM4_RB0_RPTR / 4] = Regs[PM4_RB0_WPTR / 4] = 2112; /* where the probe stops */
    Ring.Regs = Regs;
    Ring.Ring = Vram + MODEL_RING / 4;
    Ring.Fence = Vram + MODEL_FENCE / 4;
    Ring.Ib = Vram + IbOffset / 4;
    Ring.RingVa = MODEL_VA + MODEL_RING;
    Ring.FenceVa = MODEL_VA + MODEL_FENCE;
    Ring.IbVa = MODEL_VA + IbOffset;
    Ring.Size = 4096;
    Ring.Slots = RDRM_IB_SLOTS;
    Ring.SlotDwords = RDRM_MAX_IB_DWORDS;
    Ring.Wptr = 2112;
    Ring.Running = 1;
    RdrmInit(&Dev, &Ops, NULL, &Aruba, MODEL_VA, HeapStart, HeapEnd, 1);
    return 1;
}

__declspec(dllexport) unsigned int
RosdrmModelRequest(void *Buffer, unsigned int InBytes, unsigned int Capacity)
{
    unsigned int Reply;
    AcquireSRWLockExclusive(&Lock);
    Reply = Dev.Ops ? RdrmRequest(&Dev, GetCurrentProcessId(), Buffer, InBytes, Capacity) : 0;
    ReleaseSRWLockExclusive(&Lock);
    return Reply;
}

int WINAPI DllMain(void *Instance, unsigned long Reason, void *Reserved);

int WINAPI
DllMain(void *Instance, unsigned long Reason, void *Reserved)
{
    (void)Instance;
    if (Reason == 1) /* DLL_PROCESS_ATTACH */
        return ModelStart();
    if (Reason == 0) /* DLL_PROCESS_DETACH */
        fprintf(stderr, "rosdrm model: CS submitted %u refused %u, fence %u/%u, lost %d, "
                "IBs %u, packets %u, draws %u, CP faults %u, checker lines %u\n",
                Dev.Stats.Submitted, Dev.Stats.Rejected, Dev.Stats.Signaled, Dev.Stats.Emitted,
                Dev.Lost, Cp.Ibs, Cp.Packets, Cp.Draws, Faults, Logged);
    return 1;
}
