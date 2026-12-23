/*
 * PROJECT:     ReactOS Intel HD Graphics miniport
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Starts the render and copy engines, and submits contexts to them
 * COPYRIGHT:   Copyright (c) 2008-2024 Intel Corporation (Linux drivers/gpu/drm/i915/gt:
 *              intel_execlists_submission.c, intel_reset.c, intel_workarounds.c, intel_mocs.c,
 *              intel_gtt.c, intel_tlb.c, intel_sseu.c, intel_gt_clock_utils.c)
 *              Copyright 2026 Kreijstal
 *
 * An engine has one context at a time. More work of that context only moves
 * its tail; another context has to wait until the engine is idle. Nothing here
 * uses interrupts: the engines write their events and fences to memory.
 */

#include "intel_exec.h"

#define EXEC_TAG            'xEfI'

/* Relative to an engine's base */
#define RING_PSMI_CTL       0x050
#define RING_EIR            0x0b0
#define RING_EMR            0x0b4
#define RING_CMD_CCTL       0x0c4
#define RING_TIMESTAMP      0x358
#define RING_NONPRIV(i)     (0x4d0 + 4 * (i))
#define RING_NOPID          0x094
#define RING_ELSQ           0x510
#define RING_EL_CTRL        0x550
#define RESET_REQUEST       (1 << 0)
#define RESET_READY         (1 << 1)
#define RESET_CAT_ERROR     (1 << 2)
#define GFX_DISABLE_LEGACY  (1 << 3)

/* In the status page, dwords */
#define EVENTS              0x10
#define EVENT_WRITE(g)      ((g) == 8 ? 0x1f : 0x2f)
#define EVENT_COUNT(g)      ((g) == 8 ? 6u : 12u)
#define FENCE               0x80

#define SHARED_SCRATCH      2           /* pages of INTEL_EXEC.Shared: two status pages before it */
#define SHARED_INDIRECT     3
#define SHARED_PAGES        4
#define SHARED_GGTT         (EXEC_GGTT_BASE + EXEC_SLOTS * EXEC_SLOT_PAGES * PAGE_SIZE)

typedef struct
{
    ULONG Offset, Clear, Set;
} REGISTER_CHANGE;

#define MASKED(r, b)        {(r), ~0u, MASKED_ENABLE(b)}

static VOID
Apply(PINTEL_GPU Gpu, const REGISTER_CHANGE *List, ULONG Count)
{
    ULONG i;

    for (i = 0; i < Count; ++i)
        IntelWrite(Gpu, List[i].Offset,
                   (List[i].Clear == ~0u ? 0 : IntelRead(Gpu, List[i].Offset) & ~List[i].Clear) | List[i].Set);
}

/* GLOBAL GTT ****************************************************************/

static VOID
MapGlobal(INTEL_EXEC *Exec, ULONG Address, PVOID Memory, ULONG Pages)
{
    ULONG i;

    for (i = 0; i < Pages; ++i)
        IntelWriteGtt(Exec->Gpu, (Address >> 12) + i,
                      Memory ? MmGetPhysicalAddress((PUCHAR)Memory + i * PAGE_SIZE).QuadPart | PTE_PRESENT : 0);
    IntelFlushGtt(Exec->Gpu);
    if (Exec->Generation == 12)
        IntelWrite(Exec->Gpu, 0xcee8, 1);           /* GUC_TLB_INV_CR */
}

/* Whole pages that the engines reach */
static PVOID
AllocatePages(ULONG Pages)
{
    PVOID Memory = ExAllocatePoolWithTag(NonPagedPool, Pages * PAGE_SIZE, EXEC_TAG);
    ULONG i;

    if (!Memory)
        return NULL;
    RtlZeroMemory(Memory, Pages * PAGE_SIZE);
    for (i = 0; i < Pages; ++i)
    {
        if (MmGetPhysicalAddress((PUCHAR)Memory + i * PAGE_SIZE).QuadPart >> 39)
        {
            ExFreePoolWithTag(Memory, EXEC_TAG);
            return NULL;
        }
    }
    return Memory;
}

static ULONG
SlotAddress(ULONG Slot)
{
    return EXEC_GGTT_BASE + Slot * EXEC_SLOT_PAGES * PAGE_SIZE;
}

/* THE GPU AS A WHOLE ********************************************************/

