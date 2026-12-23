/*
 * PROJECT:     ReactOS Intel HD Graphics (Broadwell) miniport
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Global GTT and the blitter engine
 * COPYRIGHT:   Copyright (c) 2008-2024 Intel Corporation (Linux drivers/gpu/drm/i915:
 *              intel_ggtt.c, intel_gtt.c, intel_lrc.c, intel_execlists_submission.c)
 *              Copyright 2026 Kreijstal
 *
 * The blitter runs one context of 48-bit addresses, in which the screen starts
 * at address 0. Requests are polled: they are short, and GDI waits for them.
 */

#include "intel.h"

#define BLT(r)              (BLT_RING + (r))
#define RING_MASK           (BLT_RING_BYTES - 1)
#define SEQNO_OFFSET        0x200       /* in the status page */
#define CSB_ENTRIES         6
#define CSB_STATUS(i)       ((0x40 + 8 * (i)) / 4)
#define CSB_WRITE           (0x7c / 4)
#define CSB_ACTIVE_IDLE     (1 << 3)

VOID
IntelWriteGtt(PINTEL_GPU Gpu, ULONG Index, ULONGLONG Pte)
{
    /* The upper half first: the lower one has the valid bit */
    IntelWrite(Gpu, GTT_OFFSET + 8 * Index + 4, (ULONG)(Pte >> 32));
    IntelWrite(Gpu, GTT_OFFSET + 8 * Index, (ULONG)Pte);
}

VOID
IntelFlushGtt(PINTEL_GPU Gpu)
{
    IntelRead(Gpu, GTT_OFFSET);
    IntelWrite(Gpu, GFX_FLSH_CNTL, 1);
    IntelRead(Gpu, GFX_FLSH_CNTL);
}

/* Maps the start of stolen memory at the start of the aperture */
VOID
IntelMapStolen(PINTEL_GPU Gpu, ULONG Bytes)
{
    ULONG i, Low, High;
    BOOLEAN Changed = FALSE;

    for (i = 0; i < Bytes >> 12; ++i)
    {
        /* The firmware's mapping usually is this one, with a picture on it */
        Low = IntelRead(Gpu, GTT_OFFSET + 8 * i);
        High = IntelRead(Gpu, GTT_OFFSET + 8 * i + 4);
        if ((Low & ~0xffeUL) == ((Gpu->StolenBase + (i << 12)) | PTE_PRESENT) && !(High & 0x7f))
            continue;
        IntelWriteGtt(Gpu, i, (Gpu->StolenBase + (i << 12)) | PTE_PRESENT);
        Changed = TRUE;
    }
    if (Changed)
        IntelFlushGtt(Gpu);
}

static VOID
MemoryWrite(PINTEL_GPU Gpu, ULONG Offset, ULONG Value)
{
    ((volatile ULONG *)Gpu->Blt.Memory)[Offset / 4] = Value;
}

static ULONG
MemoryRead(PINTEL_GPU Gpu, ULONG Offset)
{
    return ((volatile ULONG *)Gpu->Blt.Memory)[Offset / 4];
}

static VOID
MemoryWrite64(PINTEL_GPU Gpu, ULONG Offset, ULONGLONG Value)
{
    MemoryWrite(Gpu, Offset, (ULONG)Value);
    MemoryWrite(Gpu, Offset + 4, (ULONG)(Value >> 32));
}

static VOID
BuildPageTables(PINTEL_GPU Gpu)
{
    const ULONGLONG Base = Gpu->Blt.MemoryPhysical;
    ULONG Pages = Gpu->ScreenLength >> 12, i;

    MemoryWrite64(Gpu, BLT_PML4_OFFSET, (Base + BLT_PDP_OFFSET) | PTE_PRESENT | PTE_WRITE);
    MemoryWrite64(Gpu, BLT_PDP_OFFSET, (Base + BLT_PD_OFFSET) | PTE_PRESENT | PTE_WRITE);
    for (i = 0; i < BLT_MAX_PT && i * 512 < Pages; ++i)
        MemoryWrite64(Gpu, BLT_PD_OFFSET + 8 * i, (Base + BLT_PT_OFFSET + i * 0x1000) | PTE_PRESENT | PTE_WRITE);
    /* The display engine does not look into the caches */
    for (i = 0; i < Pages && i < BLT_MAX_PT * 512; ++i)
        MemoryWrite64(Gpu, BLT_PT_OFFSET + 8 * i,
                      (Gpu->StolenBase + (i << 12)) | PTE_PRESENT | PTE_WRITE | PTE_UNCACHED);
}

