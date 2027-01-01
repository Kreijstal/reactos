/*
 * PROJECT:     ReactOS Universal Serial Bus Human Interface Device Driver
 * LICENSE:     GPL - See COPYING in the top level directory
 * FILE:        drivers/hid/hidclass/hidclass.c
 * PURPOSE:     HID Class Driver
 * PROGRAMMERS:
 *              Michael Martin (michael.martin@reactos.org)
 *              Johannes Anderwald (johannes.anderwald@reactos.org)
 */

#include "precomp.h"

#define NDEBUG
#include <debug.h>

static LPWSTR ClientIdentificationAddress = L"HIDCLASS";
static ULONG HidClassDeviceNumber = 0;

NTSTATUS
NTAPI
DllInitialize(
    IN PUNICODE_STRING RegistryPath)
{
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
DllUnload(VOID)
{
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
HidClassAddDevice(
    IN PDRIVER_OBJECT DriverObject,
    IN PDEVICE_OBJECT PhysicalDeviceObject)
{
    WCHAR CharDeviceName[64];
    NTSTATUS Status;
    UNICODE_STRING DeviceName;
    PDEVICE_OBJECT NewDeviceObject;
    PHIDCLASS_FDO_EXTENSION FDODeviceExtension;
    ULONG DeviceExtensionSize;
    PHIDCLASS_DRIVER_EXTENSION DriverExtension;

    /* increment device number */
    InterlockedIncrement((PLONG)&HidClassDeviceNumber);

    /* construct device name */
    _swprintf(CharDeviceName, L"\\Device\\_HID%08x", HidClassDeviceNumber);

    /* initialize device name */
    RtlInitUnicodeString(&DeviceName, CharDeviceName);

    /* get driver object extension */
    DriverExtension = IoGetDriverObjectExtension(DriverObject, ClientIdentificationAddress);
    if (!DriverExtension)
    {
        /* device removed */
        ASSERT(FALSE);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* calculate device extension size */
    DeviceExtensionSize = sizeof(HIDCLASS_FDO_EXTENSION) + DriverExtension->DeviceExtensionSize;

    /* now create the device */
    Status = IoCreateDevice(DriverObject, DeviceExtensionSize, &DeviceName, FILE_DEVICE_UNKNOWN, 0, FALSE, &NewDeviceObject);
    if (!NT_SUCCESS(Status))
    {
        /* failed to create device object */
        ASSERT(FALSE);
        return Status;
    }

    /* get device extension */
    FDODeviceExtension = NewDeviceObject->DeviceExtension;

    /* zero device extension */
    RtlZeroMemory(FDODeviceExtension, sizeof(HIDCLASS_FDO_EXTENSION));

    /* initialize device extension */
    FDODeviceExtension->Common.IsFDO = TRUE;
    FDODeviceExtension->Common.DriverExtension = DriverExtension;
    FDODeviceExtension->Common.HidDeviceExtension.PhysicalDeviceObject = PhysicalDeviceObject;
    FDODeviceExtension->Common.HidDeviceExtension.MiniDeviceExtension = (PVOID)((ULONG_PTR)FDODeviceExtension + sizeof(HIDCLASS_FDO_EXTENSION));
    FDODeviceExtension->Common.HidDeviceExtension.NextDeviceObject = IoAttachDeviceToDeviceStack(NewDeviceObject, PhysicalDeviceObject);
    if (FDODeviceExtension->Common.HidDeviceExtension.NextDeviceObject == NULL)
    {
        /* no PDO */
        IoDeleteDevice(NewDeviceObject);
        DPRINT1("[HIDCLASS] failed to attach to device stack\n");
        return STATUS_DEVICE_REMOVED;
    }

    /* sanity check */
    ASSERT(FDODeviceExtension->Common.HidDeviceExtension.NextDeviceObject);

    /* increment stack size */
    NewDeviceObject->StackSize++;

    /* init device object */
    NewDeviceObject->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    NewDeviceObject->Flags  &= ~DO_DEVICE_INITIALIZING;

    /* now call driver provided add device routine */
    ASSERT(DriverExtension->AddDevice != 0);
    Status = DriverExtension->AddDevice(DriverObject, NewDeviceObject);
    if (!NT_SUCCESS(Status))
    {
        /* failed */
        DPRINT1("HIDCLASS: AddDevice failed with %x\n", Status);
        IoDetachDevice(FDODeviceExtension->Common.HidDeviceExtension.NextDeviceObject);
        IoDeleteDevice(NewDeviceObject);
        return Status;
    }

    /* succeeded */
    return Status;
}

VOID
NTAPI
HidClassDriverUnload(
    IN PDRIVER_OBJECT DriverObject)
{
    UNIMPLEMENTED;
}

NTSTATUS
NTAPI
HidClass_Create(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension;
    PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension;
    PHIDCLASS_FILEOP_CONTEXT Context;
    KIRQL OldLevel;

    //
    // get device extension
    //
    CommonDeviceExtension = DeviceObject->DeviceExtension;
    if (CommonDeviceExtension->IsFDO)
    {
         //
         // only supported for PDO
         //
         Irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
         IoCompleteRequest(Irp, IO_NO_INCREMENT);
         return STATUS_UNSUCCESSFUL;
    }

    //
    // must be a PDO
    //
    ASSERT(CommonDeviceExtension->IsFDO == FALSE);

    //
    // get device extension
    //
    PDODeviceExtension = DeviceObject->DeviceExtension;

    //
    // get stack location
    //
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    if (PDODeviceExtension->Removed)
    {
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_CONNECTED;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    //
    // check access rights
    //
    DPRINT("ShareAccess %x\n", IoStack->Parameters.Create.ShareAccess);
    DPRINT("Options %x\n", IoStack->Parameters.Create.Options);
    DPRINT("DesiredAccess %x\n", IoStack->Parameters.Create.SecurityContext->DesiredAccess);
    if (PDODeviceExtension->BlockOpenCount ||
        (PDODeviceExtension->OpenCount && (IoStack->Parameters.Create.ShareAccess == 0)) ||
        (PDODeviceExtension->BlockReadCount && (IoStack->Parameters.Create.ShareAccess & FILE_READ_DATA)) ||
        (PDODeviceExtension->BlockWriteCount && (IoStack->Parameters.Create.ShareAccess & FILE_WRITE_DATA)) ||
        (PDODeviceExtension->OpenReadCount && !(IoStack->Parameters.Create.ShareAccess & FILE_SHARE_READ)) ||
        (PDODeviceExtension->OpenWriteCount && !(IoStack->Parameters.Create.ShareAccess & FILE_SHARE_WRITE)))
    {
        DPRINT("[HIDCLASS] Failing opening due to sharing violation\n");
        Irp->IoStatus.Status = STATUS_SHARING_VIOLATION;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SHARING_VIOLATION;
    }

    //
    // allocate context
    //
    Context = ExAllocatePoolWithTag(NonPagedPool, sizeof(HIDCLASS_FILEOP_CONTEXT), HIDCLASS_TAG);
    if (!Context)
    {
        //
        // no memory
        //
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // init context
    //
    RtlZeroMemory(Context, sizeof(HIDCLASS_FILEOP_CONTEXT));
    Context->DeviceExtension = PDODeviceExtension;
    KeInitializeSpinLock(&Context->Lock);
    InitializeListHead(&Context->ReadPendingIrpListHead);
    InitializeListHead(&Context->IrpCompletedListHead);
    KeInitializeEvent(&Context->IrpReadComplete, NotificationEvent, FALSE);
    Context->DesiredAccess = IoStack->Parameters.Create.SecurityContext->DesiredAccess;
    Context->ShareAccess = IoStack->Parameters.Create.ShareAccess;
    Context->NumInputBuffers = HIDCLASS_DEFAULT_INPUT_BUFFERS;
    Context->DeviceExtension->OpenCount++;
    if (Context->ShareAccess == 0)
        PDODeviceExtension->BlockOpenCount++;
    if (!(Context->ShareAccess & FILE_SHARE_READ))
        PDODeviceExtension->BlockReadCount++;
    if (!(Context->ShareAccess & FILE_SHARE_WRITE))
        PDODeviceExtension->BlockWriteCount++;
    if (Context->DesiredAccess & FILE_READ_DATA)
        PDODeviceExtension->OpenReadCount++;
    if (Context->DesiredAccess & FILE_WRITE_DATA)
        PDODeviceExtension->OpenWriteCount++;

    KeAcquireSpinLock(&PDODeviceExtension->FileOpLock, &OldLevel);
    InsertTailList(&PDODeviceExtension->FileOpListHead, &Context->FileOpLink);
    KeReleaseSpinLock(&PDODeviceExtension->FileOpLock, OldLevel);

    //
    // store context
    //
    ASSERT(IoStack->FileObject);
    IoStack->FileObject->FsContext = Context;

    //
    // done
    //
    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
HidClass_Close(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension;
    PHIDCLASS_FILEOP_CONTEXT IrpContext;
    BOOLEAN IsRequestPending = FALSE;
    KIRQL OldLevel;
    PLIST_ENTRY Entry;
    PIRP ListIrp;

    //
    // get device extension
    //
    CommonDeviceExtension = DeviceObject->DeviceExtension;

    //
    // is it a FDO request
    //
    if (CommonDeviceExtension->IsFDO)
    {
        //
        // how did the request get there
        //
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER_1;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_PARAMETER_1;
    }

    //
    // get stack location
    //
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    //
    // sanity checks
    //
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->FsContext);

    //
    // get irp context
    //
    IrpContext = IoStack->FileObject->FsContext;
    ASSERT(IrpContext);

    //
    // acquire lock
    //
    KeAcquireSpinLock(&IrpContext->Lock, &OldLevel);

    if (!IsListEmpty(&IrpContext->ReadPendingIrpListHead))
        IsRequestPending = TRUE;

    //
    // signal stop
    //
    IrpContext->StopInProgress = TRUE;

    //
    // decrease open counts
    //
    IrpContext->DeviceExtension->OpenCount--;
    if (IrpContext->ShareAccess == 0)
        IrpContext->DeviceExtension->BlockOpenCount--;
    if (!(IrpContext->ShareAccess & FILE_SHARE_READ))
        IrpContext->DeviceExtension->BlockReadCount--;
    if (!(IrpContext->ShareAccess & FILE_SHARE_WRITE))
        IrpContext->DeviceExtension->BlockWriteCount--;
    if (IrpContext->DesiredAccess & FILE_READ_DATA)
        IrpContext->DeviceExtension->OpenReadCount--;
    if (IrpContext->DesiredAccess & FILE_WRITE_DATA)
        IrpContext->DeviceExtension->OpenWriteCount--;

    //
    // release lock
    //
    KeReleaseSpinLock(&IrpContext->Lock, OldLevel);

    if (IsRequestPending)
    {
        //
        // cancel the requests and wait until they are completed
        //
        HidClass_CancelReads(IrpContext->DeviceExtension, IrpContext);
        KeWaitForSingleObject(&IrpContext->IrpReadComplete, Executive, KernelMode, FALSE, NULL);
    }

    //
    // acquire lock
    //
    KeAcquireSpinLock(&IrpContext->Lock, &OldLevel);

    //
    // sanity check
    //
    ASSERT(IsListEmpty(&IrpContext->ReadPendingIrpListHead));

    //
    // now free all irps
    //
    while (!IsListEmpty(&IrpContext->IrpCompletedListHead))
    {
        //
        // remove head irp
        //
        Entry = RemoveHeadList(&IrpContext->IrpCompletedListHead);

        //
        // get irp
        //
        ListIrp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);

        //
        // free the irp
        //
        IoFreeIrp(ListIrp);
    }

    //
    // release lock
    //
    KeReleaseSpinLock(&IrpContext->Lock, OldLevel);

    KeAcquireSpinLock(&IrpContext->DeviceExtension->FileOpLock, &OldLevel);
    RemoveEntryList(&IrpContext->FileOpLink);
    KeReleaseSpinLock(&IrpContext->DeviceExtension->FileOpLock, OldLevel);

    //
    // remove context
    //
    IoStack->FileObject->FsContext = NULL;

    //
    // free context
    //
    ExFreePoolWithTag(IrpContext, HIDCLASS_TAG);

    //
    // complete request
    //
    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* Completes a read, once nobody uses the request to the minidriver any more */
static
VOID
HidClass_FinishRead(
    IN PHIDCLASS_IRP_CONTEXT IrpContext)
{
    PHIDCLASS_FILEOP_CONTEXT FileOp = IrpContext->FileOp;
    PIRP OriginalIrp = IrpContext->OriginalIrp;
    PIRP Irp = IrpContext->Irp;
    KIRQL OldLevel;
    PUCHAR Address;
    ULONG Offset;
    PHIDP_COLLECTION_DESC CollectionDescription;
    PHIDP_REPORT_IDS ReportDescription;

    DPRINT("HidClass_ReadCompleteIrp Irql %lu\n", KeGetCurrentIrql());
    DPRINT("HidClass_ReadCompleteIrp Status %lx\n", Irp->IoStatus.Status);
    DPRINT("HidClass_ReadCompleteIrp Length %lu\n", Irp->IoStatus.Information);
    DPRINT("HidClass_ReadCompleteIrp Irp %p\n", Irp);
    DPRINT("HidClass_ReadCompleteIrp InputReportBuffer %p\n", IrpContext->InputReportBuffer);
    DPRINT("HidClass_ReadCompleteIrp InputReportBufferLength %li\n", IrpContext->InputReportBufferLength);
    DPRINT("HidClass_ReadCompleteIrp OriginalIrp %p\n", IrpContext->OriginalIrp);

    //
    // copy result
    //
    if (NT_SUCCESS(Irp->IoStatus.Status) && Irp->IoStatus.Information && OriginalIrp->MdlAddress != NULL)
    {
        //
        // get address
        //
        Address = MmGetSystemAddressForMdlSafe(OriginalIrp->MdlAddress, NormalPagePriority);
        if (Address)
        {
            //
            // reports may have a report id prepended
            //
            Offset = IrpContext->HasReportID ? 1 : 0;

            //
            // get collection description
            //
            CollectionDescription = HidClassPDO_GetCollectionDescription(&IrpContext->FileOp->DeviceExtension->Common.DeviceDescription,
                                                                         IrpContext->FileOp->DeviceExtension->CollectionNumber);
            ASSERT(CollectionDescription);

            //
            // get report description
            //
            ReportDescription = HidClassPDO_GetReportDescription(&IrpContext->FileOp->DeviceExtension->Common.DeviceDescription,
                                                                 IrpContext->FileOp->DeviceExtension->CollectionNumber);
            ASSERT(ReportDescription);

            if (CollectionDescription && ReportDescription)
            {
                //
                // calculate offset
                //
                ASSERT(CollectionDescription->InputLength >= ReportDescription->InputLength);
                Offset += CollectionDescription->InputLength - ReportDescription->InputLength;
            }

            //
            // copy result
            //
            RtlCopyMemory(&Address[Offset], IrpContext->InputReportBuffer, ReportDescription->InputLength);
        }
    }

    //
    // copy result status
    //
    OriginalIrp->IoStatus.Status = Irp->IoStatus.Status;
    OriginalIrp->IoStatus.Information = NT_SUCCESS(Irp->IoStatus.Status) ? Irp->IoStatus.Information : 0;

    //
    // free input report buffer
    //
    ExFreePoolWithTag(IrpContext->InputReportBuffer, HIDCLASS_TAG);

    KeAcquireSpinLock(&FileOp->Lock, &OldLevel);

    //
    // remove from pending list and keep the irp for the next read
    //
    RemoveEntryList(&IrpContext->PendingLink);
    InsertTailList(&FileOp->IrpCompletedListHead, &Irp->Tail.Overlay.ListEntry);

    //
    // HidClass_Close frees the file op as soon as it gets the lock
    //
    if (FileOp->StopInProgress && IsListEmpty(&FileOp->ReadPendingIrpListHead))
        KeSetEvent(&FileOp->IrpReadComplete, 0, FALSE);

    IoReleaseRemoveLock(&FileOp->DeviceExtension->RemoveLock, OriginalIrp);

    KeReleaseSpinLock(&FileOp->Lock, OldLevel);

    ExFreePoolWithTag(IrpContext, HIDCLASS_TAG);

    //
    // complete original request
    //
    IoCompleteRequest(OriginalIrp, IO_NO_INCREMENT);
}

static
VOID
HidClass_DereferenceRead(
    IN PHIDCLASS_IRP_CONTEXT IrpContext,
    IN ULONG Count)
{
    KIRQL OldLevel;
    BOOLEAN IsLast;

    KeAcquireSpinLock(&IrpContext->FileOp->Lock, &OldLevel);
    ASSERT(IrpContext->RefCount >= Count);
    IrpContext->RefCount -= Count;
    IsLast = (IrpContext->RefCount == 0);
    KeReleaseSpinLock(&IrpContext->FileOp->Lock, OldLevel);

    if (IsLast)
        HidClass_FinishRead(IrpContext);
}

NTSTATUS
NTAPI
HidClass_ReadCompleteIrp(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PVOID Ctx)
{
    PHIDCLASS_IRP_CONTEXT IrpContext = Ctx;

    /* Without its cancel routine, which will not run any more, the request has one user less */
    HidClass_DereferenceRead(IrpContext,
                             IoSetCancelRoutine(IrpContext->OriginalIrp, NULL) ? 2 : 1);

    return STATUS_MORE_PROCESSING_REQUIRED;
}

static
VOID
NTAPI
HidClass_CancelRead(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PHIDCLASS_IRP_CONTEXT IrpContext = Irp->Tail.Overlay.DriverContext[0];

    IoReleaseCancelSpinLock(Irp->CancelIrql);

    /* The original request is completed when the minidriver completes this one */
    IoCancelIrp(IrpContext->Irp);
    HidClass_DereferenceRead(IrpContext, 1);
}

/* Cancels the pending reads of one or of all file objects */
VOID
HidClass_CancelReads(
    IN PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension,
    IN PHIDCLASS_FILEOP_CONTEXT FileOp OPTIONAL)
{
    PHIDCLASS_FILEOP_CONTEXT Current;
    PHIDCLASS_IRP_CONTEXT IrpContext, Found;
    PLIST_ENTRY FileOpEntry, Entry;
    KIRQL OldLevel;

    do
    {
        Found = NULL;

        KeAcquireSpinLock(&PDODeviceExtension->FileOpLock, &OldLevel);

        for (FileOpEntry = PDODeviceExtension->FileOpListHead.Flink;
             FileOpEntry != &PDODeviceExtension->FileOpListHead && !Found;
             FileOpEntry = FileOpEntry->Flink)
        {
            Current = CONTAINING_RECORD(FileOpEntry, HIDCLASS_FILEOP_CONTEXT, FileOpLink);
            if (FileOp && Current != FileOp)
                continue;

            KeAcquireSpinLockAtDpcLevel(&Current->Lock);

            for (Entry = Current->ReadPendingIrpListHead.Flink;
                 Entry != &Current->ReadPendingIrpListHead;
                 Entry = Entry->Flink)
            {
                IrpContext = CONTAINING_RECORD(Entry, HIDCLASS_IRP_CONTEXT, PendingLink);

                /* Without references the read is being completed already */
                if (!IrpContext->Cancelled && IrpContext->RefCount != 0)
                {
                    IrpContext->Cancelled = TRUE;
                    IrpContext->RefCount++;
                    Found = IrpContext;
                    break;
                }
            }

            KeReleaseSpinLockFromDpcLevel(&Current->Lock);
        }

        KeReleaseSpinLock(&PDODeviceExtension->FileOpLock, OldLevel);

        if (Found)
        {
            IoCancelIrp(Found->Irp);
            HidClass_DereferenceRead(Found, 1);
        }
    } while (Found);
}

PIRP
HidClass_GetIrp(
    IN PHIDCLASS_FILEOP_CONTEXT Context)
{
   KIRQL OldLevel;
   PIRP Irp = NULL;
   PLIST_ENTRY ListEntry;

    //
    // acquire lock
    //
    KeAcquireSpinLock(&Context->Lock, &OldLevel);

    //
    // is list empty?
    //
    if (!IsListEmpty(&Context->IrpCompletedListHead))
    {
        //
        // grab first entry
        //
        ListEntry = RemoveHeadList(&Context->IrpCompletedListHead);

        //
        // get irp
        //
        Irp = CONTAINING_RECORD(ListEntry, IRP, Tail.Overlay.ListEntry);
    }

    //
    // release lock
    //
    KeReleaseSpinLock(&Context->Lock, OldLevel);

    //
    // done
    //
    return Irp;
}

NTSTATUS
HidClass_BuildIrp(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP RequestIrp,
    IN PHIDCLASS_FILEOP_CONTEXT Context,
    IN ULONG DeviceIoControlCode,
    IN ULONG BufferLength,
    OUT PIRP *OutIrp,
    OUT PHIDCLASS_IRP_CONTEXT *OutIrpContext)
{
    PIRP Irp;
    PIO_STACK_LOCATION IoStack;
    PHIDCLASS_IRP_CONTEXT IrpContext;
    PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension;
    PHIDP_COLLECTION_DESC CollectionDescription;
    PHIDP_REPORT_IDS ReportDescription;

    //
    // get an irp from fresh list
    //
    Irp = HidClass_GetIrp(Context);
    if (!Irp)
    {
        //
        // build new irp
        //
        Irp = IoAllocateIrp(DeviceObject->StackSize, FALSE);
        if (!Irp)
        {
            //
            // no memory
            //
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    else
    {
        //
        // re-use irp
        //
        IoReuseIrp(Irp, STATUS_SUCCESS);
    }

    //
    // allocate completion context
    //
    IrpContext = ExAllocatePoolWithTag(NonPagedPool, sizeof(HIDCLASS_IRP_CONTEXT), HIDCLASS_TAG);
    if (!IrpContext)
    {
        //
        // no memory
        //
        IoFreeIrp(Irp);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // get device extension
    //
    PDODeviceExtension = DeviceObject->DeviceExtension;
    ASSERT(PDODeviceExtension->Common.IsFDO == FALSE);

    //
    // init irp context
    //
    RtlZeroMemory(IrpContext, sizeof(HIDCLASS_IRP_CONTEXT));
    IrpContext->OriginalIrp = RequestIrp;
    IrpContext->Irp = Irp;
    IrpContext->FileOp = Context;
    IrpContext->HasReportID = PDODeviceExtension->FDODeviceExtension->Common.DeviceDescription.ReportIDs[0].ReportID != 0;

    //
    // get collection description
    //
    CollectionDescription = HidClassPDO_GetCollectionDescription(&IrpContext->FileOp->DeviceExtension->Common.DeviceDescription,
                                                                 IrpContext->FileOp->DeviceExtension->CollectionNumber);
    ASSERT(CollectionDescription);

    //
    // get report description
    //
    ReportDescription = HidClassPDO_GetReportDescription(&IrpContext->FileOp->DeviceExtension->Common.DeviceDescription,
                                                         IrpContext->FileOp->DeviceExtension->CollectionNumber);
    ASSERT(ReportDescription);

    //
    // sanity check
    //
    ASSERT(CollectionDescription->InputLength >= ReportDescription->InputLength);

    //
    // get maximum report length for this device
    //
    IrpContext->InputReportBufferLength = PDODeviceExtension->FDODeviceExtension->MaxReportLength;

    //
    // allocate buffer
    //
    IrpContext->InputReportBuffer = ExAllocatePoolWithTag(NonPagedPool, IrpContext->InputReportBufferLength, HIDCLASS_TAG);
    if (!IrpContext->InputReportBuffer)
    {
        //
        // no memory
        //
        IoFreeIrp(Irp);
        ExFreePoolWithTag(IrpContext, HIDCLASS_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // get stack location
    //
    IoStack = IoGetNextIrpStackLocation(Irp);

    //
    // init stack location
    //
    IoStack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    IoStack->Parameters.DeviceIoControl.IoControlCode = DeviceIoControlCode;
    IoStack->Parameters.DeviceIoControl.OutputBufferLength = IrpContext->InputReportBufferLength;
    IoStack->Parameters.DeviceIoControl.InputBufferLength = 0;
    IoStack->Parameters.DeviceIoControl.Type3InputBuffer = NULL;
    Irp->UserBuffer = IrpContext->InputReportBuffer;
    IoStack->DeviceObject = DeviceObject;

    //
    // store result
    //
    *OutIrp = Irp;
    *OutIrpContext = IrpContext;

    //
    // done
    //
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
HidClass_Read(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PHIDCLASS_FILEOP_CONTEXT Context;
    KIRQL OldLevel;
    NTSTATUS Status;
    PIRP NewIrp;
    PHIDCLASS_IRP_CONTEXT NewIrpContext;
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension;
    PHIDP_COLLECTION_DESC CollectionDescription;

    //
    // get current stack location
    //
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    //
    // get device extension
    //
    CommonDeviceExtension = DeviceObject->DeviceExtension;
    ASSERT(CommonDeviceExtension->IsFDO == FALSE);

    //
    // sanity check
    //
    ASSERT(IoStack->FileObject);
    ASSERT(IoStack->FileObject->FsContext);

    //
    // get context
    //
    Context = IoStack->FileObject->FsContext;
    ASSERT(Context);

    //
    // FIXME support polled devices
    //
    ASSERT(Context->DeviceExtension->Common.DriverExtension->DevicesArePolled == FALSE);

    Status = IoAcquireRemoveLock(&Context->DeviceExtension->RemoveLock, Irp);
    if (!NT_SUCCESS(Status))
    {
        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_CONNECTED;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    /* The buffer has to hold a whole input report of the collection */
    CollectionDescription = HidClassPDO_GetCollectionDescription(&Context->DeviceExtension->Common.DeviceDescription,
                                                                 Context->DeviceExtension->CollectionNumber);
    if (CollectionDescription == NULL ||
        IoStack->Parameters.Read.Length < CollectionDescription->InputLength)
    {
        DPRINT1("[HIDCLASS] Read of %lu bytes is shorter than the input report\n",
                IoStack->Parameters.Read.Length);
        IoReleaseRemoveLock(&Context->DeviceExtension->RemoveLock, Irp);
        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = STATUS_INVALID_BUFFER_SIZE;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_BUFFER_SIZE;
    }

    /* The report is copied out through the MDL the I/O manager built for the read */
    if (Irp->MdlAddress == NULL ||
        MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority) == NULL)
    {
        DPRINT1("[HIDCLASS] Read has no buffer that can be mapped\n");
        IoReleaseRemoveLock(&Context->DeviceExtension->RemoveLock, Irp);
        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = STATUS_INVALID_USER_BUFFER;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_USER_BUFFER;
    }

    //
    // build irp request
    //
    Status = HidClass_BuildIrp(DeviceObject,
                               Irp,
                               Context,
                               IOCTL_HID_READ_REPORT,
                               IoStack->Parameters.Read.Length,
                               &NewIrp,
                               &NewIrpContext);
    if (!NT_SUCCESS(Status))
    {
        //
        // failed
        //
        DPRINT1("HidClass_BuildIrp failed with %x\n", Status);
        IoReleaseRemoveLock(&Context->DeviceExtension->RemoveLock, Irp);
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;
    }

    //
    // set completion routine
    //
    IoSetCompletionRoutine(NewIrp, HidClass_ReadCompleteIrp, NewIrpContext, TRUE, TRUE, TRUE);

    //
    // make next location current
    //
    IoSetNextIrpStackLocation(NewIrp);

    //
    // mark irp pending
    //
    IoMarkIrpPending(Irp);

    KeAcquireSpinLock(&Context->Lock, &OldLevel);

    if (Context->StopInProgress || Context->DeviceExtension->Removed)
    {
        /* Whoever set that may have cancelled the pending reads already */
        Status = STATUS_CANCELLED;
    }
    else
    {
        NewIrpContext->RefCount = 2;
        InsertTailList(&Context->ReadPendingIrpListHead, &NewIrpContext->PendingLink);

        Irp->Tail.Overlay.DriverContext[0] = NewIrpContext;
        IoSetCancelRoutine(Irp, HidClass_CancelRead);
        if (Irp->Cancel && IoSetCancelRoutine(Irp, NULL))
        {
            /* Cancelled before, and the cancel routine does not run */
            RemoveEntryList(&NewIrpContext->PendingLink);
            Status = STATUS_CANCELLED;
        }
    }

    KeReleaseSpinLock(&Context->Lock, OldLevel);

    if (!NT_SUCCESS(Status))
    {
        IoFreeIrp(NewIrp);
        ExFreePoolWithTag(NewIrpContext->InputReportBuffer, HIDCLASS_TAG);
        ExFreePoolWithTag(NewIrpContext, HIDCLASS_TAG);
        IoReleaseRemoveLock(&Context->DeviceExtension->RemoveLock, Irp);
        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_PENDING;
    }

    //
    // let's dispatch the request
    //
    ASSERT(Context->DeviceExtension);
    Context->DeviceExtension->Common.DriverExtension->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL](Context->DeviceExtension->FDODeviceObject, NewIrp);

    //
    // complete
    //
    return STATUS_PENDING;
}

static
NTSTATUS
NTAPI
HidClass_WriteCompletion(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PVOID Context)
{
    PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension = Context;
    NTSTATUS Status = Irp->IoStatus.Status;
    PHID_XFER_PACKET XferPacket;

    DPRINT("[HIDCLASS] HidClass_WriteCompletion(Irp %p)\n", Irp);

    ASSERT(Irp->UserBuffer);
    XferPacket = Irp->UserBuffer;

    /* The writer counts the ID, the minidriver does not if the device uses no IDs */
    if (NT_SUCCESS(Status))
        Irp->IoStatus.Information = XferPacket->reportBufferLen + (XferPacket->reportId ? 0 : 1);
    else
        Irp->IoStatus.Information = 0;

    ExFreePoolWithTag(XferPacket, HIDCLASS_TAG);
    Irp->UserBuffer = NULL; // not strictly required

    if (Irp->PendingReturned)
        IoMarkIrpPending(Irp);

    IoReleaseRemoveLock(&PDODeviceExtension->RemoveLock, Irp);
    return Status;
}

NTSTATUS
NTAPI
HidClass_Write(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PHIDCLASS_PDO_DEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
    PHID_XFER_PACKET XferPacket;
    PUCHAR Buffer;
    PHIDP_REPORT_IDS ReportDescription;
    ULONG Offset;
    UCHAR ReportId;
    ULONG Length;

    ASSERT(DeviceExtension->Common.IsFDO == FALSE);

    DPRINT("[HIDCLASS] HidClass_Write(Irp %p)\n", Irp);

    //
    // get current stack location
    //
    IoStack = IoGetCurrentIrpStackLocation(Irp);
    Length = IoStack->Parameters.Write.Length;
    if (Length < 1)
    {
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_PARAMETER;
    }
    /* Collection PDOs use direct I/O, so the report comes in an MDL */
    Buffer = Irp->MdlAddress ? MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority) : NULL;
    if (!Buffer)
    {
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* A longer buffer is fine, programs may use one size for all reports */
    ReportId = Buffer[0];
    ReportDescription = HidClassPDO_GetReportDescriptionByReportID(&DeviceExtension->Common.DeviceDescription,
                                                                   DeviceExtension->CollectionNumber,
                                                                   ReportId);
    Offset = ReportId ? 0 : 1;
    if (!ReportDescription ||
        !ReportDescription->OutputLength ||
        Length < ReportDescription->OutputLength + Offset)
    {
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_PARAMETER;
    }

    //
    // allocate request
    //
    XferPacket = ExAllocatePoolWithTag(NonPagedPool, sizeof(*XferPacket), HIDCLASS_TAG);
    if (!XferPacket)
    {
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (!NT_SUCCESS(IoAcquireRemoveLock(&DeviceExtension->RemoveLock, Irp)))
    {
        ExFreePoolWithTag(XferPacket, HIDCLASS_TAG);
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_CONNECTED;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    RtlZeroMemory(XferPacket, sizeof(*XferPacket));
    /* The ID is a part of the report only if the device uses report IDs */
    XferPacket->reportBufferLen = ReportDescription->OutputLength;
    XferPacket->reportBuffer = Buffer + Offset;
    XferPacket->reportId = ReportId;

    IoStack = IoGetNextIrpStackLocation(Irp);
    IoStack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    IoStack->Parameters.DeviceIoControl.IoControlCode = IOCTL_HID_WRITE_REPORT;
    IoStack->Parameters.DeviceIoControl.InputBufferLength = sizeof(*XferPacket);
    Irp->UserBuffer = XferPacket;

    //
    // set completion routine
    //
    IoSetCompletionRoutine(Irp,
                           HidClass_WriteCompletion,
                           DeviceExtension,
                           TRUE,
                           TRUE,
                           TRUE);

    //
    // make next location current
    //
    IoSetNextIrpStackLocation(Irp);

    //
    // mark irp pending
    //
    IoMarkIrpPending(Irp);

    //
    // let's dispatch the request
    //
    DeviceExtension->Common.DriverExtension->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL](DeviceExtension->FDODeviceObject, Irp);

    //
    // complete
    //
    return STATUS_PENDING;
}

/* Sends a request to the minidriver and waits for it */
static
NTSTATUS
HidClassPDO_CallMinidriver(
    IN PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension,
    IN ULONG IoControlCode,
    IN PVOID InputBuffer OPTIONAL,
    IN ULONG InputBufferLength,
    IN PVOID OutputBuffer OPTIONAL,
    IN PMDL Mdl OPTIONAL,
    IN ULONG OutputBufferLength,
    OUT PULONG_PTR Information)
{
    PDEVICE_OBJECT FDODeviceObject = PDODeviceExtension->FDODeviceObject;
    PIO_STACK_LOCATION IoStack;
    NTSTATUS Status;
    PIRP Irp;

    *Information = 0;

    Irp = IoAllocateIrp(FDODeviceObject->StackSize, FALSE);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;

    IoStack = IoGetNextIrpStackLocation(Irp);
    IoStack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    IoStack->Parameters.DeviceIoControl.IoControlCode = IoControlCode;
    IoStack->Parameters.DeviceIoControl.InputBufferLength = InputBufferLength;
    IoStack->Parameters.DeviceIoControl.OutputBufferLength = OutputBufferLength;
    IoStack->Parameters.DeviceIoControl.Type3InputBuffer = InputBuffer;
    Irp->UserBuffer = OutputBuffer;
    Irp->MdlAddress = Mdl;
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;

    Status = HidClassFDO_DispatchRequestSynchronous(FDODeviceObject, Irp);
    if (NT_SUCCESS(Status))
        *Information = Irp->IoStatus.Information;

    /* The MDL belongs to the request of the program */
    Irp->MdlAddress = NULL;
    IoFreeIrp(Irp);
    return Status;
}

/* Gets or sets one feature, input or output report */
static
NTSTATUS
HidClassPDO_TransferReport(
    IN PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension,
    IN PIRP Irp,
    OUT PULONG_PTR Information)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    ULONG IoControlCode = IoStack->Parameters.DeviceIoControl.IoControlCode;
    PHIDP_REPORT_IDS ReportDescription;
    HID_XFER_PACKET XferPacket;
    ULONG BufferLength;
    ULONG ReportLength;
    ULONG Offset;
    PUCHAR Buffer;
    UCHAR ReportId;
    BOOLEAN IsGet;

    IsGet = (IoControlCode == IOCTL_HID_GET_FEATURE || IoControlCode == IOCTL_HID_GET_INPUT_REPORT);
    if (IsGet)
    {
        BufferLength = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
        if (!BufferLength || !Irp->MdlAddress)
            return STATUS_INVALID_USER_BUFFER;

        Buffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
        if (!Buffer)
            return STATUS_INSUFFICIENT_RESOURCES;
    }
    else
    {
        BufferLength = IoStack->Parameters.DeviceIoControl.InputBufferLength;
        Buffer = Irp->AssociatedIrp.SystemBuffer;
        if (!BufferLength || !Buffer)
            return STATUS_INVALID_USER_BUFFER;
    }

    /* The first byte of the buffer is always the report ID, 0 if the device uses no IDs */
    ReportId = Buffer[0];
    ReportDescription = HidClassPDO_GetReportDescriptionByReportID(&PDODeviceExtension->Common.DeviceDescription,
                                                                   PDODeviceExtension->CollectionNumber,
                                                                   ReportId);
    if (!ReportDescription)
        return STATUS_INVALID_PARAMETER;

    if (IoControlCode == IOCTL_HID_GET_INPUT_REPORT)
        ReportLength = ReportDescription->InputLength;
    else if (IoControlCode == IOCTL_HID_SET_OUTPUT_REPORT)
        ReportLength = ReportDescription->OutputLength;
    else
        ReportLength = ReportDescription->FeatureLength;

    /* The minidriver gets the ID only if it is a part of the report */
    Offset = ReportId ? 0 : 1;
    if (!ReportLength || BufferLength < ReportLength + Offset)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&XferPacket, sizeof(XferPacket));
    XferPacket.reportBuffer = Buffer + Offset;
    XferPacket.reportBufferLen = IsGet ? BufferLength - Offset : ReportLength;
    XferPacket.reportId = ReportId;

    return HidClassPDO_CallMinidriver(PDODeviceExtension,
                                      IoControlCode,
                                      NULL,
                                      IsGet ? 0 : sizeof(XferPacket),
                                      &XferPacket,
                                      NULL,
                                      IsGet ? sizeof(XferPacket) : 0,
                                      Information);
}

/* Gets one of the strings that every device can have */
static
NTSTATUS
HidClassPDO_GetString(
    IN PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension,
    IN PIRP Irp,
    IN USHORT StringId,
    OUT PULONG_PTR Information)
{
    ULONG Length = IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID Buffer;

    if (!Length || !Irp->MdlAddress)
        return STATUS_INVALID_USER_BUFFER;

    Buffer = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;

    return HidClassPDO_CallMinidriver(PDODeviceExtension,
                                      IOCTL_HID_GET_STRING,
                                      UlongToPtr(StringId | (HIDCLASS_STRING_LANGUAGE << 16)),
                                      sizeof(ULONG),
                                      Buffer,
                                      NULL,
                                      Length,
                                      Information);
}

static
NTSTATUS
HidClassPDO_DeviceControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension;
    PHID_COLLECTION_INFORMATION CollectionInformation;
    PHIDP_COLLECTION_DESC CollectionDescription;
    PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension;
    PHIDCLASS_FILEOP_CONTEXT Context;
    ULONG_PTR Information = 0;
    NTSTATUS Status;

    //
    // get device extension
    //
    CommonDeviceExtension = DeviceObject->DeviceExtension;

    ASSERT(CommonDeviceExtension->IsFDO == FALSE);

    //
    // get pdo device extension
    //
    PDODeviceExtension = DeviceObject->DeviceExtension;

    //
    // get stack location
    //
    IoStack = IoGetCurrentIrpStackLocation(Irp);

    switch (IoStack->Parameters.DeviceIoControl.IoControlCode)
    {
        case IOCTL_HID_GET_COLLECTION_INFORMATION:
        {
            //
            // check if output buffer is big enough
            //
            if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(HID_COLLECTION_INFORMATION))
            {
                //
                // invalid buffer size
                //
                Irp->IoStatus.Information = 0;
                Irp->IoStatus.Status = STATUS_INVALID_BUFFER_SIZE;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return STATUS_INVALID_BUFFER_SIZE;
            }

            //
            // get output buffer
            //
            CollectionInformation = Irp->AssociatedIrp.SystemBuffer;
            ASSERT(CollectionInformation);

            //
            // get collection description
            //
            CollectionDescription = HidClassPDO_GetCollectionDescription(&CommonDeviceExtension->DeviceDescription,
                                                                         PDODeviceExtension->CollectionNumber);
            ASSERT(CollectionDescription);

            //
            // init result buffer
            //
            CollectionInformation->DescriptorSize = CollectionDescription->PreparsedDataLength;
            CollectionInformation->Polled = CommonDeviceExtension->DriverExtension->DevicesArePolled;
            CollectionInformation->VendorID = CommonDeviceExtension->Attributes.VendorID;
            CollectionInformation->ProductID = CommonDeviceExtension->Attributes.ProductID;
            CollectionInformation->VersionNumber = CommonDeviceExtension->Attributes.VersionNumber;

            //
            // complete request
            //
            Irp->IoStatus.Information = sizeof(HID_COLLECTION_INFORMATION);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return STATUS_SUCCESS;
        }
        case IOCTL_HID_GET_COLLECTION_DESCRIPTOR:
        {
            ULONG Length;

            //
            // get collection description
            //
            CollectionDescription = HidClassPDO_GetCollectionDescription(&CommonDeviceExtension->DeviceDescription,
                                                                         PDODeviceExtension->CollectionNumber);
            ASSERT(CollectionDescription);

            /* METHOD_NEITHER, so the output is the caller's raw buffer */
            if (!Irp->UserBuffer)
            {
                Irp->IoStatus.Information = 0;
                Irp->IoStatus.Status = STATUS_INVALID_USER_BUFFER;
                IoCompleteRequest(Irp, IO_NO_INCREMENT);
                return STATUS_INVALID_USER_BUFFER;
            }

            /* A short buffer receives what fits and the full size is reported */
            Length = IoStack->Parameters.DeviceIoControl.OutputBufferLength;
            Status = STATUS_SUCCESS;
            if (Length < CollectionDescription->PreparsedDataLength)
                Status = STATUS_INVALID_BUFFER_SIZE;
            else
                Length = CollectionDescription->PreparsedDataLength;

            _SEH2_TRY
            {
                if (Irp->RequestorMode != KernelMode)
                    ProbeForWrite(Irp->UserBuffer, IoStack->Parameters.DeviceIoControl.OutputBufferLength, sizeof(UCHAR));

                RtlCopyMemory(Irp->UserBuffer, CollectionDescription->PreparsedData, Length);
            }
            _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
            {
                Status = _SEH2_GetExceptionCode();
            }
            _SEH2_END;

            Irp->IoStatus.Information = NT_SUCCESS(Status) || (Status == STATUS_INVALID_BUFFER_SIZE) ?
                                        CollectionDescription->PreparsedDataLength : 0;
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;
        }
        case IOCTL_HID_GET_FEATURE:
        case IOCTL_HID_SET_FEATURE:
        case IOCTL_HID_GET_INPUT_REPORT:
        case IOCTL_HID_SET_OUTPUT_REPORT:
            Status = HidClassPDO_TransferReport(PDODeviceExtension, Irp, &Information);
            break;

        case IOCTL_HID_GET_MANUFACTURER_STRING:
            Status = HidClassPDO_GetString(PDODeviceExtension, Irp, HID_STRING_ID_IMANUFACTURER, &Information);
            break;

        case IOCTL_HID_GET_PRODUCT_STRING:
            Status = HidClassPDO_GetString(PDODeviceExtension, Irp, HID_STRING_ID_IPRODUCT, &Information);
            break;

        case IOCTL_HID_GET_SERIALNUMBER_STRING:
            Status = HidClassPDO_GetString(PDODeviceExtension, Irp, HID_STRING_ID_ISERIALNUMBER, &Information);
            break;

        case IOCTL_HID_GET_INDEXED_STRING:
        {
            ULONG StringIndex;

            if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(ULONG) ||
                !Irp->AssociatedIrp.SystemBuffer)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }
            if (!IoStack->Parameters.DeviceIoControl.OutputBufferLength || !Irp->MdlAddress)
            {
                Status = STATUS_INVALID_USER_BUFFER;
                break;
            }

            StringIndex = *(PULONG)Irp->AssociatedIrp.SystemBuffer & 0xFFFF;
            Status = HidClassPDO_CallMinidriver(PDODeviceExtension,
                                                IOCTL_HID_GET_INDEXED_STRING,
                                                UlongToPtr(StringIndex | (HIDCLASS_STRING_LANGUAGE << 16)),
                                                sizeof(ULONG),
                                                NULL,
                                                Irp->MdlAddress,
                                                IoStack->Parameters.DeviceIoControl.OutputBufferLength,
                                                &Information);
            break;
        }

        case IOCTL_GET_PHYSICAL_DESCRIPTOR:
            if (!IoStack->Parameters.DeviceIoControl.OutputBufferLength || !Irp->MdlAddress)
            {
                Status = STATUS_INVALID_USER_BUFFER;
                break;
            }

            Status = HidClassPDO_CallMinidriver(PDODeviceExtension,
                                                IOCTL_GET_PHYSICAL_DESCRIPTOR,
                                                NULL,
                                                0,
                                                NULL,
                                                Irp->MdlAddress,
                                                IoStack->Parameters.DeviceIoControl.OutputBufferLength,
                                                &Information);
            break;

        case IOCTL_HID_FLUSH_QUEUE:
            /* No reports are kept, a read always waits for the next one of the device */
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_GET_NUM_DEVICE_INPUT_BUFFERS:
            if (IoStack->Parameters.DeviceIoControl.OutputBufferLength < sizeof(ULONG))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }

            Context = IoStack->FileObject ? IoStack->FileObject->FsContext : NULL;
            if (!Context)
            {
                Status = STATUS_INVALID_DEVICE_REQUEST;
                break;
            }
            *(PULONG)Irp->AssociatedIrp.SystemBuffer = Context->NumInputBuffers;
            Information = sizeof(ULONG);
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_SET_NUM_DEVICE_INPUT_BUFFERS:
        {
            ULONG NumInputBuffers;

            if (IoStack->Parameters.DeviceIoControl.InputBufferLength < sizeof(ULONG))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }

            NumInputBuffers = *(PULONG)Irp->AssociatedIrp.SystemBuffer;
            if (NumInputBuffers < HIDCLASS_MIN_INPUT_BUFFERS || NumInputBuffers > HIDCLASS_MAX_INPUT_BUFFERS)
            {
                Status = STATUS_INVALID_PARAMETER;
                break;
            }

            Context = IoStack->FileObject ? IoStack->FileObject->FsContext : NULL;
            if (!Context)
            {
                Status = STATUS_INVALID_DEVICE_REQUEST;
                break;
            }
            Context->NumInputBuffers = NumInputBuffers;
            Status = STATUS_SUCCESS;
            break;
        }

        default:
            DPRINT1("[HIDCLASS] DeviceControl IoControlCode 0x%x not implemented\n", IoStack->Parameters.DeviceIoControl.IoControlCode);
            Status = STATUS_NOT_SUPPORTED;
            break;
    }

    Irp->IoStatus.Information = Information;
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
NTAPI
HidClass_DeviceControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension = DeviceObject->DeviceExtension;
    PHIDCLASS_PDO_DEVICE_EXTENSION PDODeviceExtension;
    NTSTATUS Status;

    //
    // only PDO are supported
    //
    if (CommonDeviceExtension->IsFDO)
    {
        //
        // invalid request
        //
        DPRINT1("[HIDCLASS] DeviceControl Irp for FDO arrived\n");
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER_1;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_PARAMETER_1;
    }

    PDODeviceExtension = DeviceObject->DeviceExtension;

    if (!NT_SUCCESS(IoAcquireRemoveLock(&PDODeviceExtension->RemoveLock, Irp)))
    {
        Irp->IoStatus.Information = 0;
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_CONNECTED;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    /* Completes the request before it returns */
    Status = HidClassPDO_DeviceControl(DeviceObject, Irp);

    IoReleaseRemoveLock(&PDODeviceExtension->RemoveLock, Irp);
    return Status;
}

NTSTATUS
NTAPI
HidClass_Cleanup(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension = DeviceObject->DeviceExtension;
    PFILE_OBJECT FileObject = IoGetCurrentIrpStackLocation(Irp)->FileObject;

    if (!CommonDeviceExtension->IsFDO && FileObject && FileObject->FsContext)
        HidClass_CancelReads(DeviceObject->DeviceExtension, FileObject->FsContext);

    Irp->IoStatus.Information = 0;
    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
HidClass_InternalDeviceControl(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    DPRINT1("[HIDCLASS] Internal request 0x%x not supported\n",
            IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.IoControlCode);
    Irp->IoStatus.Information = 0;
    Irp->IoStatus.Status = STATUS_NOT_IMPLEMENTED;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
HidClass_Power(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension;
    CommonDeviceExtension = DeviceObject->DeviceExtension;

    if (CommonDeviceExtension->IsFDO)
    {
        IoCopyCurrentIrpStackLocationToNext(Irp);
        return HidClassFDO_DispatchRequest(DeviceObject, Irp);
    }
    else
    {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        PoStartNextPowerIrp(Irp);
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
}

NTSTATUS
NTAPI
HidClass_PnP(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension;

    //
    // get common device extension
    //
    CommonDeviceExtension = DeviceObject->DeviceExtension;

    //
    // check type of device object
    //
    if (CommonDeviceExtension->IsFDO)
    {
        //
        // handle request
        //
        return HidClassFDO_PnP(DeviceObject, Irp);
    }
    else
    {
        //
        // handle request
        //
        return HidClassPDO_PnP(DeviceObject, Irp);
    }
}

NTSTATUS
NTAPI
HidClass_DispatchDefault(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PHIDCLASS_COMMON_DEVICE_EXTENSION CommonDeviceExtension;

    //
    // get common device extension
    //
    CommonDeviceExtension = DeviceObject->DeviceExtension;

    //
    // FIXME: support PDO
    //
    ASSERT(CommonDeviceExtension->IsFDO == TRUE);

    //
    // skip current irp stack location
    //
    IoSkipCurrentIrpStackLocation(Irp);

    //
    // dispatch to lower device object
    //
    return IoCallDriver(CommonDeviceExtension->HidDeviceExtension.NextDeviceObject, Irp);
}

NTSTATUS
NTAPI
HidClassDispatch(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IoStack;

    //
    // get current stack location
    //
    IoStack = IoGetCurrentIrpStackLocation(Irp);
    DPRINT("[HIDCLASS] Dispatch Major %x Minor %x\n", IoStack->MajorFunction, IoStack->MinorFunction);

    //
    // dispatch request based on major function
    //
    switch (IoStack->MajorFunction)
    {
        case IRP_MJ_CREATE:
            return HidClass_Create(DeviceObject, Irp);
        case IRP_MJ_CLEANUP:
            return HidClass_Cleanup(DeviceObject, Irp);
        case IRP_MJ_CLOSE:
            return HidClass_Close(DeviceObject, Irp);
        case IRP_MJ_READ:
            return HidClass_Read(DeviceObject, Irp);
        case IRP_MJ_WRITE:
            return HidClass_Write(DeviceObject, Irp);
        case IRP_MJ_DEVICE_CONTROL:
            return HidClass_DeviceControl(DeviceObject, Irp);
        case IRP_MJ_INTERNAL_DEVICE_CONTROL:
           return HidClass_InternalDeviceControl(DeviceObject, Irp);
        case IRP_MJ_POWER:
            return HidClass_Power(DeviceObject, Irp);
        case IRP_MJ_PNP:
            return HidClass_PnP(DeviceObject, Irp);
        default:
            return HidClass_DispatchDefault(DeviceObject, Irp);
    }
}

/**
 * @brief
 * Lets a minidriver report that its device came or went.
 *
 * @param[in] DeviceObject
 * The functional device object hidclass created for the minidriver.
 */
NTSTATUS
NTAPI
HidNotifyPresence(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ BOOLEAN IsPresent)
{
    PHIDCLASS_FDO_EXTENSION FDODeviceExtension = DeviceObject->DeviceExtension;

    if (!FDODeviceExtension || !FDODeviceExtension->Common.IsFDO)
        return STATUS_INVALID_PARAMETER;

    if (FDODeviceExtension->NotPresent == !IsPresent)
        return STATUS_SUCCESS;

    FDODeviceExtension->NotPresent = !IsPresent;
    IoInvalidateDeviceRelations(FDODeviceExtension->Common.HidDeviceExtension.PhysicalDeviceObject, BusRelations);
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
HidRegisterMinidriver(
    IN PHID_MINIDRIVER_REGISTRATION MinidriverRegistration)
{
    NTSTATUS Status;
    PHIDCLASS_DRIVER_EXTENSION DriverExtension;

    /* check if the version matches */
    if (MinidriverRegistration->Revision > HID_REVISION)
    {
        /* revision mismatch */
        ASSERT(FALSE);
        return STATUS_REVISION_MISMATCH;
    }

    /* now allocate the driver object extension */
    Status = IoAllocateDriverObjectExtension(MinidriverRegistration->DriverObject,
                                             ClientIdentificationAddress,
                                             sizeof(HIDCLASS_DRIVER_EXTENSION),
                                             (PVOID *)&DriverExtension);
    if (!NT_SUCCESS(Status))
    {
        /* failed to allocate driver extension */
        ASSERT(FALSE);
        return Status;
    }

    /* zero driver extension */
    RtlZeroMemory(DriverExtension, sizeof(HIDCLASS_DRIVER_EXTENSION));

    /* init driver extension */
    DriverExtension->DriverObject = MinidriverRegistration->DriverObject;
    DriverExtension->DeviceExtensionSize = MinidriverRegistration->DeviceExtensionSize;
    DriverExtension->DevicesArePolled = MinidriverRegistration->DevicesArePolled;
    DriverExtension->AddDevice = MinidriverRegistration->DriverObject->DriverExtension->AddDevice;
    DriverExtension->DriverUnload = MinidriverRegistration->DriverObject->DriverUnload;

    /* copy driver dispatch routines */
    RtlCopyMemory(DriverExtension->MajorFunction,
                  MinidriverRegistration->DriverObject->MajorFunction,
                  sizeof(PDRIVER_DISPATCH) * (IRP_MJ_MAXIMUM_FUNCTION + 1));

    /* initialize lock */
    KeInitializeSpinLock(&DriverExtension->Lock);

    /* now replace dispatch routines */
    DriverExtension->DriverObject->DriverExtension->AddDevice = HidClassAddDevice;
    DriverExtension->DriverObject->DriverUnload = HidClassDriverUnload;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_CREATE] = HidClassDispatch;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_CLEANUP] = HidClassDispatch;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_CLOSE] = HidClassDispatch;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_READ] = HidClassDispatch;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_WRITE] = HidClassDispatch;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = HidClassDispatch;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = HidClassDispatch;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_POWER] = HidClassDispatch;
    DriverExtension->DriverObject->MajorFunction[IRP_MJ_PNP] = HidClassDispatch;

    /* done */
    return STATUS_SUCCESS;
}