/* What every entry of the cache control table says: L3 and last level cache */
static VOID
WriteCacheTable(PINTEL_GPU Gpu)
{
    /* Entries 2 to 23, 48 to 51 and 60 to 63 (gen12_mocs_table); the others are like entry 2 */
    static const struct { UCHAR Index; ULONG Control; USHORT L3; } Table[] =
    {
        {2, 0x37, 0x30}, {3, 0x5, 0x10}, {4, 0x5, 0x30}, {5, 0x37, 0x10}, {6, 0x17, 0x10}, {7, 0x17, 0x30},
        {8, 0x27, 0x10}, {9, 0x27, 0x30}, {10, 0x77, 0x10}, {11, 0x77, 0x30}, {12, 0x57, 0x10}, {13, 0x57, 0x30},
        {14, 0x67, 0x10}, {15, 0x67, 0x30}, {16, 0x4005, 0x10}, {17, 0x4005, 0x30}, {18, 0x60037, 0x30},
        {19, 0x737, 0x30}, {20, 0x337, 0x30}, {21, 0x137, 0x30}, {22, 0x3b7, 0x30}, {23, 0x7b7, 0x30},
        {48, 0x37, 0x30}, {49, 0x5, 0x30}, {50, 0x37, 0x10}, {51, 0x5, 0x10}, {60, 0x37, 0x10}, {61, 0x5, 0x30},
        {62, 0x37, 0x10}, {63, 0x37, 0x10},
    };
    ULONG Control[64], i;
    USHORT L3[64];

    for (i = 0; i < 64; ++i)
    {
        Control[i] = Table[0].Control;
        L3[i] = Table[0].L3;
    }
    for (i = 0; i < RTL_NUMBER_OF(Table); ++i)
    {
        Control[Table[i].Index] = Table[i].Control;
        L3[Table[i].Index] = Table[i].L3;
    }
    for (i = 0; i < 64; ++i)
        IntelWrite(Gpu, 0x4000 + 4 * i, Control[i]);
    for (i = 0; i < 32; ++i)
        IntelWrite(Gpu, 0xb020 + 4 * i, L3[2 * i] | (ULONG)L3[2 * i + 1] << 16);
}

static BOOLEAN
Wake(INTEL_EXEC *Exec)
{
    PINTEL_GPU Gpu = Exec->Gpu;

    if (Exec->Generation == 8)
        return IntelWakeEngines(Gpu);

    /* The render domain and the rest; this driver has no RC6 */
    IntelWrite(Gpu, 0xa278, MASKED_DISABLE(0xffffUL & ~FORCEWAKE_KERNEL));
    IntelWrite(Gpu, 0xa278, MASKED_ENABLE(FORCEWAKE_KERNEL));
    IntelWrite(Gpu, FORCEWAKE_MT, MASKED_DISABLE(0xffffUL & ~FORCEWAKE_KERNEL));
    IntelWrite(Gpu, FORCEWAKE_MT, MASKED_ENABLE(FORCEWAKE_KERNEL));
    return IntelWait(Gpu, 0xd84, FORCEWAKE_KERNEL, FORCEWAKE_KERNEL, 50) &&
           IntelWait(Gpu, FORCEWAKE_ACK, FORCEWAKE_KERNEL, FORCEWAKE_KERNEL, 50);
}

static VOID
ReadConfiguration(INTEL_EXEC *Exec)
{
    static const ULONG Crystal[8] = {24000000, 19200000, 38400000, 25000000};
    PINTEL_GPU Gpu = Exec->Gpu;
    ULONG Value, i;

    if (Exec->Generation == 8)
    {
        Exec->TimestampHz = 12500000;
        Exec->SubsliceMask = ~(IntelRead(Gpu, 0x9120) >> 21) & 7;
        Exec->EuDisable8 = IntelRead(Gpu, 0x9134) & 0xffffff;
        return;
    }

    Exec->SubsliceMask = IntelRead(Gpu, 0x913c) & 0x3f;
    Value = ~IntelRead(Gpu, 0x9134) & 0xff;             /* a bit for two units */
    Exec->EuMask = 0;
    for (i = 0; i < 8; ++i)
        if (Value & (1 << i))
            Exec->EuMask |= 3 << (2 * i);
    if (IntelRead(Gpu, 0xa26c) & 1)
    {
        /* From the display's reference: whole MHz, then a fraction of one */
        Value = IntelRead(Gpu, 0x44074);
        Exec->TimestampHz = ((Value & 0x3ff) + 1) * 1000000 + 1000000 / (((Value >> 12) & 0xf) + 1);
    }
    else
    {
        Value = IntelRead(Gpu, 0xd00);
        Exec->TimestampHz = Crystal[(Value >> 3) & 7] >> (3 - ((Value >> 1) & 3));
    }
}