/* The register state of a blitter context (gen8_xcs_offsets) */
static VOID
BuildContext(PINTEL_GPU Gpu)
{
    const ULONG State = BLT_CONTEXT_OFFSET + 0x1000;
    const ULONGLONG Pml4 = Gpu->Blt.MemoryPhysical + BLT_PML4_OFFSET;
    static const USHORT Ring[11] =
        {0x244, 0x034, 0x030, 0x038, 0x03c, 0x168, 0x140, 0x110, 0x11c, 0x114, 0x118};
    static const USHORT Pdps[9] =
        {0x3a8, 0x28c, 0x288, 0x284, 0x280, 0x27c, 0x278, 0x274, 0x270};
    ULONG i;

#define REG(i) (State + 4 * (i))
    MemoryWrite(Gpu, REG(0), MI_NOOP);
    MemoryWrite(Gpu, REG(1), MI_LOAD_REGISTER_IMM(11));
    for (i = 0; i < 11; ++i)
        MemoryWrite(Gpu, REG(2 + 2 * i), BLT(Ring[i]));
    MemoryWrite(Gpu, REG(0x21), MI_LOAD_REGISTER_IMM(9));
    for (i = 0; i < 9; ++i)
        MemoryWrite(Gpu, REG(0x22 + 2 * i), BLT(Pdps[i]));
    MemoryWrite(Gpu, REG(0x41), MI_LOAD_REGISTER_IMM(2));
    MemoryWrite(Gpu, REG(0x42), BLT(0x200));
    MemoryWrite(Gpu, REG(0x44), BLT(0x028));
    MemoryWrite(Gpu, REG(0x46), MI_BATCH_BUFFER_END);

    /* No synchronous switches; do not restore an image that was never saved */
    MemoryWrite(Gpu, REG(3), MASKED_ENABLE(1 << 3) | MASKED_ENABLE(1 << 0) | MASKED_DISABLE(1 << 2 | 1 << 1));
    MemoryWrite(Gpu, REG(9), BLT_GGTT_BASE);
    MemoryWrite(Gpu, REG(11), (BLT_RING_BYTES - 0x1000) | 1);
    MemoryWrite(Gpu, REG(0x31), (ULONG)(Pml4 >> 32));
    MemoryWrite(Gpu, REG(0x33), (ULONG)Pml4);
#undef REG
}

static VOID
Report(PINTEL_GPU Gpu, const char *What)
{
    VP_PRINT("blitter: %s (seqno %lu of %lu, ACTHD 0x%lx, IPEHR 0x%lx, status 0x%lx, CSB 0x%lx)\n", What,
             MemoryRead(Gpu, BLT_STATUS_OFFSET + SEQNO_OFFSET), Gpu->Blt.Seqno,
             IntelRead(Gpu, BLT(RING_ACTHD)), IntelRead(Gpu, BLT(RING_IPEHR)),
             IntelRead(Gpu, BLT(RING_EXECLIST_STATUS)), IntelRead(Gpu, BLT(RING_CSB_PTR)));
}

static BOOLEAN
ResetBlitter(PINTEL_GPU Gpu)
{
    /* Stop fetching, ask the engine to get ready, then reset it */
    IntelWrite(Gpu, BLT(RING_MI_MODE), MASKED_ENABLE(STOP_RING));
    IntelWait(Gpu, BLT(RING_MI_MODE), MODE_IDLE, MODE_IDLE, 2);
    IntelWrite(Gpu, BLT(RING_RESET_CTL), MASKED_ENABLE(1));
    if (!IntelWait(Gpu, BLT(RING_RESET_CTL), 2, 2, 2))
    {
        IntelWrite(Gpu, BLT(RING_RESET_CTL), MASKED_DISABLE(1));
        return FALSE;
    }
    IntelWrite(Gpu, GEN6_GDRST, GRDOM_BLT);
    if (!IntelWait(Gpu, GEN6_GDRST, GRDOM_BLT, 0, 5))
        return FALSE;
    IntelWrite(Gpu, BLT(RING_RESET_CTL), MASKED_DISABLE(1));
    return TRUE;
}

static VOID
Emit(PINTEL_GPU Gpu, ULONG Value)
{
    MemoryWrite(Gpu, Gpu->Blt.Tail, Value);
    Gpu->Blt.Tail = (Gpu->Blt.Tail + 4) & RING_MASK;
}

