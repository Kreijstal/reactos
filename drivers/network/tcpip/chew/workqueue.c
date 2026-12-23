/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS kernel
 * FILE:            lib/drivers/chew/workqueue.c
 * PURPOSE:         Common Highlevel Executive Worker
 *
 * PROGRAMMERS:     arty (ayerkes@speakeasy.net)
 */

#include <wdm.h>
#include <chew.h>

#define FOURCC(w,x,y,z) (((w) << 24) | ((x) << 16) | ((y) << 8) | (z))
#define CHEW_TAG FOURCC('C','H','E','W')

PDEVICE_OBJECT WorkQueueDevice;
LIST_ENTRY     WorkQueue;
KSPIN_LOCK     WorkQueueLock;
KEVENT         WorkQueueClear;

typedef struct _WORK_ITEM
{
    LIST_ENTRY Entry;
    PIO_WORKITEM WorkItem;
    VOID (*Worker)(PVOID WorkerContext);
    PVOID WorkerContext;
} WORK_ITEM, *PWORK_ITEM;

VOID ChewInit(PDEVICE_OBJECT DeviceObject)
{
    WorkQueueDevice = DeviceObject;
    InitializeListHead(&WorkQueue);
    KeInitializeSpinLock(&WorkQueueLock);
    KeInitializeEvent(&WorkQueueClear, NotificationEvent, TRUE);
}

VOID ChewShutdown(VOID)
{
    KeWaitForSingleObject(&WorkQueueClear, Executive, KernelMode, FALSE, NULL);
}

VOID NTAPI ChewWorkItem(PDEVICE_OBJECT DeviceObject, PVOID ChewItem)
{
    PWORK_ITEM WorkItem = ChewItem;
    KIRQL OldIrql;

    WorkItem->Worker(WorkItem->WorkerContext);

    IoFreeWorkItem(WorkItem->WorkItem);

    KeAcquireSpinLock(&WorkQueueLock, &OldIrql);
    RemoveEntryList(&WorkItem->Entry);

    if (IsListEmpty(&WorkQueue))
        KeSetEvent(&WorkQueueClear, 0, FALSE);

    KeReleaseSpinLock(&WorkQueueLock, OldIrql);

    ExFreePoolWithTag(WorkItem, CHEW_TAG);
}

BOOLEAN ChewCreate(VOID (*Worker)(PVOID), PVOID WorkerContext)
{
    PWORK_ITEM Item;
    Item = ExAllocatePoolWithTag(NonPagedPool,
                                 sizeof(WORK_ITEM),
                                 CHEW_TAG);

    if (Item)
    {
        Item->WorkItem = IoAllocateWorkItem(WorkQueueDevice);
        if (!Item->WorkItem)
        {
            ExFreePool(Item);
            return FALSE;
        }

        Item->Worker = Worker;
        Item->WorkerContext = WorkerContext;
        ExInterlockedInsertTailList(&WorkQueue, &Item->Entry, &WorkQueueLock);
        KeClearEvent(&WorkQueueClear);
        IoQueueWorkItem(Item->WorkItem, ChewWorkItem, DelayedWorkQueue, Item);

        return TRUE;
    }
    else
    {
        return FALSE;
    }
}

VOID ChewQueueInit(PCHEW_QUEUE Queue, VOID (*Worker)(PLIST_ENTRY Entry))
{
    KeInitializeSpinLock(&Queue->Lock);
    InitializeListHead(&Queue->Entries);
    KeInitializeEvent(&Queue->Idle, NotificationEvent, TRUE);
    Queue->Worker = Worker;
    Queue->Active = FALSE;
    Queue->Stopped = FALSE;
}

static VOID ChewQueueWorker(PVOID Context)
{
    PCHEW_QUEUE Queue = Context;
    PLIST_ENTRY Entry;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Queue->Lock, &OldIrql);
    while (!IsListEmpty(&Queue->Entries))
    {
        Entry = RemoveHeadList(&Queue->Entries);
        KeReleaseSpinLock(&Queue->Lock, OldIrql);

        Queue->Worker(Entry);

        KeAcquireSpinLock(&Queue->Lock, &OldIrql);
    }
    Queue->Active = FALSE;
    KeSetEvent(&Queue->Idle, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&Queue->Lock, OldIrql);
}

BOOLEAN ChewQueueInsert(PCHEW_QUEUE Queue, PLIST_ENTRY Entry)
{
    BOOLEAN Queued;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Queue->Lock, &OldIrql);
    Queued = !Queue->Stopped && (Queue->Active || ChewCreate(ChewQueueWorker, Queue));
    if (Queued)
    {
        /* A new worker waits for the lock, and finds the entry then */
        InsertTailList(&Queue->Entries, Entry);
        Queue->Active = TRUE;
        KeClearEvent(&Queue->Idle);
    }
    KeReleaseSpinLock(&Queue->Lock, OldIrql);

    return Queued;
}

VOID ChewQueueStop(PCHEW_QUEUE Queue)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Queue->Lock, &OldIrql);
    Queue->Stopped = TRUE;
    KeReleaseSpinLock(&Queue->Lock, OldIrql);

    KeWaitForSingleObject(&Queue->Idle, Executive, KernelMode, FALSE, NULL);

    /* The worker sets the event with the lock held: let it release the lock */
    KeAcquireSpinLock(&Queue->Lock, &OldIrql);
    KeReleaseSpinLock(&Queue->Lock, OldIrql);
}