/* What a reset of the whole GPU undoes */
static VOID
SetupGpu(INTEL_EXEC *Exec)
{
    static const REGISTER_CHANGE Gen8[] =
    {
        {0x4090, 0, 1 << 6},            /* GAM_ECOCHK: WaSwitchSolVfFArbitrationPriority */
        {0x20a0, 1 << 19 | 1 << 15, 0}, /* FF_THREAD_MODE: WaVS/DSRefCountFullforceMissDisable */
        MASKED(0x2050, 1 << 12),        /* no idle messages for semaphores */
        {0x9430, 0, 1 << 14},           /* UCGCTL6: WaDisableSDEUnitClockGating */
        {0x9400, 0, 1 << 16},           /* UCGCTL1: WaDisableDopClockGating */
    };
    PINTEL_GPU Gpu = Exec->Gpu;
    ULONG i, Subslice;

    if (Exec->Generation == 8)
    {
        ULONG Dop;

        IntelSetupPat(Gpu);
        Apply(Gpu, Gen8, RTL_NUMBER_OF(Gen8));
        /* L3SQCREG1, WaProgramL3SqcReg1Default: 30 general and 2 urgent credits */
        Dop = IntelRead(Gpu, 0x9424);
        IntelWrite(Gpu, 0x9424, Dop & ~1u);
        IntelWrite(Gpu, 0xb100, (IntelRead(Gpu, 0xb100) & ~(0x3ffu << 14)) | 15u << 19 | 1u << 14);
        IntelRead(Gpu, 0xb100);
        IntelStallUs(1);
        IntelWrite(Gpu, 0x9424, Dop);
        return;
    }

    /* The page attributes: write back, combining, through, uncached, write back */
    for (i = 0; i < 8; ++i)
        IntelWrite(Gpu, 0x4800 + 4 * i, i == 1 ? 1 : i == 2 ? 2 : i == 3 ? 0 : 3);
    /* Registers that each subslice has are read from the first that exists */
    for (Subslice = 0; Subslice < 5 && !(Exec->SubsliceMask & (1 << Subslice)); ++Subslice);
    IntelWrite(Gpu, 0xfdc, (IntelRead(Gpu, 0xfdc) & ~(0xfu << 27 | 7u << 24)) | Subslice << 24);
    IntelWrite(Gpu, 0x9550, IntelRead(Gpu, 0x9550) | 1 << 9);       /* Wa_14011059788 */
    IntelWrite(Gpu, 0x9424, IntelRead(Gpu, 0x9424) & ~2u);          /* Wa_14015795083 */
    WriteCacheTable(Gpu);
}

/* ENGINES *******************************************************************/

static ULONG
EngineRead(INTEL_EXEC *Exec, ULONG Engine, ULONG Register)
{
    return IntelRead(Exec->Gpu, Exec->Engine[Engine].Base + Register);
}

static VOID
EngineWrite(INTEL_EXEC *Exec, ULONG Engine, ULONG Register, ULONG Value)
{
    IntelWrite(Exec->Gpu, Exec->Engine[Engine].Base + Register, Value);
}

static VOID
Report(INTEL_EXEC *Exec, ULONG Engine, const char *What)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[Engine];

    VP_PRINT("%s engine: %s (fence %lu, ACTHD 0x%lx, IPEHR 0x%lx, EIR 0x%lx, status 0x%lx, events 0x%lx/%lu)\n",
             E->Lrc.Copy ? "copy" : "render", What, E->Status[FENCE], EngineRead(Exec, Engine, RING_ACTHD),
             EngineRead(Exec, Engine, RING_IPEHR), EngineRead(Exec, Engine, RING_EIR),
             EngineRead(Exec, Engine, RING_EXECLIST_STATUS), E->Status[EVENT_WRITE(Exec->Generation)], E->EventRead);
}

/* GDRST, twice: the first may be reported before it is over */
static BOOLEAN
ResetDomain(PINTEL_GPU Gpu, ULONG Domain)
{
    ULONG i;

    for (i = 0; i < 2; ++i)
    {
        IntelWrite(Gpu, GEN6_GDRST, Domain);
        if (!IntelWait(Gpu, GEN6_GDRST, Domain, 0, 5))
            return FALSE;
    }
    IntelStallUs(50);
    return TRUE;
}

