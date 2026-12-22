/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS Kernel Streaming
 * FILE:            drivers/wdm/audio/filters/kmixer/filter.c
 * PURPOSE:         Mixer filter: one per device pin it mixes for
 * PROGRAMMER:      Johannes Anderwald
 */

#include "kmixer.h"

#define NDEBUG
#include <debug.h>

NTSTATUS
NTAPI
Dispatch_fnDeviceIoControl(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

NTSTATUS
NTAPI
Dispatch_fnClose(
    PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PKMIXER_FILTER Filter = (PKMIXER_FILTER)IoStack->FileObject->FsContext;

    /* every pin holds a reference on the filter, so none is left */
    ASSERT(IsListEmpty(&Filter->SinkList));
    ASSERT(Filter->Source == NULL);

    KsFreeObjectHeader(Filter->ObjectHeader);
    ExFreePoolWithTag(Filter, TAG_KMIXER);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static KSDISPATCH_TABLE DispatchTable =
{
    Dispatch_fnDeviceIoControl,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    Dispatch_fnClose,
    KsDispatchInvalidDeviceRequest,
    KsDispatchInvalidDeviceRequest,
    KsDispatchFastIoDeviceControlFailure,
    KsDispatchFastReadFailure,
    KsDispatchFastWriteFailure,
};

NTSTATUS
NTAPI
DispatchCreateKMixPin(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PKMIXER_FILTER Filter;
    NTSTATUS Status;

    ASSERT(IoStack->FileObject->RelatedFileObject);
    Filter = (PKMIXER_FILTER)IoStack->FileObject->RelatedFileObject->FsContext;

    Status = CreatePin(Filter, Irp);

    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
NTAPI
DispatchCreateKMix(
    IN  PDEVICE_OBJECT DeviceObject,
    IN  PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PKMIXER_FILTER Filter;
    NTSTATUS Status;

    DPRINT("DispatchCreateKMix entered\n");

    /* the mixer is built into graphs by sysaudio only */
    if (Irp->RequestorMode == UserMode)
    {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    Filter = ExAllocatePoolZero(NonPagedPool, sizeof(KMIXER_FILTER), TAG_KMIXER);
    if (!Filter)
    {
        Irp->IoStatus.Status = STATUS_INSUFFICIENT_RESOURCES;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    KeInitializeSpinLock(&Filter->Lock);
    InitializeListHead(&Filter->SinkList);
    Filter->CreateItem.Create = DispatchCreateKMixPin;
    RtlInitUnicodeString(&Filter->CreateItem.ObjectClass, KSSTRING_Pin);

    Status = KsAllocateObjectHeader(&Filter->ObjectHeader, 1, &Filter->CreateItem, Irp, &DispatchTable);
    if (NT_SUCCESS(Status))
    {
        IoStack->FileObject->FsContext = Filter;
    }
    else
    {
        ExFreePoolWithTag(Filter, TAG_KMIXER);
    }

    Irp->IoStatus.Information = 0;
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
NTAPI
KMixAllocateDeviceHeader(
    IN PKMIXER_DEVICE_EXT DeviceExtension)
{
    PKSOBJECT_CREATE_ITEM CreateItem;

    /* allocate create item */
    CreateItem = ExAllocatePoolZero(NonPagedPool, sizeof(KSOBJECT_CREATE_ITEM) * 2, TAG_KMIXER);
    if (!CreateItem)
        return STATUS_INSUFFICIENT_RESOURCES;

    CreateItem[0].Create = DispatchCreateKMix;
    RtlInitUnicodeString(&CreateItem[0].ObjectClass, L"GLOBAL");
    CreateItem[1].Create = DispatchCreateKMix;
    RtlInitUnicodeString(&CreateItem[1].ObjectClass, KSSTRING_Filter);

    return KsAllocateDeviceHeader(&DeviceExtension->KsDeviceHeader, 2, CreateItem);
}
