/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     A device that gives the requests of a program to the handlers of ks.sys
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

#include <kmt_test.h>
#include <windef.h>
#include <ks.h>
#include "KsTest.h"

typedef struct _REQUEST_EXTENSION
{
    KSDEVICE_HEADER Header;     /* ks looks for it here */
    LIST_ENTRY Events;
    KSPIN_LOCK EventLock;
    PKSDEFAULTCLOCK Clock;
    ULONGLONG Value;
    KSOBJECT_CREATE_ITEM CreateItem;
    SECURITY_DESCRIPTOR SecurityDescriptor;
} REQUEST_EXTENSION, *PREQUEST_EXTENSION;

static const GUID TestSet = { STATIC_KSTEST_SET };
static const GUID OtherSet = { STATIC_KSTEST_OTHER_SET };
static const GUID PinSet = { STATIC_KSPROPSETID_Pin };
static const GUID ClockSet = { STATIC_KSPROPSETID_Clock };
static const WCHAR AllocatorClass[] = KSSTRING_Allocator;
static const WCHAR ClockClass[] = KSSTRING_Clock;

static PDEVICE_OBJECT RequestDevice;

/* The program can change its own buffers, so a handler has to get copies */
static
BOOLEAN
IsCaptured(
    _In_ PIRP Irp,
    _In_ PVOID Request,
    _In_ PVOID Data)
{
    return Request != IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.Type3InputBuffer &&
           Data != Irp->UserBuffer &&
           (ULONG_PTR)Request >= (ULONG_PTR)MmSystemRangeStart &&
           (!Data || (ULONG_PTR)Data >= (ULONG_PTR)MmSystemRangeStart);
}

static
NTSTATUS
NTAPI
ValueHandler(
    _In_ PIRP Irp,
    _In_ PKSIDENTIFIER Request,
    _Inout_ PVOID Data)
{
    PREQUEST_EXTENSION Extension = RequestDevice->DeviceExtension;

    if (!IsCaptured(Irp, Request, Data))
        return STATUS_DATA_ERROR;

    if (Request->Flags & KSPROPERTY_TYPE_SET)
    {
        Extension->Value = *(PULONGLONG)Data;
    }
    else
    {
        *(PULONGLONG)Data = Extension->Value;
        Irp->IoStatus.Information = sizeof(ULONGLONG);
    }
    return STATUS_SUCCESS;
}

/* Turns the value around, by what the item says it does */
static
NTSTATUS
NTAPI
MethodHandler(
    _In_ PIRP Irp,
    _In_ PKSIDENTIFIER Request,
    _Inout_ PVOID Data)
{
    PREQUEST_EXTENSION Extension = RequestDevice->DeviceExtension;

    if (Request->Id == KSTEST_METHOD_SOURCE)
    {
        /* the buffer of the program itself, locked */
        if (Data != Irp->UserBuffer || !Irp->MdlAddress || !(Irp->MdlAddress->MdlFlags & MDL_PAGES_LOCKED))
            return STATUS_DATA_ERROR;
        *(PULONGLONG)MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority) = Extension->Value;
        return STATUS_SUCCESS;
    }

    if (!IsCaptured(Irp, Request, Data))
        return STATUS_DATA_ERROR;

    switch (Request->Id)
    {
        case KSTEST_METHOD_READ:
            Extension->Value = *(PULONGLONG)Data;
            break;
        case KSTEST_METHOD_WRITE:
            *(PULONGLONG)Data = Extension->Value;
            Irp->IoStatus.Information = sizeof(ULONGLONG);
            break;
        case KSTEST_METHOD_MODIFY:
            *(PULONGLONG)Data = ~*(PULONGLONG)Data;
            Irp->IoStatus.Information = sizeof(ULONGLONG);
            break;
        case KSTEST_METHOD_SIZE:
            *(PULONGLONG)Data = Extension->Value;
            Irp->IoStatus.Information = 2 * sizeof(ULONGLONG);
            return (Request->Flags & KSMETHOD_TYPE_TOPOLOGY) ? STATUS_MORE_ENTRIES : STATUS_SUCCESS;
    }
    return STATUS_SUCCESS;
}

static const KSDATARANGE Range1 = { { sizeof(KSDATARANGE), 0, 1 } };
static const struct
{
    KSDATARANGE Range;
    ULONGLONG Extra;
} Range2 = { { { sizeof(KSDATARANGE) + sizeof(ULONGLONG), 0, 2 } }, 0x5a5a5a5a5a5a5a5aULL };
static const PKSDATARANGE Ranges[] = { (PKSDATARANGE)&Range1, (PKSDATARANGE)&Range2 };

static const KSPIN_DESCRIPTOR Pins[] =
{
    { 0, NULL, 0, NULL, RTL_NUMBER_OF(Ranges), Ranges, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_BOTH, NULL, NULL }
};

