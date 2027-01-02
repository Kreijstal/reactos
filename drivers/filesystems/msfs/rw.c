/*
 * COPYRIGHT:  See COPYING in the top level directory
 * PROJECT:    ReactOS kernel
 * FILE:       drivers/filesystems/msfs/rw.c
 * PURPOSE:    Mailslot filesystem
 * PROGRAMMER: Eric Kohl
 *             Nikita Pechenkin (n.pechenkin@mail.ru)
 */

/* INCLUDES ******************************************************************/

#include "msfs.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS *****************************************************************/

static NTSTATUS
MsfsComplete(PIRP Irp,
             NTSTATUS Status,
             ULONG Information)
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return Status;
}

/* Completes a read if there is a message, or if there will never be one */
static BOOLEAN
MsfsTryRead(PMSFS_FCB Fcb,
            PIRP Irp,
            PNTSTATUS Status)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    ULONG Length = IoStack->Parameters.Read.Length;
    PMSFS_MESSAGE Message = NULL;
    PVOID Buffer = NULL;
    ULONG LengthRead = 0;
    KIRQL OldIrql;

    if (Length != 0)
    {
        Buffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
        if (Buffer == NULL)
        {
            *Status = MsfsComplete(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
            return TRUE;
        }
    }

    KeAcquireSpinLock(&Fcb->QueueLock, &OldIrql);
    if (Fcb->Closed)
    {
        *Status = STATUS_FILE_FORCED_CLOSED;
    }
    else if (IsListEmpty(&Fcb->MessageListHead))
    {
        KeReleaseSpinLock(&Fcb->QueueLock, OldIrql);
        return FALSE;
    }
    else
    {
        /* A message is read whole: a smaller buffer fails and leaves it queued */
        Message = CONTAINING_RECORD(Fcb->MessageListHead.Flink, MSFS_MESSAGE, MessageListEntry);
        if (Message->Size > Length)
        {
            Message = NULL;
            *Status = STATUS_BUFFER_TOO_SMALL;
        }
        else
        {
            RemoveEntryList(&Message->MessageListEntry);
            Fcb->MessageCount--;
            *Status = STATUS_SUCCESS;
        }
    }
    KeReleaseSpinLock(&Fcb->QueueLock, OldIrql);

    if (Message != NULL)
    {
        LengthRead = Message->Size;
        RtlCopyMemory(Buffer, Message->Buffer, LengthRead);
        ExFreePoolWithTag(Message, 'rFsM');
    }

    MsfsComplete(Irp, *Status, LengthRead);
    return TRUE;
}