/* Submits what was emitted and waits for its end */
static BOOLEAN
Submit(PINTEL_GPU Gpu)
{
    INTEL_BLT *Blt = &Gpu->Blt;
    ULONG Descriptor = (BLT_GGTT_BASE + BLT_CONTEXT_OFFSET) | 1 << 8 | 1 << 5 | 3 << 3 | 1 << 2 | 1, i;
    BOOLEAN Idle = FALSE;

    /* The fence, in the status page. A 64-bit write takes 5 dwords, this one 4. */
    ++Blt->Seqno;
    Emit(Gpu, MI_FLUSH_DW | MI_FLUSH_DW_STOREDW);
    Emit(Gpu, (BLT_GGTT_BASE + BLT_STATUS_OFFSET + SEQNO_OFFSET) | MI_FLUSH_DW_GGTT);
    Emit(Gpu, 0);
    Emit(Gpu, Blt->Seqno);
    /* The tail counts in 8 bytes, and never equals the head of a finished ring */
    Emit(Gpu, MI_NOOP);
    Emit(Gpu, MI_NOOP);
    if (Blt->Tail & 4)
        Emit(Gpu, MI_NOOP);

    MemoryWrite(Gpu, BLT_CONTEXT_OFFSET + 0x1000 + 4 * 7, Blt->Tail);
    KeMemoryBarrier();
    IntelWrite(Gpu, BLT(RING_ELSP), 0);
    IntelWrite(Gpu, BLT(RING_ELSP), 0);
    IntelWrite(Gpu, BLT(RING_ELSP), 1 << 12);           /* any nonzero context ID */
    IntelWrite(Gpu, BLT(RING_ELSP), Descriptor);
    IntelRead(Gpu, BLT(RING_EXECLIST_STATUS));

    /* Two seconds is far more than a full screen takes at the lowest clock */
    for (i = 0; i < 400000 && !Idle; ++i)
    {
        while (Blt->CsbRead != (MemoryRead(Gpu, BLT_STATUS_OFFSET + 4 * CSB_WRITE) & 7))
        {
            if (++Blt->CsbRead >= CSB_ENTRIES)
                Blt->CsbRead = 0;
            if (MemoryRead(Gpu, BLT_STATUS_OFFSET + 4 * CSB_STATUS(Blt->CsbRead)) & CSB_ACTIVE_IDLE)
                Idle = TRUE;
        }
        if (!Idle)
            IntelStallUs(i < 1000 ? 1 : 5);
    }
    if (!Idle || MemoryRead(Gpu, BLT_STATUS_OFFSET + SEQNO_OFFSET) != Blt->Seqno)
    {
        Report(Gpu, Idle ? "the context ended early" : "no answer");
        Blt->Failed = TRUE;
        Blt->Ready = FALSE;
        ResetBlitter(Gpu);
        return FALSE;
    }
    return TRUE;
}

/* Keeps the registers of the engines awake: this driver has no RC6 */
BOOLEAN
IntelWakeEngines(PINTEL_GPU Gpu)
{
    IntelWrite(Gpu, FORCEWAKE_MT, MASKED_DISABLE(0xffffUL & ~FORCEWAKE_KERNEL));
    IntelWrite(Gpu, FORCEWAKE_MT, MASKED_ENABLE(FORCEWAKE_KERNEL));
    return IntelWait(Gpu, FORCEWAKE_ACK, FORCEWAKE_KERNEL, FORCEWAKE_KERNEL, 50);
}

/*
 * The page attribute table, as in i915. The global GTT and page tables use entry
 * 0, write back: the engines see what is in the CPU's caches. 1 is write
 * combining, 2 write through, 3 uncached, the rest write back.
 */
VOID
IntelSetupPat(PINTEL_GPU Gpu)
{
    IntelWrite(Gpu, GEN8_PPAT_LO, 0x07 | 0x09 << 8 | 0x0a << 16 | 0x00 << 24);
    IntelWrite(Gpu, GEN8_PPAT_HI, 0x0bUL | 0x1b << 8 | 0x2b << 16 | 0x3bUL << 24);
}