static BOOLEAN
ResetEngine(INTEL_EXEC *Exec, ULONG Engine)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[Engine];
    ULONG Control;
    BOOLEAN Ok = TRUE;

    EngineWrite(Exec, Engine, RING_MI_MODE, MASKED_ENABLE(STOP_RING));
    IntelWait(Exec->Gpu, E->Base + RING_MI_MODE, MODE_IDLE, MODE_IDLE, 2);

    Control = EngineRead(Exec, Engine, RING_RESET_CTL);
    if (Control & RESET_CAT_ERROR)
    {
        EngineWrite(Exec, Engine, RING_RESET_CTL, MASKED_ENABLE(RESET_CAT_ERROR));
        Ok = IntelWait(Exec->Gpu, E->Base + RING_RESET_CTL, RESET_CAT_ERROR, 0, 2);
    }
    else if (!(Control & RESET_READY))
    {
        EngineWrite(Exec, Engine, RING_RESET_CTL, MASKED_ENABLE(RESET_REQUEST));
        Ok = IntelWait(Exec->Gpu, E->Base + RING_RESET_CTL, RESET_READY, RESET_READY, 2);
    }
    Ok = Ok && ResetDomain(Exec->Gpu, E->Lrc.Copy ? (Exec->Generation == 8 ? GRDOM_BLT : 1 << 2) : 1 << 1);
    EngineWrite(Exec, Engine, RING_RESET_CTL, MASKED_DISABLE(RESET_REQUEST));
    return Ok;
}

/* After a reset */
static VOID
StartEngine(INTEL_EXEC *Exec, ULONG Engine)
{
    static const REGISTER_CHANGE Render12[] =
    {
        MASKED(0x20ec, 1 << 1),             /* CS_DEBUG_MODE1: Wa_1606700617 and others */
        MASKED(0xe4f4, 1 << 14 | 1 << 8),   /* ROW_CHICKEN2: Wa_1606931601, Wa_1409804808 */
        {0x20a0, 0, 1 << 19},               /* FF_THREAD_MODE: Wa_14010919138 */
        MASKED(0xe18c, 1 << 15 | 1 << 0),   /* SAMPLER_MODE: Wa_1406941453, border colours */
        MASKED(0xe48c, 1 << 9),             /* ROW_CHICKEN4: Wa_14010229206 */
        MASKED(0x2050, 1 << 7 | 1 << 12),   /* PSMI_CTL: Wa_1607297627 */
        MASKED(0x20e0, 1 << 14),            /* preemption is set for each context */
    };
    /* What programs may use: the pixel shader's counters, and three registers of iris */
    static const ULONG Allowed[] = {0x2348 | 1 << 28 | 1, 0x7010, 0x7018, 0x7304};
    INTEL_EXEC_ENGINE *E = &Exec->Engine[Engine];
    const ULONG Count = EVENT_COUNT(Exec->Generation), Last = Count - 1;
    const ULONG Pointers = 0xffffu << 16 | Last << 8 | Last;
    ULONG i;

    if (Exec->Generation == 12)
    {
        if (!E->Lrc.Copy)
            Apply(Exec->Gpu, Render12, RTL_NUMBER_OF(Render12));
        /* Commands that do not name a cache policy use entry 3, uncached */
        EngineWrite(Exec, Engine, RING_CMD_CCTL, 0x3fffu << 16 | 6 << 7 | 6);
        for (i = 0; i < 12; ++i)
        {
            ULONG Value = E->Base + RING_NOPID;

            if (!E->Lrc.Copy && i < RTL_NUMBER_OF(Allowed))
                Value = Allowed[i];
            else if (E->Lrc.Copy && !i)
                Value = (E->Base + 0x3a8) | 1 << 28;    /* its own timestamp, to read */
            EngineWrite(Exec, Engine, RING_NONPRIV(i), Value);
        }
    }

    EngineWrite(Exec, Engine, RING_HWSTAM, ~0u);
    EngineWrite(Exec, Engine, RING_IMR, ~0u);
    EngineWrite(Exec, Engine, RING_MODE,
                MASKED_ENABLE(Exec->Generation == 8 ? GFX_RUN_LIST_ENABLE : GFX_DISABLE_LEGACY));
    EngineWrite(Exec, Engine, RING_MI_MODE, MASKED_DISABLE(STOP_RING));
    EngineWrite(Exec, Engine, RING_HWS_PGA, SHARED_GGTT + Engine * PAGE_SIZE);
    EngineRead(Exec, Engine, RING_HWS_PGA);
    EngineWrite(Exec, Engine, RING_EMR, ~0u);
    EngineWrite(Exec, Engine, RING_EIR, ~0u);
    EngineWrite(Exec, Engine, RING_EMR, ~1u);

    /* The first event goes to entry 0 */
    EngineWrite(Exec, Engine, RING_CSB_PTR, Pointers);
    EngineRead(Exec, Engine, RING_CSB_PTR);
    E->EventRead = Last;
    E->Status[EVENT_WRITE(Exec->Generation)] = Last;
    for (i = 0; i < 2 * Count; ++i)
        E->Status[EVENTS + i] = ~0u;
    KeMemoryBarrier();
    EngineWrite(Exec, Engine, RING_CSB_PTR, Pointers);
    EngineRead(Exec, Engine, RING_CSB_PTR);

    E->Active = E->Wanted = NULL;
    E->Pending = FALSE;
}

