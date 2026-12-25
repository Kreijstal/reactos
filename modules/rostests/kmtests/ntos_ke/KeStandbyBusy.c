/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Kernel-Mode Test Suite test for a thread that is to run next on
 *              a processor that stays busy at DISPATCH_LEVEL
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <kmt_test.h>

/*
 * A thread is readied for a processor and becomes its next thread, but the
 * processor stays at DISPATCH_LEVEL and does not switch. As soon as the thread
 * may run on the other processors too, and one of them is idle, it has to run
 * there and not wait for the busy one.
 */

#define BUSY_MS 2000
#define RUN_LIMIT_MS 500

typedef struct _STANDBY_BUSY
{
    ULONG Target;
    KEVENT WaiterReady;
    KEVENT WaiterWake;
    volatile LONG Busy;
    volatile LONG StopBusy;
    volatile LONG WaiterRan;
    ULONG WaiterRanOn;
    ULONGLONG WaiterTime;
} STANDBY_BUSY, *PSTANDBY_BUSY;

static
VOID
NTAPI
WaiterThread(
    _In_ PVOID Context)
{
    PSTANDBY_BUSY Data = Context;

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    KeSetAffinityThread(KeGetCurrentThread(), AFFINITY_MASK(Data->Target));
    KeSetEvent(&Data->WaiterReady, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&Data->WaiterWake, Executive, KernelMode, FALSE, NULL);

    Data->WaiterTime = KeQueryInterruptTime();
    Data->WaiterRanOn = KeGetCurrentProcessorNumber();
    InterlockedExchange(&Data->WaiterRan, 1);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
NTAPI
BusyThread(
    _In_ PVOID Context)
{
    PSTANDBY_BUSY Data = Context;
    KIRQL OldIrql;
    ULONG i;

    KeSetAffinityThread(KeGetCurrentThread(), AFFINITY_MASK(Data->Target));
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    InterlockedExchange(&Data->Busy, 1);
    for (i = 0; (i < BUSY_MS * 20) && !Data->StopBusy; i++)
        KeStallExecutionProcessor(50);
    InterlockedExchange(&Data->Busy, 0);
    KeLowerIrql(OldIrql);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
PKTHREAD
StartThread(
    _In_ PKSTART_ROUTINE Routine,
    _In_ PVOID Context)
{
    HANDLE Handle;
    PVOID Thread;
    NTSTATUS Status;

    Status = PsCreateSystemThread(&Handle, THREAD_ALL_ACCESS, NULL, NULL, NULL, Routine, Context);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return NULL;
    Status = ObReferenceObjectByHandle(Handle, SYNCHRONIZE, *PsThreadType, KernelMode, &Thread, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ZwClose(Handle);
    return NT_SUCCESS(Status) ? Thread : NULL;
}

static
VOID
Sleep10ms(VOID)
{
    LARGE_INTEGER Delay;

    Delay.QuadPart = -10 * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
}

static
VOID
TestStandbyBusy(
    _In_ ULONG Target)
{
    static STANDBY_BUSY Data;
    PKTHREAD Waiter, Busy;
    ULONGLONG Start;
    BOOLEAN StillBusy;
    ULONG i;

    RtlZeroMemory(&Data, sizeof(Data));
    Data.Target = Target;
    KeInitializeEvent(&Data.WaiterReady, NotificationEvent, FALSE);
    KeInitializeEvent(&Data.WaiterWake, SynchronizationEvent, FALSE);

    Waiter = StartThread(WaiterThread, &Data);
    if (!Waiter)
        return;
    KeWaitForSingleObject(&Data.WaiterReady, Executive, KernelMode, FALSE, NULL);
    Busy = StartThread(BusyThread, &Data);
    if (Busy)
    {
        for (i = 0; (i < 100) && !Data.Busy; i++)
            Sleep10ms();
        ok(Data.Busy, "Target %lu: the processor is not busy\n", Target);
    }

    /* This thread may only run on the busy processor: it goes on standby there */
    KeSetEvent(&Data.WaiterWake, IO_NO_INCREMENT, FALSE);
    Sleep10ms();
    ok(!Data.WaiterRan, "Target %lu: the thread ran on the busy processor\n", Target);

    /* Now it may run on any */
    Start = KeQueryInterruptTime();
    KeSetAffinityThread(Waiter, KeQueryActiveProcessors());
    for (i = 0; (i < RUN_LIMIT_MS / 10) && !Data.WaiterRan; i++)
        Sleep10ms();
    StillBusy = (Data.Busy != 0);

    ok(StillBusy, "Target %lu: the processor did not stay busy\n", Target);
    ok(Data.WaiterRan, "Target %lu: the thread did not run in %u ms\n", Target, RUN_LIMIT_MS);
    if (Data.WaiterRan)
    {
        ok(Data.WaiterRanOn != Target, "Target %lu: the thread ran there\n", Target);
        trace("Target %lu: ran on %lu after %I64u us\n",
              Target, Data.WaiterRanOn, (Data.WaiterTime - Start) / 10);
    }

    InterlockedExchange(&Data.StopBusy, 1);
    if (Busy)
    {
        KeWaitForSingleObject(Busy, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Busy);
    }
    KeWaitForSingleObject(Waiter, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(Waiter);
}

START_TEST(KeStandbyBusy)
{
    ULONG Target, Round;

    if (KeNumberProcessors < 2)
    {
        skip(FALSE, "Needs two processors\n");
        return;
    }

    /* Processor 0 takes the clock interrupt and runs this thread */
    KeSetSystemAffinityThread(AFFINITY_MASK(0));
    for (Round = 0; Round < 3; Round++)
    {
        for (Target = 1; Target < (ULONG)min(KeNumberProcessors, 4); Target++)
            TestStandbyBusy(Target);
    }
    KeRevertToUserAffinityThread();
}