/* Starts the engine and proves that it draws, on memory behind the screen */
BOOLEAN
IntelBltInit(PINTEL_GPU Gpu)
{
    INTEL_BLT *Blt = &Gpu->Blt;
    ULONG i;

    if (Blt->Ready)
        return TRUE;
    if (Blt->Failed || !Blt->Memory)
        return FALSE;

    if (!IntelWakeEngines(Gpu))
    {
        VP_PRINT("blitter: the engines do not wake up\n");
        Blt->Failed = TRUE;
        return FALSE;
    }
    if (!ResetBlitter(Gpu))
    {
        Report(Gpu, "does not reset");
        Blt->Failed = TRUE;
        return FALSE;
    }

    for (i = 0; i < Blt->MemoryLength; i += 4)
        MemoryWrite(Gpu, i, 0);
    for (i = 0; i < Blt->MemoryLength >> 12; ++i)
        IntelWriteGtt(Gpu, (BLT_GGTT_BASE >> 12) + i, (Blt->MemoryPhysical + (i << 12)) | PTE_PRESENT);
    IntelFlushGtt(Gpu);
    BuildPageTables(Gpu);
    BuildContext(Gpu);
    Blt->Tail = 0;
    Blt->Seqno = 0;

    IntelSetupPat(Gpu);

    IntelWrite(Gpu, BLT(RING_HWSTAM), ~0UL);
    IntelWrite(Gpu, BLT(RING_IMR), ~0UL);
    IntelWrite(Gpu, BLT(RING_MODE), MASKED_ENABLE(GFX_RUN_LIST_ENABLE));
    IntelWrite(Gpu, BLT(RING_MI_MODE), MASKED_DISABLE(STOP_RING));
    IntelWrite(Gpu, BLT(RING_HWS_PGA), BLT_GGTT_BASE + BLT_STATUS_OFFSET);
    IntelRead(Gpu, BLT(RING_HWS_PGA));

    /*
     * After a reset the hardware's write pointer is 7 or 5, both of which make
     * the first event entry 0. Read it, and set the read pointer to match.
     */
    Blt->CsbRead = CSB_ENTRIES - 1;
    MemoryWrite(Gpu, BLT_STATUS_OFFSET + 4 * CSB_WRITE, CSB_ENTRIES - 1);
    IntelWrite(Gpu, BLT(RING_CSB_PTR), (0x7f0fUL << 16) | (CSB_ENTRIES - 1) << 8 | (CSB_ENTRIES - 1));

    Blt->Ready = TRUE;
    if (!Submit(Gpu))                   /* nothing but a fence */
        return FALSE;
    VP_PRINT("blitter: running\n");
    return TRUE;
}

VOID
IntelBltStop(PINTEL_GPU Gpu)
{
    /* Every request was waited for, so nothing is in flight */
    if (Gpu->Blt.Ready)
        ResetBlitter(Gpu);
    Gpu->Blt.Ready = FALSE;
}

static BOOLEAN
RectFits(PINTEL_GPU Gpu, const LONG Rect[4], LONG Dx, LONG Dy)
{
    return Rect[0] >= 0 && Rect[1] >= 0 && Rect[2] > Rect[0] && Rect[3] > Rect[1] &&
           Rect[2] <= (LONG)Gpu->Width && Rect[3] <= (LONG)Gpu->Height &&
           Rect[0] + Dx >= 0 && Rect[1] + Dy >= 0 &&
           Rect[2] + Dx <= (LONG)Gpu->Width && Rect[3] + Dy <= (LONG)Gpu->Height;
}

BOOLEAN
IntelBltFill(PINTEL_GPU Gpu, ULONG Color, const LONG (*Rects)[4], ULONG Count)
{
    ULONG i;

    if (!Gpu->Blt.Ready || !Count || Count > 64)
        return FALSE;
    for (i = 0; i < Count; ++i)
        if (!RectFits(Gpu, Rects[i], 0, 0))
            return FALSE;
    for (i = 0; i < Count; ++i)
    {
        Emit(Gpu, XY_COLOR_BLT | BLT_WRITE_RGBA);
        Emit(Gpu, BLT_DEPTH_32 | BLT_ROP_FILL | Gpu->Stride);
        Emit(Gpu, Rects[i][1] << 16 | Rects[i][0]);
        Emit(Gpu, Rects[i][3] << 16 | Rects[i][2]);
        Emit(Gpu, 0);
        Emit(Gpu, 0);
        Emit(Gpu, Color);
    }
    return Submit(Gpu);
}

/*
 * With the same base for both sides, the blitter itself picks the direction
 * in which an overlapping copy has to run.
 */
BOOLEAN
IntelBltCopy(PINTEL_GPU Gpu, LONG Dx, LONG Dy, const LONG (*Rects)[4], ULONG Count)
{
    ULONG i;

    if (!Gpu->Blt.Ready || !Count || Count > 64 || (!Dx && !Dy) || Dx < -8192 || Dx > 8192 ||
        Dy < -8192 || Dy > 8192)
        return FALSE;
    for (i = 0; i < Count; ++i)
        if (!RectFits(Gpu, Rects[i], Dx, Dy))
            return FALSE;
    for (i = 0; i < Count; ++i)
    {
        Emit(Gpu, XY_SRC_COPY_BLT | BLT_WRITE_RGBA);
        Emit(Gpu, BLT_DEPTH_32 | BLT_ROP_COPY | Gpu->Stride);
        Emit(Gpu, Rects[i][1] << 16 | Rects[i][0]);
        Emit(Gpu, Rects[i][3] << 16 | Rects[i][2]);
        Emit(Gpu, 0);
        Emit(Gpu, 0);
        Emit(Gpu, (Rects[i][1] + Dy) << 16 | (Rects[i][0] + Dx));
        Emit(Gpu, Gpu->Stride);
        Emit(Gpu, 0);
        Emit(Gpu, 0);
    }
    return Submit(Gpu);
}