/* An event came: TRUE if it says that the engine took a submission */
static BOOLEAN
ReadEvent(INTEL_EXEC *Exec, ULONG Engine)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[Engine];
    volatile ULONG *Entry = &E->Status[EVENTS + 2 * E->EventRead];
    ULONG Low, High, i;

    /* The entry may arrive after the pointer to it */
    for (i = 0; i < 10 && Entry[0] == ~0u && Entry[1] == ~0u; ++i)
        IntelStallUs(1);
    Low = Entry[0];
    High = Entry[1];
    if (Low == ~0u && High == ~0u)
    {
        i = E->EventRead < 6 ? 0x370 + 8 * E->EventRead : 0x3c0 + 8 * (E->EventRead - 6);
        Low = EngineRead(Exec, Engine, i);
        High = EngineRead(Exec, Engine, i + 4);
    }
    Entry[0] = Entry[1] = ~0u;
    if (Exec->Generation == 8)
        return (Low & 3) != 0;                      /* idle to active, or preempted */
    return (Low & 1) || ((High >> 15) & 0x7ff) == 0x7ff; /* a new queue, or it was idle */
}

static VOID
ReadEvents(INTEL_EXEC *Exec, ULONG Engine)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[Engine];
    const ULONG Count = EVENT_COUNT(Exec->Generation);
    ULONG Write = E->Status[EVENT_WRITE(Exec->Generation)] & 0xf;

    if (Write >= Count)
        return;
    KeMemoryBarrier();
    while (E->EventRead != Write)
    {
        E->EventRead = (E->EventRead + 1) % Count;
        if (ReadEvent(Exec, Engine))
            E->Pending = FALSE;
        else if (!E->Pending)
            E->Active = NULL;
        /* else the engine finished before it saw what was sent last */
    }
}

static BOOLEAN
WaitIdle(INTEL_EXEC *Exec, ULONG Engine, ULONG Milliseconds)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[Engine];
    ULONG i;

    for (i = 0; ; ++i)
    {
        ReadEvents(Exec, Engine);
        if (!E->Active)
            return TRUE;
        if (i >= Milliseconds * 100)
            return FALSE;
        IntelStallUs(10);
    }
}

/* CONTEXTS ******************************************************************/

INTEL_EXEC_STATE *
IntelExecCreate(INTEL_EXEC *Exec, ULONG Engine, ULONGLONG Root)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[Engine];
    const ULONG Pages = IdrmLrcPages(&E->Lrc);
    INTEL_EXEC_STATE *State;
    ULONG Slot;

    C_ASSERT(IDRM_LRC_MAX_PAGES + EXEC_RING_BYTES / PAGE_SIZE <= EXEC_SLOT_PAGES);
    for (Slot = 0; Slot < EXEC_SLOTS && (Exec->SlotMap[Slot / 32] & (1u << (Slot % 32))); ++Slot);
    if (Slot == EXEC_SLOTS)
        return NULL;
    State = ExAllocatePoolWithTag(NonPagedPool, sizeof(*State), EXEC_TAG);
    if (!State)
        return NULL;
    RtlZeroMemory(State, sizeof(*State));
    State->Memory = AllocatePages(Pages + EXEC_RING_BYTES / PAGE_SIZE);
    if (!State->Memory)
    {
        ExFreePoolWithTag(State, EXEC_TAG);
        return NULL;
    }
    State->Engine = Engine;
    State->Slot = Slot;
    State->Ring = State->Memory + Pages * IDRM_LRC_PAGE;
    if (E->Default)
        RtlCopyMemory(State->Memory, E->Default, Pages * PAGE_SIZE);
    IdrmLrcBuild(&E->Lrc, State->Memory, SlotAddress(Slot), SlotAddress(Slot) + Pages * PAGE_SIZE,
                 EXEC_RING_BYTES, Root, !E->Default, SHARED_GGTT + SHARED_INDIRECT * PAGE_SIZE,
                 Exec->IndirectBytes);
    MapGlobal(Exec, SlotAddress(Slot), State->Memory, Pages + EXEC_RING_BYTES / PAGE_SIZE);
    Exec->SlotMap[Slot / 32] |= 1u << (Slot % 32);
    return State;
}

