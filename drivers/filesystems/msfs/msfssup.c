/*
 * COPYRIGHT:  See COPYING in the top level directory
 * PROJECT:    ReactOS kernel
 * FILE:       drivers/filesystems/msfs/msfssup.c
 * PURPOSE:    Mailslot filesystem
 * PROGRAMMER: Nikita Pechenkin (n.pechenkin@mail.ru)
 */

/* INCLUDES ******************************************************************/
#include "msfs.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS *****************************************************************/

VOID
MsfsDereferenceFcb(PMSFS_FCB Fcb)
{
    if (InterlockedDecrement(&Fcb->ReferenceCount) == 0)
    {
        ASSERT(IsListEmpty(&Fcb->MessageListHead));
        ASSERT(IsListEmpty(&Fcb->PendingIrpQueue));
        ExFreePoolWithTag(Fcb->Name.Buffer, 'NFsM');
        ExFreePoolWithTag(Fcb, 'fFsM');
    }
}

VOID
MsfsDereferenceContext(PMSFS_DPC_CTX Context)
{
    if (InterlockedDecrement(&Context->ReferenceCount) == 0)
    {
        MsfsDereferenceFcb(Context->Fcb);
        ExFreePoolWithTag(Context, 'NFsM');
    }
}

/* For the one who took a read out of the queue, except for the timer itself */
VOID
MsfsStopTimer(PIRP Irp)
{
    PMSFS_DPC_CTX Context = Irp->Tail.Overlay.DriverContext[0];

    /* If the DPC runs already, it finds no IRP anymore and drops the reference itself */
    if (KeCancelTimer(&Context->Timer))
        MsfsDereferenceContext(Context);

    MsfsDereferenceContext(Context);
}

/* Fails if the read doesn't have to wait. It's checked with the lock held that writers use too */
NTSTATUS NTAPI
MsfsInsertIrp(PIO_CSQ Csq, PIRP Irp, PVOID InsertContext)
{
    PMSFS_DPC_CTX Context = InsertContext;
    PMSFS_FCB Fcb;

    Fcb = CONTAINING_RECORD(Csq, MSFS_FCB, CancelSafeQueue);

    if (Fcb->Closed || !IsListEmpty(&Fcb->MessageListHead))
        return STATUS_RETRY;

    InsertTailList(&Fcb->PendingIrpQueue, &Irp->Tail.Overlay.ListEntry);

    /* No timer for a read that waits forever */
    if (Context->TimeOut.QuadPart != -1)
    {
        InterlockedIncrement(&Context->ReferenceCount);
        KeSetTimer(&Context->Timer, Context->TimeOut, &Context->Dpc);
    }

    return STATUS_SUCCESS;
}

VOID NTAPI
MsfsRemoveIrp(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);

    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
}

PIRP NTAPI
MsfsPeekNextIrp(PIO_CSQ Csq, PIRP Irp, PVOID PeekContext)
{
    PMSFS_FCB Fcb;
    PIRP NextIrp = NULL;
    PLIST_ENTRY NextEntry, ListHead;
    PIO_STACK_LOCATION Stack;

    Fcb = CONTAINING_RECORD(Csq, MSFS_FCB, CancelSafeQueue);

    ListHead = &Fcb->PendingIrpQueue;

    if (Irp == NULL)
    {
        NextEntry = ListHead->Flink;
    }
    else
    {
        NextEntry = Irp->Tail.Overlay.ListEntry.Flink;
    }

    for (; NextEntry != ListHead; NextEntry = NextEntry->Flink)
    {
        NextIrp = CONTAINING_RECORD(NextEntry, IRP, Tail.Overlay.ListEntry);

        Stack = IoGetCurrentIrpStackLocation(NextIrp);

        if (PeekContext)
        {
            if (Stack->FileObject == (PFILE_OBJECT)PeekContext)
            {
                break;
            }
        }
        else
        {
            break;
        }

        NextIrp = NULL;
    }

    return NextIrp;
}

VOID NTAPI
MsfsAcquireLock(PIO_CSQ Csq, PKIRQL Irql)
{
    PMSFS_FCB Fcb;

    Fcb = CONTAINING_RECORD(Csq, MSFS_FCB, CancelSafeQueue);
    KeAcquireSpinLock(&Fcb->QueueLock, Irql);
}


VOID NTAPI
MsfsReleaseLock(PIO_CSQ Csq, KIRQL Irql)
{
    PMSFS_FCB Fcb;

    Fcb = CONTAINING_RECORD(Csq, MSFS_FCB, CancelSafeQueue);
    KeReleaseSpinLock(&Fcb->QueueLock, Irql);
}

VOID NTAPI
MsfsCompleteCanceledIrp(PIO_CSQ Csq, PIRP Irp)
{

    UNREFERENCED_PARAMETER(Csq);

    MsfsStopTimer(Irp);

    Irp->IoStatus.Status = STATUS_CANCELLED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

VOID NTAPI
MsfsTimeout(PKDPC Dpc,
            PVOID DeferredContext,
            PVOID SystemArgument1,
            PVOID SystemArgument2)
{
    PMSFS_DPC_CTX Context;
    PIRP Irp;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    Context = (PMSFS_DPC_CTX)DeferredContext;

    /* Try to get the IRP. If it's gone, somebody else completes it */
    Irp = IoCsqRemoveIrp(&Context->Fcb->CancelSafeQueue, &Context->CsqContext);
    if (Irp != NULL)
    {
        Irp->IoStatus.Status = STATUS_IO_TIMEOUT;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        MsfsDereferenceContext(Context);
    }

    MsfsDereferenceContext(Context);
}

/* EOF */
