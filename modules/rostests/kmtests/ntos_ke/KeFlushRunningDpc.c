/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     KeFlushQueuedDpcs waits for DPCs that already run
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * A DPC leaves the queue before its routine is called, and the DPC of an
 * expired timer may never be in one. A driver that cancels its timer and
 * flushes the DPCs before it frees their context relies on the flush to wait
 * for a routine that is still running on another processor.
 */

#include <kmt_test.h>

#define DPC_RUN_TIME 20000 /* us */

typedef struct _RUNNING_DPC
{
    KDPC Dpc;
    KTIMER Timer;
    volatile LONG Started;
    volatile LONG Finished;
} RUNNING_DPC, *PRUNNING_DPC;

static KDEFERRED_ROUTINE SlowDpc;

static
VOID
NTAPI
SlowDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2)
{
    PRUNNING_DPC Context = DeferredContext;
    ULONG i;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    InterlockedExchange(&Context->Started, 1);
    for (i = 0; i < DPC_RUN_TIME / 50; i++)
        KeStallExecutionProcessor(50);
    InterlockedExchange(&Context->Finished, 1);
}

static
VOID
FlushRunningDpc(
    _In_ PRUNNING_DPC Context,
    _In_ BOOLEAN UseTimer,
    _In_ ULONG Processor)
{
    ULONG i;
    LONG Finished;

    /* Wait for the routine to run, without giving up this processor */
    for (i = 0; i < 1000 * 1000 && !Context->Started; i++)
        KeStallExecutionProcessor(1);
    ok_eq_long(Context->Started, 1L);

    if (UseTimer)
        KeCancelTimer(&Context->Timer);
    KeFlushQueuedDpcs();
    Finished = Context->Finished;
    ok(Finished == 1, "%s, caller on processor %lu: the DPC still runs after the flush\n",
       UseTimer ? "Timer" : "Queue", Processor);

    /* Do not leave while it uses the context */
    while (!Context->Finished)
        KeStallExecutionProcessor(50);
}

START_TEST(KeFlushRunningDpc)
{
    PRUNNING_DPC Context;
    LARGE_INTEGER DueTime;
    ULONG Processor;

    if (skip(KeNumberProcessors > 1, "Only one processor\n"))
        return;

    Context = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Context), 'DRFK');
    if (skip(Context != NULL, "Out of memory\n"))
        return;

    for (Processor = 0; Processor < 2; Processor++)
    {
        KeSetSystemAffinityThread(AFFINITY_MASK(Processor));

        /* A DPC queued to the other processor */
        RtlZeroMemory(Context, sizeof(*Context));
        KeInitializeDpc(&Context->Dpc, SlowDpc, Context);
        KeSetImportanceDpc(&Context->Dpc, HighImportance);
        KeSetTargetProcessorDpc(&Context->Dpc, (CCHAR)(1 - Processor));
        KeInsertQueueDpc(&Context->Dpc, NULL, NULL);
        FlushRunningDpc(Context, FALSE, Processor);

        /* The DPC of a timer, on the processor that expires it */
        RtlZeroMemory(Context, sizeof(*Context));
        KeInitializeDpc(&Context->Dpc, SlowDpc, Context);
        KeInitializeTimer(&Context->Timer);
        DueTime.QuadPart = -10 * 10000;
        KeSetTimer(&Context->Timer, DueTime, &Context->Dpc);
        FlushRunningDpc(Context, TRUE, Processor);

        KeRevertToUserAffinityThread();
    }

    /* The processor may still leave the DPC interrupt, but not our routine */
    ExFreePoolWithTag(Context, 'DRFK');
}