VOID
IntelExecDestroy(INTEL_EXEC *Exec, INTEL_EXEC_STATE *State)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[State->Engine];

    /* After its last fence the engine still saves the context */
    if (E->Active == State && !WaitIdle(Exec, State->Engine, 50))
    {
        Report(Exec, State->Engine, "does not leave a finished context");
        IntelExecReset(Exec, State->Engine);
    }
    if (E->Wanted == State)
        E->Wanted = NULL;
    MapGlobal(Exec, SlotAddress(State->Slot), NULL, EXEC_SLOT_PAGES);
    Exec->SlotMap[State->Slot / 32] &= ~(1u << (State->Slot % 32));
    ExFreePoolWithTag(State->Memory, EXEC_TAG);
    ExFreePoolWithTag(State, EXEC_TAG);
}

ULONG
IntelExecSignaled(INTEL_EXEC *Exec, ULONG Engine)
{
    return Exec->Engine[Engine].Status[FENCE];
}

static BOOLEAN
RequestDone(INTEL_EXEC *Exec, INTEL_EXEC_STATE *State, ULONG Index)
{
    Index %= EXEC_RING_REQUESTS;
    if (State->Used[Index] &&
        (LONG)(IntelExecSignaled(Exec, State->Engine) - State->Sequence[Index]) >= 0)
        State->Used[Index] = FALSE;
    return !State->Used[Index];
}

/* Hands the ring up to its tail to the engine */
static VOID
SendContext(INTEL_EXEC *Exec, INTEL_EXEC_STATE *State)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[State->Engine];
    /* Any two contexts in a row have different numbers. The engine's own is 3 for copies. */
    const ULONG High = (State->Slot % 1000 + 1) << 5 | (Exec->Generation == 12 && E->Lrc.Copy ? 3u << 29 : 0);
    const ULONG Low = IdrmLrcDescriptor(&E->Lrc, SlotAddress(State->Slot));

    KeMemoryBarrier();
    if (Exec->Generation == 8)
    {
        EngineWrite(Exec, State->Engine, RING_ELSP, 0);
        EngineWrite(Exec, State->Engine, RING_ELSP, 0);
        EngineWrite(Exec, State->Engine, RING_ELSP, High);
        EngineWrite(Exec, State->Engine, RING_ELSP, Low);
    }
    else
    {
        EngineWrite(Exec, State->Engine, RING_ELSQ + 8, 0);
        EngineWrite(Exec, State->Engine, RING_ELSQ + 12, 0);
        EngineWrite(Exec, State->Engine, RING_ELSQ, Low);
        EngineWrite(Exec, State->Engine, RING_ELSQ + 4, High);
        EngineWrite(Exec, State->Engine, RING_EL_CTRL, 1);
    }
    E->Active = State;
    E->Pending = TRUE;
}

BOOLEAN
IntelExecSubmit(INTEL_EXEC *Exec, INTEL_EXEC_STATE *State, ULONGLONG Batch, ULONG Sequence)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[State->Engine];
    const ULONG Index = State->Next % EXEC_RING_REQUESTS;
    IDRM_U32 *Out = State->Ring + Index * IDRM_LRC_REQUEST, Tail;
    ULONG Count, i;

    if (E->Dead)
        return FALSE;
    /* The last submission has to be taken before there is another */
    for (i = 0; i < 20; ++i)
    {
        ReadEvents(Exec, State->Engine);
        if (!E->Pending)
            break;
        IntelStallUs(1);
    }
    if (E->Active && (E->Pending || E->Active != State || (E->Wanted && E->Wanted != State)))
    {
        /* Whoever keeps the engine busy gives way to the one that waits */
        if (E->Active != State)
            E->Wanted = State;
        return FALSE;
    }
    /* The tail must not catch up with the head */
    if (!RequestDone(Exec, State, Index) || !RequestDone(Exec, State, Index + 1))
        return FALSE;

    Count = IdrmLrcRequest(&E->Lrc, Out, Batch, Sequence, &Tail);
    for (i = Count; i < IDRM_LRC_REQUEST; ++i)
        Out[i] = MI_NOOP;
    State->Sequence[Index] = Sequence;
    State->Used[Index] = TRUE;
    ++State->Next;
    KeMemoryBarrier();
    ((volatile ULONG *)State->Memory)[IDRM_LRC_PAGE + IDRM_LRC_TAIL] = Index * EXEC_REQUEST_BYTES + Tail * 4;
    E->Wanted = NULL;
    SendContext(Exec, State);
    return TRUE;
}

