/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS User I/O driver
 * FILE:        readwrite.c
 * PURPOSE:     Handles IRP_MJ_READ and IRP_MJ_WRITE
 * PROGRAMMERS: Cameron Gutman (cameron.gutman@reactos.org)
 */

#include "ndisuio.h"

#define NDEBUG
#include <debug.h>

/* A pending read holds its adapter, and has a time when it ends without a
 * packet. Both are in the DriverContext of the IRP */
#define NO_DEADLINE     ((ULONGLONG)-1)

C_ASSERT(sizeof(PVOID) + sizeof(ULONGLONG) <=
         sizeof(((PIRP)0)->Tail.Overlay.DriverContext));

static
PNDISUIO_ADAPTER_CONTEXT
GetReadAdapter(PIRP Irp)
{
    return Irp->Tail.Overlay.DriverContext[0];
}

static
ULONGLONG
GetReadDeadline(PIRP Irp)
{
    ULONGLONG Deadline;

    RtlCopyMemory(&Deadline, &Irp->Tail.Overlay.DriverContext[1], sizeof(Deadline));
    return Deadline;
}

/* Completes a read that is not in the list of its adapter (anymore) */
static
VOID
CompleteRead(PIRP Irp,
             NTSTATUS Status,
             PNDISUIO_PACKET_ENTRY PacketEntry)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext = GetReadAdapter(Irp);
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    ULONG BytesCopied = 0;
    ULONG Length;

    if (PacketEntry != NULL)
    {
        Length = IrpSp->MajorFunction == IRP_MJ_READ ?
                 IrpSp->Parameters.Read.Length :
                 IrpSp->Parameters.DeviceIoControl.OutputBufferLength;

        /* Find the right amount of bytes to copy */
        BytesCopied = min(PacketEntry->PacketLength, Length);
        RtlCopyMemory(Irp->AssociatedIrp.SystemBuffer,
                      PacketEntry->PacketData,
                      BytesCopied);
        ExFreePool(PacketEntry);
    }

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = BytesCopied;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    ReleaseAdapterContext(AdapterContext);
}

/* Takes a read out of the list. Returns FALSE if it is being cancelled: then
 * ReadIrpCancel completes it. Called with the lock of the adapter held */
static
BOOLEAN
RemoveRead(PIRP Irp)
{
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
    if (IoSetCancelRoutine(Irp, NULL) != NULL)
        return TRUE;

    /* ReadIrpCancel removes it again */
    InitializeListHead(&Irp->Tail.Overlay.ListEntry);
    return FALSE;
}

static
VOID
NTAPI
ReadIrpCancel(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext = GetReadAdapter(Irp);
    KIRQL OldIrql;

    /* Release the cancel spin lock */
    IoReleaseCancelSpinLock(Irp->CancelIrql);

    KeAcquireSpinLock(&AdapterContext->Spinlock, &OldIrql);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
    KeReleaseSpinLock(&AdapterContext->Spinlock, OldIrql);

    CompleteRead(Irp, STATUS_CANCELLED, NULL);
}

/* Sets the timer to the next deadline. Called with the lock of the adapter held */
static
VOID
SetReadTimer(PNDISUIO_ADAPTER_CONTEXT AdapterContext)
{
    ULONGLONG Next = NO_DEADLINE;
    ULONGLONG Now;
    LARGE_INTEGER DueTime;
    PLIST_ENTRY CurrentEntry;
    PIRP Irp;

    for (CurrentEntry = AdapterContext->ReadList.Flink;
         CurrentEntry != &AdapterContext->ReadList;
         CurrentEntry = CurrentEntry->Flink)
    {
        Irp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);
        Next = min(Next, GetReadDeadline(Irp));
    }

    if (Next == NO_DEADLINE)
    {
        KeCancelTimer(&AdapterContext->ReadTimer);
        return;
    }

    Now = KeQueryInterruptTime();
    DueTime.QuadPart = Next > Now ? -(LONGLONG)(Next - Now) : -1;
    KeSetTimer(&AdapterContext->ReadTimer, DueTime, &AdapterContext->ReadTimerDpc);
}

static
VOID
NTAPI
ReadTimerRoutine(PKDPC Dpc,
                 PVOID DeferredContext,
                 PVOID SystemArgument1,
                 PVOID SystemArgument2)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext = DeferredContext;
    ULONGLONG Now = KeQueryInterruptTime();
    PLIST_ENTRY CurrentEntry;
    LIST_ENTRY Expired;
    PIRP Irp;

    InitializeListHead(&Expired);

    KeAcquireSpinLockAtDpcLevel(&AdapterContext->Spinlock);
    CurrentEntry = AdapterContext->ReadList.Flink;
    while (CurrentEntry != &AdapterContext->ReadList)
    {
        Irp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);
        CurrentEntry = CurrentEntry->Flink;

        if (GetReadDeadline(Irp) <= Now && RemoveRead(Irp))
            InsertTailList(&Expired, &Irp->Tail.Overlay.ListEntry);
    }
    SetReadTimer(AdapterContext);
    KeReleaseSpinLockFromDpcLevel(&AdapterContext->Spinlock);

    FailReads(&Expired, STATUS_IO_TIMEOUT);
}