static
NTSTATUS
NTAPI
PinHandler(
    _In_ PIRP Irp,
    _In_ PKSIDENTIFIER Request,
    _Inout_ PVOID Data)
{
    return KsPinPropertyHandler(Irp, Request, Data, RTL_NUMBER_OF(Pins), Pins);
}

static
NTSTATUS
NTAPI
Intersect(
    _In_ PIRP Irp,
    _In_ PKSP_PIN Pin,
    _In_ PKSDATARANGE DataRange,
    _Out_opt_ PVOID Data)
{
    PUCHAR End = (PUCHAR)Pin + IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.InputBufferLength;

    if ((PUCHAR)(DataRange + 1) > End || DataRange->FormatSize > (ULONG_PTR)(End - (PUCHAR)DataRange))
        return STATUS_DATA_ERROR;

    if (DataRange->SampleSize != KSTEST_SAMPLE_SIZE)
        return STATUS_NO_MATCH;

    *(PULONG)Data = DataRange->SampleSize;
    Irp->IoStatus.Information = sizeof(ULONG);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
IntersectionHandler(
    _In_ PIRP Irp,
    _In_ PKSIDENTIFIER Request,
    _Inout_ PVOID Data)
{
    return KsPinDataIntersection(Irp, (PKSP_PIN)Request, Data, RTL_NUMBER_OF(Pins), Pins, Intersect);
}

static DEFINE_KSPROPERTY_TABLE(ValueItems)
{
    DEFINE_KSPROPERTY_ITEM(KSTEST_PROPERTY_VALUE, ValueHandler, sizeof(KSPROPERTY), sizeof(ULONGLONG),
                           ValueHandler, NULL, 0, NULL, NULL, 0)
};

static DEFINE_KSPROPERTY_TABLE(PinItems)
{
    DEFINE_KSPROPERTY_ITEM_PIN_DATARANGES(PinHandler),
    DEFINE_KSPROPERTY_ITEM_PIN_INTERFACES(PinHandler),
    DEFINE_KSPROPERTY_ITEM_PIN_DATAINTERSECTION(IntersectionHandler)
};

static const KSPROPERTY_SET PropertySets[] =
{
    { &TestSet, RTL_NUMBER_OF(ValueItems), ValueItems, 0, NULL },
    { &PinSet, RTL_NUMBER_OF(PinItems), PinItems, 0, NULL }
};

static const KSMETHOD_ITEM MethodItems[] =
{
    DEFINE_KSMETHOD_ITEM(KSTEST_METHOD_READ, KSMETHOD_TYPE_READ, MethodHandler, sizeof(KSMETHOD), sizeof(ULONGLONG), NULL),
    DEFINE_KSMETHOD_ITEM(KSTEST_METHOD_WRITE, KSMETHOD_TYPE_WRITE, MethodHandler, sizeof(KSMETHOD), sizeof(ULONGLONG), NULL),
    DEFINE_KSMETHOD_ITEM(KSTEST_METHOD_MODIFY, KSMETHOD_TYPE_MODIFY, MethodHandler, sizeof(KSMETHOD), sizeof(ULONGLONG), NULL),
    DEFINE_KSMETHOD_ITEM(KSTEST_METHOD_SOURCE, KSMETHOD_TYPE_SOURCE | KSMETHOD_TYPE_WRITE, MethodHandler, sizeof(KSMETHOD), sizeof(ULONGLONG), NULL),
    DEFINE_KSMETHOD_ITEM(KSTEST_METHOD_SIZE, KSMETHOD_TYPE_WRITE, MethodHandler, sizeof(KSMETHOD), sizeof(ULONGLONG), NULL)
};

static const KSMETHOD_SET MethodSets[] =
{
    { &TestSet, RTL_NUMBER_OF(MethodItems), MethodItems, 0, NULL },
    { &OtherSet, RTL_NUMBER_OF(MethodItems), MethodItems, 0, NULL }
};

/* It has to take the event out of the list, which is locked */
static
VOID
NTAPI
RemoveEventHandler(
    _In_ PFILE_OBJECT FileObject,
    _In_ PKSEVENT_ENTRY EventEntry)
{
    PREQUEST_EXTENSION Extension = RequestDevice->DeviceExtension;

    ok_eq_pointer(EventEntry->FileObject, FileObject);
    ok_irql(DISPATCH_LEVEL);
    RemoveEntryList(&EventEntry->ListEntry);
    Extension->Value++;
}

static const KSEVENT_ITEM EventItems[] =
{
    { 0, sizeof(KSEVENTDATA), 0, NULL, NULL, NULL },
    { KSTEST_EVENT_REMOVE, sizeof(KSEVENTDATA), 0, NULL, RemoveEventHandler, NULL }
};

static KSEVENT_SET EventSets[] =
{
    { &TestSet, RTL_NUMBER_OF(EventItems), EventItems },
    { &OtherSet, RTL_NUMBER_OF(EventItems), EventItems }
};

/* Tells the program in the first header how many buffers are locked */
static
NTSTATUS
StreamRequest(
    _In_ PIRP Irp,
    _In_ ULONG Flags)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PKSSTREAM_HEADER Header;
    PVOID Extra;
    ULONG Mdls = 0;
    PMDL Mdl;
    NTSTATUS Status;

    Status = KsProbeStreamIrp(Irp, Flags | KSPROBE_ALLOCATEMDL | KSPROBE_PROBEANDLOCK | KSPROBE_SYSTEMADDRESS, 0);
    if (!NT_SUCCESS(Status))
    {
        ok(Irp->MdlAddress == NULL, "The refused request has an mdl\n");
        return Status;
    }

    for (Mdl = Irp->MdlAddress; Mdl; Mdl = Mdl->Next)
    {
        ok(Mdl->MdlFlags & MDL_PAGES_LOCKED, "Mdl %lu is not locked\n", Mdls);
        Mdls++;
    }

    Header = Irp->AssociatedIrp.SystemBuffer;
    Status = KsAllocateExtraData(Irp, 16, &Extra);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        ok_eq_ulong(((PKSSTREAM_HEADER)Extra)->FrameExtent, Header->FrameExtent);
        if (IoStack->Parameters.DeviceIoControl.OutputBufferLength >= 2 * sizeof(*Header))
            ok_eq_ulong(((PKSSTREAM_HEADER)((PUCHAR)Extra + sizeof(*Header) + 16))->FrameExtent, Header[1].FrameExtent);
        ExFreePool(Extra);
    }
    Status = KsAllocateExtraData(Irp, MAXULONG - 8, &Extra);
    ok_eq_hex(Status, STATUS_INTEGER_OVERFLOW);

    Header->DataUsed = Mdls;
    Irp->IoStatus.Information = sizeof(*Header);
    return STATUS_SUCCESS;
}