BOOLEAN
IntelExecReset(INTEL_EXEC *Exec, ULONG Engine)
{
    ULONG i;

    Report(Exec, Engine, "reset");
    if (ResetEngine(Exec, Engine))
    {
        StartEngine(Exec, Engine);
        return TRUE;
    }
    /* Everything at once, the blitter of the desktop too */
    VP_PRINT("an engine does not reset, trying the whole GPU\n");
    Exec->Gpu->Blt.Ready = FALSE;
    if (ResetDomain(Exec->Gpu, 1 << 0))
    {
        /* The work of the other engine is gone as well, so this is the end */
        VP_PRINT("the GPU was reset; no more 3D until the next start\n");
    }
    else
    {
        VP_PRINT("the GPU does not reset\n");
        Exec->Gpu->Blt.Failed = TRUE;
    }
    for (i = 0; i < Exec->EngineCount; ++i)
    {
        Exec->Engine[i].Dead = TRUE;
        Exec->Engine[i].Active = NULL;
    }
    return FALSE;
}

VOID
IntelExecFlushTlb(INTEL_EXEC *Exec)
{
    static const ULONG Register[2][2] = {{0x4260, 0x426c}, {0xced8, 0xcee4}};
    PINTEL_GPU Gpu = Exec->Gpu;
    ULONG i;

    for (i = 0; i < Exec->EngineCount; ++i)
        IntelWrite(Gpu, Register[Exec->Generation == 12][Exec->Engine[i].Lrc.Copy], 1);
    if (Exec->Generation == 12)
        IntelWrite(Gpu, 0xceec, 1);                 /* Wa_2207587034 */
    for (i = 0; i < Exec->EngineCount; ++i)
        if (!IntelWait(Gpu, Register[Exec->Generation == 12][Exec->Engine[i].Lrc.Copy], 1, 0, 4))
            VP_PRINT("the GPU keeps old translations\n");
}

ULONGLONG
IntelExecTimestamp(INTEL_EXEC *Exec)
{
    ULONG High, Low, Again;

    Again = EngineRead(Exec, 0, RING_TIMESTAMP + 4);
    do
    {
        High = Again;
        Low = EngineRead(Exec, 0, RING_TIMESTAMP);
        Again = EngineRead(Exec, 0, RING_TIMESTAMP + 4);
    } while (High != Again);
    return (ULONGLONG)High << 32 | Low;
}

/* START *********************************************************************/

/* Runs the first context: it sets what each context starts with, and shows
 * that the engine works. What it saves is the state of all later ones. */
static BOOLEAN
RecordDefault(INTEL_EXEC *Exec, ULONG Engine)
{
    INTEL_EXEC_ENGINE *E = &Exec->Engine[Engine];
    const ULONG Bytes = IdrmLrcPages(&E->Lrc) * PAGE_SIZE;
    INTEL_EXEC_STATE *State;
    IDRM_U32 *Copy, Tail;
    ULONG Count, i;
    BOOLEAN Ok;

    E->Root = AllocatePages(1);
    if (!E->Root)
        return FALSE;
    State = IntelExecCreate(Exec, Engine, MmGetPhysicalAddress(E->Root).QuadPart);
    if (!State)
        return FALSE;

    Count = IdrmLrcContextWa(&E->Lrc, State->Ring);
    Count += IdrmLrcRequest(&E->Lrc, State->Ring + Count, 0, 1, &Tail);
    C_ASSERT(IDRM_LRC_CONTEXT_WA + IDRM_LRC_REQUEST <= EXEC_RING_BYTES / 4);
    /* Up to the end, so that the tail is an even number of dwords */
    State->Memory[IDRM_LRC_PAGE + IDRM_LRC_TAIL] = ((Count + 1) & ~1u) * 4;
    SendContext(Exec, State);
    for (i = 0; i < 100000 && IntelExecSignaled(Exec, Engine) != 1; ++i)
        IntelStallUs(10);
    Ok = IntelExecSignaled(Exec, Engine) == 1 && WaitIdle(Exec, Engine, 100);
    if (!Ok)
    {
        Report(Exec, Engine, "the first context does not finish");
        IntelExecReset(Exec, Engine);
    }
    else
    {
        Copy = ExAllocatePoolWithTag(NonPagedPool, Bytes, EXEC_TAG);
        if (Copy)
            RtlCopyMemory(Copy, State->Memory, Bytes);
        E->Default = Copy;
        Ok = Copy != NULL;
    }
    IntelExecDestroy(Exec, State);
    return Ok;
}

