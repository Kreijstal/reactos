/*
 * PROJECT:     ReactOS Intel HD Graphics miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     The engines that run the contexts of OpenGL programs
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */
#pragma once

#include "intel.h"
#include "drm/idrm_lrc.h"

/* The global GTT behind the blitter's part: one slot for each context state */
#define EXEC_GGTT_BASE      0x21000000
#define EXEC_SLOT_PAGES     32          /* the state, then the ring */
#define EXEC_SLOTS          1024
#define EXEC_RING_BYTES     0x4000
#define EXEC_REQUEST_BYTES  (IDRM_LRC_REQUEST * 4)
#define EXEC_RING_REQUESTS  (EXEC_RING_BYTES / EXEC_REQUEST_BYTES)

typedef struct
{
    ULONG Engine;
    ULONG Slot;                         /* in the global GTT */
    IDRM_U32 *Memory;
    IDRM_U32 *Ring;
    ULONG Next;                         /* request, counts on */
    ULONG Sequence[EXEC_RING_REQUESTS];
    BOOLEAN Used[EXEC_RING_REQUESTS];
} INTEL_EXEC_STATE;

typedef struct
{
    IDRM_LRC_ENGINE Lrc;
    ULONG Base;
    volatile ULONG *Status;             /* page: context events, then the fence */
    INTEL_EXEC_STATE *Active;           /* what the engine has, NULL: idle */
    INTEL_EXEC_STATE *Wanted;           /* was refused because of Active */
    BOOLEAN Pending;                    /* the engine has not taken the last submission yet */
    BOOLEAN Dead;
    ULONG EventRead;
    IDRM_U32 *Default;                    /* the state of a new context */
    IDRM_U32 *Root;                     /* page tables without a mapping */
} INTEL_EXEC_ENGINE;

typedef struct
{
    PINTEL_GPU Gpu;
    ULONG Generation;                   /* 8 or 12 */
    ULONG EngineCount;
    BOOLEAN Gt3;
    INTEL_EXEC_ENGINE Engine[IDRM_ENGINES];
    PUCHAR Shared;                      /* status pages, scratch, the batch of generation 8 */
    ULONG IndirectBytes;
    ULONG TimestampHz;
    ULONG SubsliceMask, EuMask;         /* the units of a subslice; all alike on generation 12 */
    ULONG EuDisable8;
    ULONG SlotMap[EXEC_SLOTS / 32];
} INTEL_EXEC;

/* All at PASSIVE_LEVEL, and one at a time */
BOOLEAN IntelExecInit(INTEL_EXEC *Exec, PINTEL_GPU Gpu, ULONG Generation, BOOLEAN Gt3);
VOID IntelExecStop(INTEL_EXEC *Exec);
INTEL_EXEC_STATE *IntelExecCreate(INTEL_EXEC *Exec, ULONG Engine, ULONGLONG Root);
VOID IntelExecDestroy(INTEL_EXEC *Exec, INTEL_EXEC_STATE *State);
/* FALSE: there is no room now, or another context runs */
BOOLEAN IntelExecSubmit(INTEL_EXEC *Exec, INTEL_EXEC_STATE *State, ULONGLONG Batch, ULONG Sequence);
ULONG IntelExecSignaled(INTEL_EXEC *Exec, ULONG Engine);
BOOLEAN IntelExecReset(INTEL_EXEC *Exec, ULONG Engine);
VOID IntelExecFlushTlb(INTEL_EXEC *Exec);
ULONGLONG IntelExecTimestamp(INTEL_EXEC *Exec);