VOID
InitializeReads(PNDISUIO_ADAPTER_CONTEXT AdapterContext)
{
    InitializeListHead(&AdapterContext->PacketList);
    InitializeListHead(&AdapterContext->ReadList);
    KeInitializeTimer(&AdapterContext->ReadTimer);
    KeInitializeDpc(&AdapterContext->ReadTimerDpc, ReadTimerRoutine, AdapterContext);
}

/* Completes the reads that DetachOpenEntry returned */
VOID
FailReads(PLIST_ENTRY Reads,
          NTSTATUS Status)
{
    PLIST_ENTRY CurrentEntry;

    while (!IsListEmpty(Reads))
    {
        CurrentEntry = RemoveHeadList(Reads);
        CompleteRead(CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry),
                     Status, NULL);
    }
}

/* Takes the adapter from the handle that has it open. The caller holds
 * GlobalAdapterListLock, and passes the reads to FailReads */
VOID
DetachOpenEntry(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                PLIST_ENTRY Reads)
{
    PLIST_ENTRY CurrentEntry;
    PIRP Irp;
    KIRQL OldIrql;

    KeAcquireSpinLock(&AdapterContext->Spinlock, &OldIrql);

    if (AdapterContext->OpenEntry != NULL)
    {
        AdapterContext->OpenEntry->AdapterContext = NULL;
        AdapterContext->OpenEntry = NULL;
    }

    while (!IsListEmpty(&AdapterContext->ReadList))
    {
        CurrentEntry = AdapterContext->ReadList.Flink;
        Irp = CONTAINING_RECORD(CurrentEntry, IRP, Tail.Overlay.ListEntry);
        if (RemoveRead(Irp))
            InsertTailList(Reads, &Irp->Tail.Overlay.ListEntry);
    }
    SetReadTimer(AdapterContext);

    /* Nobody is left to get these */
    while (!IsListEmpty(&AdapterContext->PacketList))
    {
        CurrentEntry = RemoveHeadList(&AdapterContext->PacketList);
        ExFreePool(CONTAINING_RECORD(CurrentEntry, NDISUIO_PACKET_ENTRY, ListEntry));
    }
    AdapterContext->PacketCount = 0;

    KeReleaseSpinLock(&AdapterContext->Spinlock, OldIrql);
}

/* Gives a received packet to the first read that waits, or keeps it */
VOID
QueueReceivedPacket(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                    PNDISUIO_PACKET_ENTRY PacketEntry)
{
    PNDISUIO_PACKET_ENTRY Dropped = NULL;
    PIRP Irp = NULL;
    KIRQL OldIrql;

    KeAcquireSpinLock(&AdapterContext->Spinlock, &OldIrql);
    if (AdapterContext->OpenEntry == NULL)
    {
        Dropped = PacketEntry;
    }
    else
    {
        while (Irp == NULL && !IsListEmpty(&AdapterContext->ReadList))
        {
            Irp = CONTAINING_RECORD(AdapterContext->ReadList.Flink, IRP, Tail.Overlay.ListEntry);
            if (!RemoveRead(Irp))
                Irp = NULL;
        }

        if (Irp == NULL)
        {
            if (AdapterContext->PacketCount == NDISUIO_MAX_QUEUED_PACKETS)
            {
                Dropped = CONTAINING_RECORD(RemoveHeadList(&AdapterContext->PacketList),
                                            NDISUIO_PACKET_ENTRY, ListEntry);
                AdapterContext->PacketCount--;
            }
            InsertTailList(&AdapterContext->PacketList, &PacketEntry->ListEntry);
            AdapterContext->PacketCount++;
        }
    }
    KeReleaseSpinLock(&AdapterContext->Spinlock, OldIrql);

    if (Dropped != NULL)
        ExFreePool(Dropped);
    if (Irp != NULL)
        CompleteRead(Irp, STATUS_SUCCESS, PacketEntry);
}

