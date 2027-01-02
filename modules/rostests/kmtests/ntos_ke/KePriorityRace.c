/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Kernel-Mode Test Suite test for changing the priority of a
 *              thread while another thread preempts it
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include <kmt_test.h>

/*
 * A busy thread and one of a higher priority may only run on the second
 * processor. This one wakes the higher thread, which preempts the busy one,
 * and changes the priority of the busy thread at about the same time, a bit
 * later in each round. The busy thread must be put on the ready list of its
 * new priority, or moved there: the scheduler asserts that when it takes the
 * thread off the list.
 */

#define TEST_MS 3000
#define MAX_DELAY 4000
#define ROUND_LIMIT_MS 1000

typedef struct _PRIORITY_RACE
{
    KEVENT Wake;
    KEVENT HighReady;
    KEVENT BusyReady;
    volatile LONG Stop;
    volatile LONG HighCount;
    volatile LONG BusyCount;
} PRIORITY_RACE, *PPRIORITY_RACE;

static
VOID
NTAPI
HighThread(
    _In_ PVOID Context)
{
    PPRIORITY_RACE Data = Context;

    KeSetAffinityThread(KeGetCurrentThread(), AFFINITY_MASK(1));
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    KeSetEvent(&Data->HighReady, IO_NO_INCREMENT, FALSE);

    while (!Data->Stop)
    {
        KeWaitForSingleObject(&Data->Wake, Executive, KernelMode, FALSE, NULL);
        InterlockedIncrement(&Data->HighCount);
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
NTAPI
BusyThread(
    _In_ PVOID Context)
{
    PPRIORITY_RACE Data = Context;

    KeSetAffinityThread(KeGetCurrentThread(), AFFINITY_MASK(1));
    KeSetEvent(&Data->BusyReady, IO_NO_INCREMENT, FALSE);

    while (!Data->Stop)
    {
        InterlockedIncrement(&Data->BusyCount);
        YieldProcessor();
    }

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
BOOLEAN
WaitForChange(
    _In_ volatile LONG *Counter,
    _In_ LONG Before)
{
    ULONGLONG Until = KeQueryInterruptTime() + ROUND_LIMIT_MS * 10000ULL;

    while (*Counter == Before)
    {
        if (KeQueryInterruptTime() > Until)
            return FALSE;
        YieldProcessor();
    }
    return TRUE;
}

START_TEST(KePriorityRace)
{
    static PRIORITY_RACE Data;
    PKTHREAD High, Busy;
    ULONGLONG Until;
    ULONG Rounds = 0, Delay = 0;
    volatile ULONG i;
    LONG HighBefore, BusyBefore;
    KPRIORITY Priority = 8, Wrong = 0;
    BOOLEAN HighRan = TRUE, BusyRan = TRUE;

    if (KeNumberProcessors < 2)
    {
        skip(FALSE, "Needs two processors\n");
        return;
    }

    RtlZeroMemory(&Data, sizeof(Data));
    KeInitializeEvent(&Data.Wake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Data.HighReady, NotificationEvent, FALSE);
    KeInitializeEvent(&Data.BusyReady, NotificationEvent, FALSE);

    KeSetSystemAffinityThread(AFFINITY_MASK(0));
    High = StartThread(HighThread, &Data);
    Busy = StartThread(BusyThread, &Data);
    if (High && Busy)
    {
        KeWaitForSingleObject(&Data.HighReady, Executive, KernelMode, FALSE, NULL);
        KeWaitForSingleObject(&Data.BusyReady, Executive, KernelMode, FALSE, NULL);

        Until = KeQueryInterruptTime() + TEST_MS * 10000ULL;
        while (HighRan && BusyRan && KeQueryInterruptTime() < Until)
        {
            HighBefore = Data.HighCount;
            KeSetEvent(&Data.Wake, IO_NO_INCREMENT, FALSE);
            for (i = 0; i < Delay; i++)
                NOTHING;
            Delay = (Delay + 1) % MAX_DELAY;

            /* All of these are below the higher thread */
            Priority = (Priority == 8) ? 10 : 8;
            KeSetPriorityThread(Busy, Priority);

            HighRan = WaitForChange(&Data.HighCount, HighBefore);
            BusyBefore = Data.BusyCount;
            BusyRan = WaitForChange(&Data.BusyCount, BusyBefore);
            if (KeQueryPriorityThread(Busy) > Priority)
                Wrong++;
            Rounds++;
        }
        ok(HighRan, "The higher thread did not run in round %lu\n", Rounds);
        ok(BusyRan, "The preempted thread did not run in round %lu\n", Rounds);
        ok_eq_long(Wrong, 0L);
        trace("%lu rounds\n", Rounds);
    }

    InterlockedExchange(&Data.Stop, 1);
    KeSetEvent(&Data.Wake, IO_NO_INCREMENT, FALSE);
    if (High)
    {
        KeWaitForSingleObject(High, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(High);
    }
    if (Busy)
    {
        KeWaitForSingleObject(Busy, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(Busy);
    }
    KeRevertToUserAffinityThread();
}