/* Lets a read wait for a message. The IRP is pending then, even if it's completed at once */
static NTSTATUS
MsfsQueueRead(PMSFS_FCB Fcb,
              PIRP Irp,
              LARGE_INTEGER TimeOut)
{
    PMSFS_DPC_CTX Context;
    NTSTATUS Status;

    IoMarkIrpPending(Irp);

    Context = ExAllocatePoolWithTag(NonPagedPool, sizeof(MSFS_DPC_CTX), 'NFsM');
    if (Context == NULL)
    {
        MsfsComplete(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
        return STATUS_PENDING;
    }

    /* From here on the IRP can be completed at any time, so all this comes first */
    InterlockedIncrement(&Fcb->ReferenceCount);
    Context->Fcb = Fcb;
    Context->TimeOut = TimeOut;
    Context->ReferenceCount = 1;
    KeInitializeTimer(&Context->Timer);
    KeInitializeDpc(&Context->Dpc, MsfsTimeout, Context);
    Irp->Tail.Overlay.DriverContext[0] = Context;

    while (!NT_SUCCESS(IoCsqInsertIrpEx(&Fcb->CancelSafeQueue, Irp, &Context->CsqContext, Context)))
    {
        /* A message arrived in the meantime */
        if (MsfsTryRead(Fcb, Irp, &Status))
        {
            MsfsDereferenceContext(Context);
            break;
        }
    }

    return STATUS_PENDING;
}


NTSTATUS DEFAULTAPI
MsfsRead(PDEVICE_OBJECT DeviceObject,
         PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PFILE_OBJECT FileObject;
    PMSFS_FCB Fcb;
    PMSFS_CCB Ccb;
    LARGE_INTEGER TimeOut;
    NTSTATUS Status;
    KIRQL OldIrql;

    DPRINT("MsfsRead(DeviceObject %p Irp %p)\n", DeviceObject, Irp);

    IoStack = IoGetCurrentIrpStackLocation(Irp);
    FileObject = IoStack->FileObject;
    Fcb = (PMSFS_FCB)FileObject->FsContext;
    Ccb = (PMSFS_CCB)FileObject->FsContext2;

    /* reading is not permitted on client side, and the root has nothing to read */
    if (Fcb == NULL || Fcb->ServerCcb != Ccb)
        return MsfsComplete(Irp, STATUS_INVALID_PARAMETER, 0);

    if (MsfsTryRead(Fcb, Irp, &Status))
        return Status;

    KeAcquireSpinLock(&Fcb->QueueLock, &OldIrql);
    TimeOut = Fcb->TimeOut;
    KeReleaseSpinLock(&Fcb->QueueLock, OldIrql);

    if (TimeOut.QuadPart == 0)
        return MsfsComplete(Irp, STATUS_IO_TIMEOUT, 0);

    return MsfsQueueRead(Fcb, Irp, TimeOut);
}


NTSTATUS DEFAULTAPI
MsfsWrite(PDEVICE_OBJECT DeviceObject,
          PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PFILE_OBJECT FileObject;
    PMSFS_FCB Fcb;
    PMSFS_CCB Ccb;
    PMSFS_MESSAGE Message;
    LARGE_INTEGER TimeOut;
    BOOLEAN Empty;
    NTSTATUS Status;
    KIRQL OldIrql;
    ULONG Length;
    PVOID Buffer = NULL;
    PIRP ReadIrp;

    DPRINT("MsfsWrite(DeviceObject %p Irp %p)\n", DeviceObject, Irp);

    IoStack = IoGetCurrentIrpStackLocation(Irp);
    FileObject = IoStack->FileObject;
    Fcb = (PMSFS_FCB)FileObject->FsContext;
    Ccb = (PMSFS_CCB)FileObject->FsContext2;

    /* writing is not permitted on server side */
    if (Fcb == NULL || Fcb->ServerCcb == Ccb)
        return MsfsComplete(Irp, STATUS_INVALID_PARAMETER, 0);

    Length = IoStack->Parameters.Write.Length;
    if (Fcb->MaxMessageSize != 0 && Length > Fcb->MaxMessageSize)
        return MsfsComplete(Irp, STATUS_INVALID_PARAMETER, 0);

    if (Length != 0)
    {
        Buffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
        if (Buffer == NULL)
            return MsfsComplete(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    }

    /* Allocate new message */
    Message = ExAllocatePoolWithQuotaTag(NonPagedPool | POOL_QUOTA_FAIL_INSTEAD_OF_RAISE,
                                         FIELD_OFFSET(MSFS_MESSAGE, Buffer) + (SIZE_T)Length,
                                         'rFsM');
    if (Message == NULL)
        return MsfsComplete(Irp, STATUS_NO_MEMORY, 0);

    Message->Size = Length;
    RtlCopyMemory(Message->Buffer, Buffer, Length);

    KeAcquireSpinLock(&Fcb->QueueLock, &OldIrql);
    if (Fcb->Closed)
    {
        KeReleaseSpinLock(&Fcb->QueueLock, OldIrql);
        ExFreePoolWithTag(Message, 'rFsM');
        return MsfsComplete(Irp, STATUS_FILE_FORCED_CLOSED, 0);
    }
    InsertTailList(&Fcb->MessageListHead, &Message->MessageListEntry);
    Fcb->MessageCount++;
    TimeOut = Fcb->TimeOut;
    KeReleaseSpinLock(&Fcb->QueueLock, OldIrql);

    /* Give it to a read that waits. One with a small buffer fails, then it's the next one's turn */
    for (;;)
    {
        KeAcquireSpinLock(&Fcb->QueueLock, &OldIrql);
        Empty = IsListEmpty(&Fcb->MessageListHead);
        KeReleaseSpinLock(&Fcb->QueueLock, OldIrql);
        if (Empty)
            break;

        ReadIrp = IoCsqRemoveNextIrp(&Fcb->CancelSafeQueue, NULL);
        if (ReadIrp == NULL)
            break;

        MsfsStopTimer(ReadIrp);

        /* Another read can have been faster */
        if (!MsfsTryRead(Fcb, ReadIrp, &Status))
            MsfsQueueRead(Fcb, ReadIrp, TimeOut);
    }

    return MsfsComplete(Irp, STATUS_SUCCESS, Length);
}

/* EOF */
