/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A delayed work item queued while every delayed worker waits gets a worker of its own
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <kmt_test.h>

/* One more than the twelve default delayed workers in ntoskrnl/ex/work.c.
 * The NT 5.2 balance manager checks for stalled queues once per second. */
#define CHAIN_LENGTH 13

typedef struct _WORK_CHAIN
{
    WORK_QUEUE_ITEM Items[CHAIN_LENGTH];
    KEVENT LastStarted;
    KEVENT Done;
    volatile LONG NextIndex;
    volatile LONG Outstanding;
} WORK_CHAIN, *PWORK_CHAIN;

static
VOID
NTAPI
ChainWorker(
    _In_ PVOID Context)
{
    PWORK_CHAIN Chain = Context;
    LONG Index;

    /* Each item queues exactly one successor, so entry order is fixed. */
    Index = InterlockedIncrement(&Chain->NextIndex) - 1;
    if (Index + 1 < CHAIN_LENGTH)
    {
        ExQueueWorkItem(&Chain->Items[Index + 1], DelayedWorkQueue);
        KeWaitForSingleObject(&Chain->LastStarted, Executive, KernelMode, FALSE, NULL);
    }
    else
    {
        KeSetEvent(&Chain->LastStarted, IO_NO_INCREMENT, FALSE);
    }

    if (InterlockedDecrement(&Chain->Outstanding) == 0)
        KeSetEvent(&Chain->Done, IO_NO_INCREMENT, FALSE);
}

START_TEST(ExWorkerOnDemand)
{
    PWORK_CHAIN Chain;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    ULONG Index;

    Chain = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Chain), 'dOWE');
    if (skip(Chain != NULL, "Cannot allocate the work item chain\n"))
        return;

    Chain->NextIndex = 0;
    Chain->Outstanding = CHAIN_LENGTH;
    KeInitializeEvent(&Chain->LastStarted, NotificationEvent, FALSE);
    KeInitializeEvent(&Chain->Done, NotificationEvent, FALSE);
    for (Index = 0; Index < CHAIN_LENGTH; Index++)
        ExInitializeWorkItem(&Chain->Items[Index], ChainWorker, Chain);

    ExQueueWorkItem(&Chain->Items[0], DelayedWorkQueue);
    Timeout.QuadPart = -10LL * 1000 * 1000 * 10;
    Status = KeWaitForSingleObject(&Chain->LastStarted, Executive, KernelMode, FALSE, &Timeout);
    ok(Status == STATUS_SUCCESS, "The last of %u nested delayed work items did not start: 0x%08lx\n",
       CHAIN_LENGTH, Status);

    if (Status != STATUS_SUCCESS)
        KeSetEvent(&Chain->LastStarted, IO_NO_INCREMENT, FALSE);

    KeWaitForSingleObject(&Chain->Done, Executive, KernelMode, FALSE, NULL);
    ok_eq_long(Chain->Outstanding, 0);
    ExFreePoolWithTag(Chain, 'dOWE');
}