NTSTATUS
NTAPI
NduDispatchRead(PDEVICE_OBJECT DeviceObject,
                PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PNDISUIO_ADAPTER_CONTEXT AdapterContext;
    PNDISUIO_PACKET_ENTRY PacketEntry = NULL;
    ULONG Length = IrpSp->Parameters.Read.Length;
    ULONGLONG Deadline = NO_DEADLINE;
    NTSTATUS Status = STATUS_SUCCESS;
    KIRQL OldIrql;

    ASSERT(DeviceObject == GlobalDeviceObject);

    /* IOCTL_NDISUIO_READ_PACKET_TIMEOUT */
    if (IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL)
    {
        Length = IrpSp->Parameters.DeviceIoControl.OutputBufferLength;
        if (IrpSp->Parameters.DeviceIoControl.InputBufferLength != sizeof(ULONG) ||
            !Irp->AssociatedIrp.SystemBuffer || !Length)
        {
            Status = STATUS_INVALID_PARAMETER;
        }
        else
        {
            Deadline = KeQueryInterruptTime() + 10000ULL * *(PULONG)Irp->AssociatedIrp.SystemBuffer;
        }
    }

    AdapterContext = AcquireAdapterContext(IrpSp->FileObject);
    if (AdapterContext == NULL)
        Status = STATUS_INVALID_PARAMETER;

    if (!NT_SUCCESS(Status) || Length == 0)
    {
        if (AdapterContext != NULL)
            ReleaseAdapterContext(AdapterContext);

        Irp->IoStatus.Status = Status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    Irp->Tail.Overlay.DriverContext[0] = AdapterContext;
    RtlCopyMemory(&Irp->Tail.Overlay.DriverContext[1], &Deadline, sizeof(Deadline));

    KeAcquireSpinLock(&AdapterContext->Spinlock, &OldIrql);
    if (AdapterContext->OpenEntry != IrpSp->FileObject->FsContext)
    {
        /* Closed or unbound meanwhile: nobody would end this read */
        Status = STATUS_CANCELLED;
    }
    else if (!IsListEmpty(&AdapterContext->PacketList))
    {
        PacketEntry = CONTAINING_RECORD(RemoveHeadList(&AdapterContext->PacketList),
                                        NDISUIO_PACKET_ENTRY, ListEntry);
        AdapterContext->PacketCount--;
    }
    else if (Deadline <= KeQueryInterruptTime())
    {
        Status = STATUS_IO_TIMEOUT;
    }
    else
    {
        IoSetCancelRoutine(Irp, ReadIrpCancel);
        if (Irp->Cancel && IoSetCancelRoutine(Irp, NULL) != NULL)
        {
            Status = STATUS_CANCELLED;
        }
        else
        {
            /* If ReadIrpCancel runs already, it waits for our lock */
            IoMarkIrpPending(Irp);
            InsertTailList(&AdapterContext->ReadList, &Irp->Tail.Overlay.ListEntry);
            if (Deadline != NO_DEADLINE)
                SetReadTimer(AdapterContext);
            Status = STATUS_PENDING;
        }
    }
    KeReleaseSpinLock(&AdapterContext->Spinlock, OldIrql);

    if (Status != STATUS_PENDING)
        CompleteRead(Irp, Status, PacketEntry);

    return Status;
}

static
NTSTATUS
SendFrame(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
          PVOID Buffer,
          ULONG Length)
{
    NDISUIO_COMPLETION Completion;
    PNDIS_PACKET Packet;
    NDIS_STATUS Status;

    /* A miniport does not expect anything else */
    if (Length < NDISUIO_HEADER_SIZE)
        return STATUS_BUFFER_TOO_SMALL;
    if (Length > AdapterContext->MaximumTotalSize)
        return STATUS_INVALID_BUFFER_SIZE;

    /* Create a packet and buffer descriptor for this user buffer */
    Packet = CreatePacketFromPoolBuffer(AdapterContext, Buffer, Length);
    if (!Packet)
        return STATUS_NO_MEMORY;

    KeInitializeEvent(&Completion.Event, NotificationEvent, FALSE);
    PACKET_CONTEXT(Packet) = &Completion;

    /* Send it via NDIS */
    NdisSend(&Status,
             AdapterContext->BindingHandle,
             Packet);

    /* Wait for the send */
    if (Status == NDIS_STATUS_PENDING)
    {
        KeWaitForSingleObject(&Completion.Event,
                              Executive,
                              KernelMode,
                              FALSE,
                              NULL);
        Status = Completion.Status;
    }

    CleanupAndFreePacket(Packet);

    return Status;
}

NTSTATUS
NTAPI
NduDispatchWrite(PDEVICE_OBJECT DeviceObject,
                 PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
    PNDISUIO_ADAPTER_CONTEXT AdapterContext;
    NTSTATUS Status;

    ASSERT(DeviceObject == GlobalDeviceObject);

    AdapterContext = AcquireAdapterContext(IrpSp->FileObject);
    if (AdapterContext != NULL)
    {
        Status = SendFrame(AdapterContext,
                           Irp->AssociatedIrp.SystemBuffer,
                           IrpSp->Parameters.Write.Length);
        ReleaseAdapterContext(AdapterContext);
    }
    else
    {
        Status = STATUS_INVALID_PARAMETER;
    }

    /* Complete the IRP */
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Status == STATUS_SUCCESS ? IrpSp->Parameters.Write.Length : 0;
    IoCompleteRequest(Irp, IO_NETWORK_INCREMENT);

    return Status;
}