static
BOOLEAN
IsClass(
    _In_ PUNICODE_STRING Name,
    _In_ PCWSTR Class,
    _In_ USHORT Length)
{
    return Name->Length > Length && RtlCompareMemory(Name->Buffer, Class, Length) == Length;
}

static
NTSTATUS
RequestDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStack)
{
    PREQUEST_EXTENSION Extension = DeviceObject->DeviceExtension;
    NTSTATUS Status = STATUS_SUCCESS;

    /* an allocator or a clock of ks */
    if (IoStack->MajorFunction != IRP_MJ_CREATE && IoStack->FileObject->FsContext2)
        return KsDispatchIrp(DeviceObject, Irp);

    Irp->IoStatus.Information = 0;
    if (IoStack->MajorFunction == IRP_MJ_QUERY_SECURITY)
    {
        KSCREATE_ITEM_IRP_STORAGE(Irp) = &Extension->CreateItem;
        return KsDispatchQuerySecurity(DeviceObject, Irp);
    }

    if (IoStack->MajorFunction == IRP_MJ_CREATE)
    {
        if (IsClass(&IoStack->FileObject->FileName, AllocatorClass, sizeof(AllocatorClass) - sizeof(UNICODE_NULL)))
            Status = KsCreateDefaultAllocator(Irp);
        else if (IsClass(&IoStack->FileObject->FileName, ClockClass, sizeof(ClockClass) - sizeof(UNICODE_NULL)))
            Status = KsCreateDefaultClock(Irp, Extension->Clock);
    }
    else if (IoStack->MajorFunction == IRP_MJ_CLOSE)
    {
        KsFreeEventList(IoStack->FileObject, &Extension->Events, KSEVENTS_SPINLOCK, &Extension->EventLock);
    }
    else
    {
        switch (IoStack->Parameters.DeviceIoControl.IoControlCode)
        {
            case IOCTL_KS_PROPERTY:
                /* a driver that takes everything, but does not give anything back (TestMasterClock) */
                if (Irp->RequestorMode == KernelMode &&
                    IoStack->Parameters.DeviceIoControl.InputBufferLength >= sizeof(KSPROPERTY) &&
                    IsEqualGUIDAligned(&((PKSPROPERTY)IoStack->Parameters.DeviceIoControl.Type3InputBuffer)->Set, &ClockSet))
                {
                    break;
                }
                Status = KsPropertyHandler(Irp, RTL_NUMBER_OF(PropertySets), PropertySets);
                break;
            case IOCTL_KS_METHOD:
                Status = KsMethodHandler(Irp, RTL_NUMBER_OF(MethodSets), MethodSets);
                break;
            case IOCTL_KS_ENABLE_EVENT:
                Status = KsEnableEvent(Irp, RTL_NUMBER_OF(EventSets), EventSets, &Extension->Events,
                                       KSEVENTS_SPINLOCK, &Extension->EventLock);
                break;
            case IOCTL_KS_DISABLE_EVENT:
                Status = KsDisableEvent(Irp, &Extension->Events, KSEVENTS_SPINLOCK, &Extension->EventLock);
                break;
            case IOCTL_KS_READ_STREAM:
                Status = StreamRequest(Irp, KSSTREAM_READ);
                break;
            case IOCTL_KS_WRITE_STREAM:
                Status = StreamRequest(Irp, KSSTREAM_WRITE | KSPROBE_ALLOWFORMATCHANGE);
                break;
            case IOCTL_KSTEST_SET_CLOCK:
            {
                KSTEST_CLOCK *Clock = Irp->AssociatedIrp.SystemBuffer;

                if (IoStack->Parameters.DeviceIoControl.InputBufferLength != sizeof(*Clock))
                {
                    Status = STATUS_INVALID_BUFFER_SIZE;
                    break;
                }
                if (Clock->Time != -1)
                {
                    KsSetDefaultClockTime(Extension->Clock, Clock->Time);
                    if (KsGetDefaultClockState(Extension->Clock) != KSSTATE_RUN)
                        ok(KsGetDefaultClockTime(Extension->Clock) == Clock->Time, "Wrong time\n");
                }
                KsSetDefaultClockState(Extension->Clock, Clock->State);
                ok_eq_int(KsGetDefaultClockState(Extension->Clock), Clock->State);
                Status = STATUS_SUCCESS;
                break;
            }
            case IOCTL_KSTEST_GENERATE:
            {
                KSTEST_GENERATE *Generate = Irp->AssociatedIrp.SystemBuffer;

                if (IoStack->Parameters.DeviceIoControl.InputBufferLength != sizeof(*Generate))
                {
                    Status = STATUS_INVALID_BUFFER_SIZE;
                    break;
                }
                KsGenerateEventList(Generate->TestSetOnly ? (GUID *)&TestSet : NULL, Generate->Id, &Extension->Events,
                                    KSEVENTS_SPINLOCK, &Extension->EventLock);
                Status = STATUS_SUCCESS;
                break;
            }
            default:
                Status = STATUS_INVALID_DEVICE_REQUEST;
        }
    }

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

NTSTATUS
TestRequestDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(KSTEST_REQUEST_DEVICE);
    PREQUEST_EXTENSION Extension;
    NTSTATUS Status;

    if (!RequestDevice)
    {
        Status = IoCreateDevice(DeviceObject->DriverObject, sizeof(*Extension), &Name, FILE_DEVICE_KS, 0, FALSE, &RequestDevice);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
        {
            RequestDevice = NULL;
            return Status;
        }

        Extension = RequestDevice->DeviceExtension;
        InitializeListHead(&Extension->Events);
        KeInitializeSpinLock(&Extension->EventLock);
        Status = KsAllocateDeviceHeader(&Extension->Header, 0, NULL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        Status = KsAllocateDefaultClock(&Extension->Clock);
        ok_eq_hex(Status, STATUS_SUCCESS);

        /* a descriptor without a dacl */
        RtlCreateSecurityDescriptor(&Extension->SecurityDescriptor, SECURITY_DESCRIPTOR_REVISION);
        RtlSetDaclSecurityDescriptor(&Extension->SecurityDescriptor, TRUE, NULL, FALSE);
        Extension->CreateItem.SecurityDescriptor = &Extension->SecurityDescriptor;

        KmtRegisterIrpHandler(IRP_MJ_QUERY_SECURITY, RequestDevice, RequestDispatch);
        KmtRegisterIrpHandler(IRP_MJ_CREATE, RequestDevice, RequestDispatch);
        KmtRegisterIrpHandler(IRP_MJ_CLOSE, RequestDevice, RequestDispatch);
        KmtRegisterIrpHandler(IRP_MJ_DEVICE_CONTROL, RequestDevice, RequestDispatch);
        RequestDevice->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    else
    {
        KmtUnregisterIrpHandler(IRP_MJ_QUERY_SECURITY, RequestDevice, RequestDispatch);
        KmtUnregisterIrpHandler(IRP_MJ_CREATE, RequestDevice, RequestDispatch);
        KmtUnregisterIrpHandler(IRP_MJ_CLOSE, RequestDevice, RequestDispatch);
        KmtUnregisterIrpHandler(IRP_MJ_DEVICE_CONTROL, RequestDevice, RequestDispatch);
        Extension = RequestDevice->DeviceExtension;
        ok(IsListEmpty(&Extension->Events), "Events are left\n");
        KsFreeDefaultClock(Extension->Clock);
        KsFreeDeviceHeader(Extension->Header);
        IoDeleteDevice(RequestDevice);
        RequestDevice = NULL;
    }
    return STATUS_SUCCESS;
}