BOOLEAN
IntelExecInit(INTEL_EXEC *Exec, PINTEL_GPU Gpu, ULONG Generation, BOOLEAN Gt3)
{
    ULONG i;

    RtlZeroMemory(Exec, sizeof(*Exec));
    Exec->Gpu = Gpu;
    Exec->Generation = Generation;
    Exec->Gt3 = Gt3;
    /* On generation 8 the copy engine belongs to the desktop, and iris does without */
    Exec->EngineCount = Generation == 8 ? 1 : 2;
    if (Gpu->GttBytes / 8 < (SHARED_GGTT >> 12) + SHARED_PAGES)
        return FALSE;
    if (!Wake(Exec))
    {
        VP_PRINT("the engines do not wake up\n");
        return FALSE;
    }
    ReadConfiguration(Exec);
    SetupGpu(Exec);

    Exec->Shared = AllocatePages(SHARED_PAGES);
    if (!Exec->Shared)
        return FALSE;
    for (i = 0; i < Exec->EngineCount; ++i)
    {
        INTEL_EXEC_ENGINE *E = &Exec->Engine[i];

        E->Lrc.Generation = Generation;
        E->Lrc.Copy = i;
        E->Lrc.Gt3 = Gt3;
        E->Lrc.Fence = SHARED_GGTT + i * PAGE_SIZE + FENCE * 4;
        E->Lrc.Scratch = SHARED_GGTT + SHARED_SCRATCH * PAGE_SIZE;
        E->Base = i ? IDRM_COPY_BASE : IDRM_RENDER_BASE;
        E->Status = (volatile ULONG *)(Exec->Shared + i * PAGE_SIZE);
    }
    if (Generation == 8)
        Exec->IndirectBytes = IdrmLrcIndirect8(&Exec->Engine[0].Lrc,
                                               (IDRM_U32 *)(Exec->Shared + SHARED_INDIRECT * PAGE_SIZE));
    MapGlobal(Exec, SHARED_GGTT, Exec->Shared, SHARED_PAGES);

    for (i = 0; i < Exec->EngineCount; ++i)
    {
        if (!ResetEngine(Exec, i))
        {
            Report(Exec, i, "does not reset");
            IntelExecStop(Exec);
            return FALSE;
        }
        StartEngine(Exec, i);
        if (!RecordDefault(Exec, i))
        {
            IntelExecStop(Exec);
            return FALSE;
        }
        VP_PRINT("%s engine: running\n", i ? "copy" : "render");
    }
    return TRUE;
}

/* Without contexts */
VOID
IntelExecStop(INTEL_EXEC *Exec)
{
    BOOLEAN Quiet = TRUE;
    ULONG i;

    for (i = 0; i < Exec->EngineCount; ++i)
        Quiet = ResetEngine(Exec, i) && Quiet;
    if (!Quiet)
        return;                         /* rather lose the memory than have it written to */
    if (Exec->Shared)
    {
        MapGlobal(Exec, SHARED_GGTT, NULL, SHARED_PAGES);
        ExFreePoolWithTag(Exec->Shared, EXEC_TAG);
    }
    for (i = 0; i < Exec->EngineCount; ++i)
    {
        if (Exec->Engine[i].Default)
            ExFreePoolWithTag(Exec->Engine[i].Default, EXEC_TAG);
        if (Exec->Engine[i].Root)
            ExFreePoolWithTag(Exec->Engine[i].Root, EXEC_TAG);
    }
    RtlZeroMemory(Exec, sizeof(*Exec));
}
