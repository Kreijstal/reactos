/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test the pins of an AVStream device
 * COPYRIGHT:   Copyright 2026 The ReactOS Project
 */

#include <kmt_test.h>
#include <windef.h>
#include <ks.h>
#include "KsTest.h"

#define PDO_NAME KSTEST_PDO
#define FILTER_NAME KSTEST_FILTER

typedef NTSTATUS (NTAPI *PFN_IO_CREATE_DRIVER)(PUNICODE_STRING, PDRIVER_INITIALIZE);
typedef VOID (NTAPI *PFN_IO_DELETE_DRIVER)(PDRIVER_OBJECT);

KMT_MESSAGE_HANDLER TestPinClose;
KMT_MESSAGE_HANDLER TestPinRemoval;
KMT_MESSAGE_HANDLER TestPinCreate;
KMT_MESSAGE_HANDLER TestFilterDevice;
KMT_MESSAGE_HANDLER TestPinObjects;
KMT_MESSAGE_HANDLER TestPropertySize;
KMT_MESSAGE_HANDLER TestStreamPointers;
KMT_MESSAGE_HANDLER TestRequestDevice;

static const GUID FilterGuid =
    { 0x5e0c5a3d, 0x1c62, 0x4b0f, { 0x9e, 0x57, 0x8a, 0x3f, 0x7d, 0x2b, 0x6c, 0x11 } };
static const GUID StandardInterface = { STATIC_KSINTERFACESETID_Standard };
static const GUID StandardMedium = { STATIC_KSMEDIUMSETID_Standard };
static const GUID TypeWildcard = { STATIC_KSDATAFORMAT_TYPE_WILDCARD };
static const GUID ConnectionSet = { STATIC_KSPROPSETID_Connection };
static const GUID ClockSet = { STATIC_KSPROPSETID_Clock };

static PDRIVER_OBJECT AvDriver;
static PDEVICE_OBJECT Pdo;
static KEVENT Processed;
static LONG RemovalCalls;
static LONG ItemsFreed;
static LONG FiltersClosed;
static PKSPIN StreamPin;
static LONG ClonesCanceled;

static
NTSTATUS
NTAPI
PinCreateNoMatch(
    _In_ PKSPIN Pin,
    _In_ PIRP Irp)
{
    return STATUS_NO_MATCH;
}

static
VOID
NTAPI
FreeBagItem(
    _In_ PVOID Item)
{
    InterlockedIncrement(&ItemsFreed);
    ExFreePoolWithTag(Item, 'tseT');
}

static
NTSTATUS
NTAPI
PinCreateBagItem(
    _In_ PKSPIN Pin,
    _In_ PIRP Irp)
{
    PVOID Item = ExAllocatePoolWithTag(NonPagedPool, 16, 'tseT');
    NTSTATUS Status;

    if (!Item)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = KsAddItemToObjectBag(Pin->Bag, Item, FreeBagItem);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Item, 'tseT');
        return Status;
    }

    /* A driver that wants to change its descriptor gets a copy in the bag */
    return _KsEdit(Pin->Bag, (PVOID *)&Pin->Descriptor, sizeof(KSPIN_DESCRIPTOR_EX),
                   sizeof(KSPIN_DESCRIPTOR_EX), 'tseT');
}

static
NTSTATUS
NTAPI
FilterClose(
    _In_ PKSFILTER Filter,
    _In_ PIRP Irp)
{
    InterlockedIncrement(&FiltersClosed);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
PinProcess(
    _In_ PKSPIN Pin)
{
    /* Keep the first buffer, as a driver does that waits for its hardware */
    KsPinGetLeadingEdgeStreamPointer(Pin, KSSTREAM_POINTER_STATE_LOCKED);
    KeSetEvent(&Processed, IO_NO_INCREMENT, FALSE);
    return STATUS_PENDING;
}

/* TestStreamPointers takes the buffers itself */
static
NTSTATUS
NTAPI
StreamPinProcess(
    _In_ PKSPIN Pin)
{
    StreamPin = Pin;
    KeSetEvent(&Processed, IO_NO_INCREMENT, FALSE);
    return STATUS_PENDING;
}

static
NTSTATUS
NTAPI
DeviceStart(
    _In_ PKSDEVICE Device,
    _In_ PIRP Irp,
    _In_opt_ PCM_RESOURCE_LIST TranslatedResourceList,
    _In_opt_ PCM_RESOURCE_LIST UntranslatedResourceList)
{
    return STATUS_SUCCESS;
}

static
VOID
NTAPI
DeviceSurpriseRemoval(
    _In_ PKSDEVICE Device,
    _In_ PIRP Irp)
{
    InterlockedIncrement(&RemovalCalls);
}

/* Every routine of a pin is optional, and so is the whole table */
static const KSPIN_DISPATCH PinDispatch =
{
    NULL,       /* Create */
    NULL,       /* Close */
    PinProcess
};

static const KSPIN_DISPATCH FailingPinDispatch =
{
    PinCreateNoMatch,
    NULL,       /* Close */
    PinProcess
};

static const KSPIN_DISPATCH BagPinDispatch =
{
    PinCreateBagItem,
    NULL,       /* Close */
    PinProcess
};

static const KSPIN_DISPATCH StreamPinDispatch =
{
    NULL,       /* Create */
    NULL,       /* Close */
    StreamPinProcess
};

static const KSFILTER_DISPATCH FilterDispatch =
{
    NULL,       /* Create */
    FilterClose
};

static const KSPIN_DESCRIPTOR_EX Pins[] =
{
    {
        &PinDispatch, NULL,
        { 0, NULL, 0, NULL, 0, NULL, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_BOTH, NULL, NULL },
        0, 1, 0, NULL, NULL
    },
    {
        NULL, NULL,
        { 0, NULL, 0, NULL, 0, NULL, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_BOTH, NULL, NULL },
        0, 1, 0, NULL, NULL
    },
    {
        &FailingPinDispatch, NULL,
        { 0, NULL, 0, NULL, 0, NULL, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_BOTH, NULL, NULL },
        0, 1, 0, NULL, NULL
    },
    {
        &BagPinDispatch, NULL,
        { 0, NULL, 0, NULL, 0, NULL, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_BOTH, NULL, NULL },
        0, 1, 0, NULL, NULL
    },
    {
        &StreamPinDispatch, NULL,
        { 0, NULL, 0, NULL, 0, NULL, KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_BOTH, NULL, NULL },
        0, 1, 0, NULL, NULL
    },
    {
        &StreamPinDispatch, NULL,
        { 0, NULL, 0, NULL, 0, NULL, KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_BOTH, NULL, NULL },
        KSPIN_FLAG_IMPLEMENT_CLOCK, 1, 0, NULL, NULL
    }
};

static const KSFILTER_DESCRIPTOR FilterDescriptor =
{
    &FilterDispatch, NULL, KSFILTER_DESCRIPTOR_VERSION, 0, &FilterGuid,
    RTL_NUMBER_OF(Pins), sizeof(KSPIN_DESCRIPTOR_EX), Pins,
    0, NULL, 0, sizeof(KSNODE_DESCRIPTOR), NULL, 0, NULL, NULL
};

static const KSFILTER_DESCRIPTOR * const FilterDescriptors[] = { &FilterDescriptor };

static const KSDEVICE_DISPATCH DeviceDispatch =
{
    NULL, DeviceStart, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, DeviceSurpriseRemoval
};

static const KSDEVICE_DESCRIPTOR DeviceDescriptor =
{
    &DeviceDispatch, RTL_NUMBER_OF(FilterDescriptors), FilterDescriptors
};

static
NTSTATUS
NTAPI
AvDriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    AvDriver = DriverObject;
    return KsInitializeDriver(DriverObject, RegistryPath, &DeviceDescriptor);
}

/* The bus driver at the bottom of the stack */
static
NTSTATUS
PdoPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IoStackLocation)
{
    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static
NTSTATUS
SendPnp(
    _In_ UCHAR MinorFunction)
{
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    PDEVICE_OBJECT Target;
    PIRP Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Target = IoGetAttachedDeviceReference(Pdo);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, Target, NULL, 0, NULL, &Event, &IoStatus);
    if (!Irp)
    {
        ObDereferenceObject(Target);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    IoGetNextIrpStackLocation(Irp)->MinorFunction = MinorFunction;
    Status = IoCallDriver(Target, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    ObDereferenceObject(Target);
    return Status;
}

static
NTSTATUS
OpenFilter(
    _Out_ PHANDLE Handle)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(FILTER_NAME);
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;

    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    return ZwCreateFile(Handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &ObjectAttributes, &IoStatus,
                        NULL, 0, 0, FILE_OPEN, 0, NULL, 0);
}

/* Does what KsCreatePin does, but with any format size */
static
NTSTATUS
OpenPinEx(
    _In_ HANDLE Filter,
    _In_ ULONG PinId,
    _In_ ULONG FormatSize,
    _Out_ PHANDLE Handle)
{
    static const WCHAR Class[] = KSSTRING_Pin L"\\";
    WCHAR Buffer[(sizeof(Class) + sizeof(KSPIN_CONNECT) + sizeof(KSDATAFORMAT)) / sizeof(WCHAR)];
    KSPIN_CONNECT Connect;
    KSDATAFORMAT Format;
    PUCHAR Data;
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;

    RtlZeroMemory(&Connect, sizeof(Connect));
    Connect.Interface.Set = StandardInterface;
    Connect.Medium.Set = StandardMedium;
    Connect.PinId = PinId;
    Connect.Priority.PriorityClass = KSPRIORITY_NORMAL;
    Connect.Priority.PrioritySubClass = 1;

    RtlZeroMemory(&Format, sizeof(Format));
    Format.FormatSize = FormatSize;
    Format.MajorFormat = TypeWildcard;
    Format.SubFormat = TypeWildcard;
    Format.Specifier = TypeWildcard;

    /* The request follows the class name as binary data */
    RtlZeroMemory(Buffer, sizeof(Buffer));
    RtlCopyMemory(Buffer, Class, sizeof(Class));
    Data = (PUCHAR)Buffer + sizeof(Class) - sizeof(UNICODE_NULL);
    RtlCopyMemory(Data, &Connect, sizeof(Connect));
    RtlCopyMemory(Data + sizeof(Connect), &Format, sizeof(Format));

    Name.Buffer = Buffer;
    Name.MaximumLength = sizeof(Buffer);
    Name.Length = sizeof(Buffer) - sizeof(UNICODE_NULL);
    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, Filter, NULL);
    return IoCreateFile(Handle, GENERIC_READ, &ObjectAttributes, &IoStatus, NULL, 0, 0, FILE_OPEN, 0, NULL, 0,
                        CreateFileTypeNone, NULL, IO_NO_PARAMETER_CHECKING);
}

static
NTSTATUS
OpenPin(
    _In_ HANDLE Filter,
    _In_ ULONG PinId,
    _Out_ PHANDLE Handle)
{
    struct
    {
        KSPIN_CONNECT Connect;
        KSDATAFORMAT Format;
    } Request;

    RtlZeroMemory(&Request, sizeof(Request));
    Request.Connect.Interface.Set = StandardInterface;
    Request.Connect.Medium.Set = StandardMedium;
    Request.Connect.PinId = PinId;
    Request.Connect.Priority.PriorityClass = KSPRIORITY_NORMAL;
    Request.Connect.Priority.PrioritySubClass = 1;
    Request.Format.FormatSize = sizeof(Request.Format);
    Request.Format.MajorFormat = TypeWildcard;
    Request.Format.SubFormat = TypeWildcard;
    Request.Format.Specifier = TypeWildcard;
    return KsCreatePin(Filter, &Request.Connect, GENERIC_READ, Handle);
}

static
BOOLEAN
CreateTestDevice(
    _In_ PDRIVER_OBJECT DriverObject)
{
    PFN_IO_CREATE_DRIVER pIoCreateDriver;
    UNICODE_STRING DriverName = RTL_CONSTANT_STRING(L"\\Driver\\KmtestKsAv");
    UNICODE_STRING PdoName = RTL_CONSTANT_STRING(PDO_NAME);
    NTSTATUS Status;

    pIoCreateDriver = (PFN_IO_CREATE_DRIVER)KmtGetSystemRoutineAddress(L"IoCreateDriver");
    if (skip(pIoCreateDriver != NULL, "IoCreateDriver is not exported\n"))
        return FALSE;

    KeInitializeEvent(&Processed, SynchronizationEvent, FALSE);
    RemovalCalls = ItemsFreed = FiltersClosed = 0;

    Status = pIoCreateDriver(&DriverName, AvDriverEntry);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return FALSE;

    Status = IoCreateDevice(DriverObject, 0, &PdoName, FILE_DEVICE_UNKNOWN, 0, FALSE, &Pdo);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return FALSE;
    KmtRegisterIrpHandler(IRP_MJ_PNP, Pdo, PdoPnp);
    Pdo->Flags &= ~DO_DEVICE_INITIALIZING;

    Status = AvDriver->DriverExtension->AddDevice(AvDriver, Pdo);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return FALSE;

    Status = SendPnp(IRP_MN_START_DEVICE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return NT_SUCCESS(Status);
}

static
VOID
DeleteTestDevice(VOID)
{
    PFN_IO_DELETE_DRIVER pIoDeleteDriver;
    NTSTATUS Status;

    if (Pdo)
    {
        if (Pdo->AttachedDevice)
        {
            Status = SendPnp(IRP_MN_REMOVE_DEVICE);
            ok_eq_hex(Status, STATUS_SUCCESS);
        }
        KmtUnregisterIrpHandler(IRP_MJ_PNP, Pdo, PdoPnp);
        IoDeleteDevice(Pdo);
        Pdo = NULL;
    }

    pIoDeleteDriver = (PFN_IO_DELETE_DRIVER)KmtGetSystemRoutineAddress(L"IoDeleteDriver");
    if (AvDriver && pIoDeleteDriver)
        pIoDeleteDriver(AvDriver);
    AvDriver = NULL;
}

NTSTATUS
TestPinClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    HANDLE Filter, Pin;
    ULONG i;
    NTSTATUS Status;

    if (CreateTestDevice(DeviceObject->DriverObject))
    {
        Status = OpenFilter(&Filter);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            /* A closed pin gives its only instance back */
            for (i = 0; i < 3; i++)
            {
                Status = OpenPin(Filter, ControlCode == IOCTL_TEST_PIN_CLOSE ? 0 : 1, &Pin);
                ok(Status == STATUS_SUCCESS, "Round %lu: status 0x%lx\n", i, Status);
                if (NT_SUCCESS(Status))
                {
                    Status = ZwClose(Pin);
                    ok_eq_hex(Status, STATUS_SUCCESS);
                }
            }
            ZwClose(Filter);
        }
    }
    DeleteTestDevice();
    return STATUS_SUCCESS;
}

NTSTATUS
TestPinCreate(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    HANDLE Filter, Pin;
    ULONG i;
    NTSTATUS Status;

    if (CreateTestDevice(DeviceObject->DriverObject))
    {
        Status = OpenFilter(&Filter);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            /* A pin that its driver refuses leaves nothing behind */
            for (i = 0; i < 3; i++)
            {
                Status = OpenPin(Filter, 2, &Pin);
                ok(Status == STATUS_NO_MATCH, "Round %lu: status 0x%lx\n", i, Status);
                if (NT_SUCCESS(Status))
                    ZwClose(Pin);
            }

            /* The format has to fit into the request */
            Status = OpenPinEx(Filter, 0, 0, &Pin);
            ok_eq_hex(Status, STATUS_INVALID_BUFFER_SIZE);
            if (NT_SUCCESS(Status))
                ZwClose(Pin);

            Status = OpenPinEx(Filter, 0, 0x100000, &Pin);
            ok_eq_hex(Status, STATUS_INVALID_BUFFER_SIZE);
            if (NT_SUCCESS(Status))
                ZwClose(Pin);

            /* The pin does not exist */
            Status = OpenPin(Filter, RTL_NUMBER_OF(Pins), &Pin);
            ok_eq_hex(Status, STATUS_INVALID_PARAMETER);

            Status = OpenPin(Filter, 0, &Pin);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
                ZwClose(Pin);

            ZwClose(Filter);
        }
    }
    DeleteTestDevice();
    return STATUS_SUCCESS;
}

NTSTATUS
TestPinObjects(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    HANDLE Filter, Pin;
    NTSTATUS Status;

    if (CreateTestDevice(DeviceObject->DriverObject))
    {
        Status = OpenFilter(&Filter);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            /* What the driver put into the bag of the pin goes with the pin */
            Status = OpenPin(Filter, 3, &Pin);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
            {
                ok_eq_long(ItemsFreed, 0);
                ZwClose(Pin);
                ok_eq_long(ItemsFreed, 1);
            }

            /* The filter stays as long as it has a pin */
            Status = OpenPin(Filter, 3, &Pin);
            ok_eq_hex(Status, STATUS_SUCCESS);
            ZwClose(Filter);
            if (NT_SUCCESS(Status))
            {
                ok_eq_long(FiltersClosed, 0);
                ZwClose(Pin);
                ok_eq_long(ItemsFreed, 2);
            }
            ok_eq_long(FiltersClosed, 1);
        }
    }
    DeleteTestDevice();
    return STATUS_SUCCESS;
}

static
NTSTATUS
GetPropertySets(
    _In_ HANDLE Filter,
    _Out_writes_bytes_opt_(Length) PVOID Output,
    _In_ ULONG Length,
    _Out_ PULONG_PTR Information)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    KSPROPERTY Property;
    HANDLE Event;
    NTSTATUS Status;

    *Information = 0;
    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateEvent(&Event, EVENT_ALL_ACCESS, &ObjectAttributes, NotificationEvent, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlZeroMemory(&Property, sizeof(Property));
    Property.Flags = KSPROPERTY_TYPE_SETSUPPORT;
    RtlFillMemory(&IoStatus, sizeof(IoStatus), 0x55);
    Status = ZwDeviceIoControlFile(Filter, Event, NULL, NULL, &IoStatus, IOCTL_KS_PROPERTY,
                                   &Property, sizeof(Property), Output, Length);
    if (Status == STATUS_PENDING)
    {
        ZwWaitForSingleObject(Event, FALSE, NULL);
        Status = IoStatus.Status;
    }
    if (!NT_ERROR(Status))
        *Information = IoStatus.Information;
    ZwClose(Event);
    return Status;
}

NTSTATUS
TestPropertySize(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    HANDLE Filter;
    GUID Sets[16];
    ULONG_PTR Size, Information;
    ULONG i;
    NTSTATUS Status;

    if (CreateTestDevice(DeviceObject->DriverObject))
    {
        Status = OpenFilter(&Filter);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            /* Without a buffer the size is reported */
            Status = GetPropertySets(Filter, NULL, 0, &Size);
            ok(!NT_ERROR(Status), "Status 0x%lx\n", Status);
            ok(Size > sizeof(GUID) && Size <= sizeof(Sets) - sizeof(GUID), "Size %Iu\n", Size);

            /* A buffer that is too small stays as it is, and so does what is behind it */
            RtlFillMemory(Sets, sizeof(Sets), 0xCC);
            Status = GetPropertySets(Filter, Sets, sizeof(GUID), &Information);
            ok_eq_hex(Status, STATUS_BUFFER_TOO_SMALL);
            for (i = sizeof(GUID); i < sizeof(Sets); i++)
            {
                if (((PUCHAR)Sets)[i] != 0xCC)
                    break;
            }
            ok_eq_ulong(i, (ULONG)sizeof(Sets));

            Status = GetPropertySets(Filter, Sets, sizeof(Sets), &Information);
            ok_eq_hex(Status, STATUS_SUCCESS);
            ok(Information == Size, "%Iu bytes instead of %Iu\n", Information, Size);
            ZwClose(Filter);
        }
    }
    DeleteTestDevice();
    return STATUS_SUCCESS;
}

/* For the requests that the program sends itself */
NTSTATUS
TestFilterDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    if (Pdo)
        DeleteTestDevice();
    else if (!CreateTestDevice(DeviceObject->DriverObject))
        DeleteTestDevice();
    return STATUS_SUCCESS;
}

typedef struct _READ
{
    KSSTREAM_HEADER Header;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Event;
    NTSTATUS Status;
    UCHAR Data[256];
} READ, *PREAD;

static
VOID
StartTransfer(
    _In_ HANDLE Pin,
    _In_ ULONG IoControlCode,
    _In_ ULONG DataUsed,
    _Inout_ PREAD Read)
{
    OBJECT_ATTRIBUTES ObjectAttributes;

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Read->Status = ZwCreateEvent(&Read->Event, EVENT_ALL_ACCESS, &ObjectAttributes, NotificationEvent, FALSE);
    ok_eq_hex(Read->Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Read->Status))
    {
        Read->Event = NULL;
        return;
    }

    Read->Header.Size = sizeof(Read->Header);
    Read->Header.PresentationTime.Numerator = 1;
    Read->Header.PresentationTime.Denominator = 1;
    Read->Header.FrameExtent = sizeof(Read->Data);
    Read->Header.DataUsed = DataUsed;
    Read->Header.Data = Read->Data;
    Read->Status = ZwDeviceIoControlFile(Pin, Read->Event, NULL, NULL, &Read->IoStatus, IoControlCode,
                                         NULL, 0, &Read->Header, sizeof(Read->Header));
}

static
VOID
StartRead(
    _In_ HANDLE Pin,
    _Inout_ PREAD Read)
{
    StartTransfer(Pin, IOCTL_KS_READ_STREAM, 0, Read);
}

static
NTSTATUS
WaitRead(
    _In_ PREAD Read,
    _In_ LONG Milliseconds)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    if (Read->Status != STATUS_PENDING)
        return Read->Status;
    Timeout.QuadPart = Milliseconds * -10000LL;
    Status = ZwWaitForSingleObject(Read->Event, FALSE, &Timeout);
    return Status == STATUS_SUCCESS ? Read->IoStatus.Status : Status;
}

NTSTATUS
TestPinRemoval(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    HANDLE Filter = NULL, Pin = NULL, SecondPin;
    PREAD Reads;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    ULONG i;

    Reads = ExAllocatePoolWithTag(NonPagedPool, 4 * sizeof(*Reads), 'tseT');
    if (skip(Reads != NULL, "Out of memory\n"))
        return STATUS_SUCCESS;
    RtlZeroMemory(Reads, 4 * sizeof(*Reads));

    if (CreateTestDevice(DeviceObject->DriverObject))
    {
        Status = OpenFilter(&Filter);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            Status = OpenPin(Filter, 0, &Pin);
            ok_eq_hex(Status, STATUS_SUCCESS);
        }
    }

    if (Pin)
    {
        /* The driver takes the first buffer, the others stay queued */
        for (i = 0; i < 3; i++)
            StartRead(Pin, &Reads[i]);
        Timeout.QuadPart = -5 * 1000 * 10000LL;
        Status = KeWaitForSingleObject(&Processed, Executive, KernelMode, FALSE, &Timeout);
        ok_eq_hex(Status, STATUS_SUCCESS);
        for (i = 0; i < 3; i++)
        {
            Status = WaitRead(&Reads[i], 50);
            ok(Status == STATUS_TIMEOUT, "Read %lu: status 0x%lx\n", i, Status);
        }

        /* Nobody will fill them after the device is gone */
        Status = SendPnp(IRP_MN_SURPRISE_REMOVAL);
        ok_eq_hex(Status, STATUS_SUCCESS);
        ok_eq_long(RemovalCalls, 1);
        for (i = 0; i < 3; i++)
        {
            Status = WaitRead(&Reads[i], 2000);
            ok(Status == STATUS_DEVICE_REMOVED, "Read %lu: status 0x%lx\n", i, Status);
        }

        /* and later requests do not wait either */
        StartRead(Pin, &Reads[3]);
        Status = WaitRead(&Reads[3], 2000);
        ok_eq_hex(Status, STATUS_DEVICE_REMOVED);

        /* and nothing can be opened */
        Status = OpenPin(Filter, 1, &SecondPin);
        ok(!NT_SUCCESS(Status), "Status 0x%lx\n", Status);
        if (NT_SUCCESS(Status))
            ZwClose(SecondPin);

        /* Do not leave requests behind that use our buffers */
        for (i = 0; i < 4; i++)
        {
            if (Reads[i].Status == STATUS_PENDING && WaitRead(&Reads[i], 0) == STATUS_TIMEOUT)
            {
                trace("Read %lu is stuck\n", i);
                Reads = NULL;
                break;
            }
        }
        for (i = 0; Reads && i < 4; i++)
        {
            if (Reads[i].Event)
                ZwClose(Reads[i].Event);
        }
        ZwClose(Pin);
    }
    if (Filter)
        ZwClose(Filter);

    if (Reads)
    {
        DeleteTestDevice();
        ExFreePoolWithTag(Reads, 'tseT');
    }
    return STATUS_SUCCESS;
}

static
VOID
NTAPI
CancelClone(
    _In_ PKSSTREAM_POINTER StreamPointer)
{
    InterlockedIncrement(&ClonesCanceled);
    KsStreamPointerDelete(StreamPointer);
}

static
VOID
NTAPI
CloneTimeout(
    _In_ PKSSTREAM_POINTER StreamPointer)
{
    PKEVENT Event = *(PKEVENT *)StreamPointer->Context;

    KsStreamPointerDelete(StreamPointer);
    KeSetEvent(Event, IO_NO_INCREMENT, FALSE);
}

#define ok_pending(Read) ok_eq_hex(WaitRead(Read, 50), STATUS_TIMEOUT)
#define ok_done(Read, Expected) ok_eq_hex(WaitRead(Read, 2000), Expected)

static
VOID
TestReadPointers(
    _In_ HANDLE Pin,
    _Inout_updates_(8) PREAD Reads)
{
    PKSSTREAM_POINTER Leading, Clone, Second;
    LARGE_INTEGER Timeout;
    BOOLEAN First, Last;
    KEVENT Event;
    PIRP Irp;
    ULONG i;
    NTSTATUS Status;

    for (i = 0; i < 4; i++)
        StartRead(Pin, &Reads[i]);
    Timeout.QuadPart = -5 * 1000 * 10000LL;
    Status = KeWaitForSingleObject(&Processed, Executive, KernelMode, FALSE, &Timeout);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(Status == STATUS_SUCCESS, "The pin does not process\n"))
        return;

    Leading = KsPinGetLeadingEdgeStreamPointer(StreamPin, KSSTREAM_POINTER_STATE_LOCKED);
    ok(Leading != NULL, "No leading edge\n");
    if (!Leading)
        return;
    ok_eq_pointer(Leading->StreamHeader, &Reads[0].Header);
    ok_eq_ulong(Leading->OffsetOut.Remaining, 256UL);

    /* A clone is another pointer to the same place */
    ok_eq_pointer(KsPinGetFirstCloneStreamPointer(StreamPin), NULL);
    Status = KsStreamPointerClone(Leading, NULL, 16, &Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    ok(Clone->Context != NULL, "No context\n");
    ok_eq_pointer(Clone->Pin, StreamPin);
    ok_eq_pointer(Clone->StreamHeader, &Reads[0].Header);
    ok_eq_pointer(Clone->Offset, &Clone->OffsetOut);
    ok_eq_pointer(Clone->OffsetOut.Data, Reads[0].Data);
    ok_eq_ulong(Clone->OffsetOut.Remaining, 256UL);
    ok_eq_pointer(KsPinGetFirstCloneStreamPointer(StreamPin), Clone);

    /* Without a context there is none */
    Status = KsStreamPointerClone(Leading, NULL, 0, &Second);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        ok_eq_pointer(Second->Context, NULL);
        ok_eq_pointer(KsStreamPointerGetNextClone(Clone), Second);
        ok_eq_pointer(KsStreamPointerGetNextClone(Second), NULL);
        KsStreamPointerDelete(Second);
        ok_eq_pointer(KsStreamPointerGetNextClone(Clone), NULL);
    }

    /* At the end of the frame the leading edge goes on, the clone keeps it */
    Status = KsStreamPointerAdvanceOffsets(Leading, 0, 256, FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_pointer(Leading->StreamHeader, &Reads[1].Header);
    ok_eq_pointer(Clone->StreamHeader, &Reads[0].Header);
    ok_pending(&Reads[0]);
    KsStreamPointerDelete(Clone);
    ok_done(&Reads[0], STATUS_SUCCESS);
    ok_eq_ulong(Reads[0].Header.DataUsed, 256UL);
    ok_eq_ulongptr(Reads[0].IoStatus.Information, sizeof(KSSTREAM_HEADER));
    ok_eq_pointer(KsPinGetFirstCloneStreamPointer(StreamPin), NULL);

    ok_pending(&Reads[1]);
    Status = KsStreamPointerAdvance(Leading);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_done(&Reads[1], STATUS_SUCCESS);
    ok_eq_pointer(Leading->StreamHeader, &Reads[2].Header);

    /* A part of a frame */
    Status = KsStreamPointerAdvanceOffsets(Leading, 0, 100, FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_pointer(Leading->StreamHeader, &Reads[2].Header);
    ok_eq_pointer(Leading->OffsetOut.Data, Reads[2].Data + 100);
    ok_eq_ulong(Leading->OffsetOut.Remaining, 156UL);
    Status = KsStreamPointerClone(Leading, NULL, 0, &Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = KsStreamPointerAdvanceOffsets(Leading, 0, 0, TRUE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_pointer(Leading->StreamHeader, &Reads[3].Header);
    ok_eq_pointer(Clone->OffsetOut.Data, Reads[2].Data + 100);
    ok_eq_ulong(Clone->OffsetOut.Remaining, 156UL);
    ok_pending(&Reads[2]);

    /* A clone can go on as well, and the status is the one of its frame */
    Status = KsStreamPointerSetStatusCode(Clone, STATUS_DATA_ERROR);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = KsStreamPointerAdvance(Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_done(&Reads[2], STATUS_DATA_ERROR);
    ok_eq_pointer(Clone->StreamHeader, &Reads[3].Header);
    ok_eq_ulong(Clone->OffsetOut.Remaining, 256UL);

    /* This is the last frame */
    Status = KsStreamPointerAdvance(Leading);
    ok_eq_hex(Status, STATUS_DEVICE_NOT_READY);
    ok_pending(&Reads[3]);
    KsStreamPointerDelete(Clone);
    ok_done(&Reads[3], STATUS_SUCCESS);
    ok_eq_hex(KsStreamPointerLock(Leading), STATUS_DEVICE_NOT_READY);
    ok_eq_pointer(KsPinGetLeadingEdgeStreamPointer(StreamPin, KSSTREAM_POINTER_STATE_LOCKED), NULL);
    ok_eq_pointer(KsPinGetLeadingEdgeStreamPointer(StreamPin, KSSTREAM_POINTER_STATE_UNLOCKED), Leading);

    /* A frame can be canceled if no stream pointer is locked */
    StartRead(Pin, &Reads[4]);
    ok_eq_hex(KsStreamPointerLock(Leading), STATUS_SUCCESS);
    Status = KsStreamPointerClone(Leading, CancelClone, 0, &Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Irp = KsStreamPointerGetIrp(Clone, &First, &Last);
    ok(Irp != NULL, "No IRP\n");
    ok(First && Last, "First %u, last %u\n", First, Last);
    KsStreamPointerUnlock(Leading, FALSE);
    if (Irp)
        IoCancelIrp(Irp);
    ok_pending(&Reads[4]);
    ok_eq_long(ClonesCanceled, 0);
    KsStreamPointerUnlock(Clone, FALSE);
    ok_eq_long(ClonesCanceled, 1);
    ok_done(&Reads[4], STATUS_CANCELLED);
    ok_eq_pointer(KsPinGetFirstCloneStreamPointer(StreamPin), NULL);

    StartRead(Pin, &Reads[5]);
    ok_eq_hex(KsStreamPointerLock(Leading), STATUS_SUCCESS);
    Status = KsStreamPointerClone(Leading, CancelClone, 0, &Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Irp = KsStreamPointerGetIrp(Clone, NULL, NULL);
    KsStreamPointerUnlock(Leading, TRUE);
    KsStreamPointerUnlock(Clone, FALSE);
    ok_pending(&Reads[5]);
    if (Irp)
        IoCancelIrp(Irp);
    ok_eq_long(ClonesCanceled, 2);
    ok_done(&Reads[5], STATUS_CANCELLED);

    /* The timeout of a clone can delete it */
    StartRead(Pin, &Reads[6]);
    ok_eq_hex(KsStreamPointerLock(Leading), STATUS_SUCCESS);
    Status = KsStreamPointerClone(Leading, NULL, sizeof(PKEVENT), &Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    KsStreamPointerUnlock(Leading, TRUE);
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    *(PKEVENT *)Clone->Context = &Event;
    KsStreamPointerScheduleTimeout(Clone, CloneTimeout, 200 * 10000);
    ok_pending(&Reads[6]);
    KsStreamPointerCancelTimeout(Clone);
    Timeout.QuadPart = -400 * 10000LL;
    Status = KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, &Timeout);
    ok_eq_hex(Status, STATUS_TIMEOUT);
    if (Status == STATUS_TIMEOUT)
    {
        KsStreamPointerScheduleTimeout(Clone, CloneTimeout, 10 * 10000);
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
    }
    ok_done(&Reads[6], STATUS_SUCCESS);

    /* When the device goes, a locked clone still has its frame */
    StartRead(Pin, &Reads[7]);
    ok_eq_hex(KsStreamPointerLock(Leading), STATUS_SUCCESS);
    Status = KsStreamPointerClone(Leading, CancelClone, 0, &Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    Status = SendPnp(IRP_MN_SURPRISE_REMOVAL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_pointer(Clone->StreamHeader, &Reads[7].Header);
    ok_pending(&Reads[7]);
    KsStreamPointerUnlock(Clone, FALSE);
    KsStreamPointerDelete(Clone);
    ok_done(&Reads[7], STATUS_DEVICE_REMOVED);
}

static
VOID
TestWritePointers(
    _In_ HANDLE Pin,
    _Inout_updates_(3) PREAD Writes)
{
    PKSSTREAM_POINTER Leading, Clone;
    LARGE_INTEGER Timeout;
    ULONG i;
    NTSTATUS Status;

    for (i = 0; i < 3; i++)
        StartTransfer(Pin, IOCTL_KS_WRITE_STREAM, 100, &Writes[i]);
    Timeout.QuadPart = -5 * 1000 * 10000LL;
    Status = KeWaitForSingleObject(&Processed, Executive, KernelMode, FALSE, &Timeout);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(Status == STATUS_SUCCESS, "The pin does not process\n"))
        return;

    /* Only the used part of the buffer is there to play */
    Leading = KsPinGetLeadingEdgeStreamPointer(StreamPin, KSSTREAM_POINTER_STATE_LOCKED);
    ok(Leading != NULL, "No leading edge\n");
    if (!Leading)
        return;
    ok_eq_pointer(Leading->Offset, &Leading->OffsetIn);
    ok_eq_ulong(Leading->OffsetIn.Remaining, 100UL);
    Status = KsStreamPointerAdvanceOffsets(Leading, 40, 0, FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_ulong(Leading->OffsetIn.Remaining, 60UL);
    ok_eq_pointer(Leading->OffsetIn.Data, Writes[0].Data + 40);
    ok_pending(&Writes[0]);
    Status = KsStreamPointerAdvanceOffsets(Leading, 60, 0, FALSE);
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_done(&Writes[0], STATUS_SUCCESS);
    ok_eq_ulong(Writes[0].Header.DataUsed, 100UL);
    ok_eq_ulong(Writes[0].Header.FrameExtent, 256UL);
    ok_eq_pointer(Leading->StreamHeader, &Writes[1].Header);

    Status = KsStreamPointerClone(Leading, NULL, 0, &Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    KsStreamPointerAdvanceOffsetsAndUnlock(Leading, 100, 0, FALSE);
    ok_pending(&Writes[1]);
    KsStreamPointerDelete(Clone);
    ok_done(&Writes[1], STATUS_SUCCESS);

    Leading = KsPinGetLeadingEdgeStreamPointer(StreamPin, KSSTREAM_POINTER_STATE_LOCKED);
    ok(Leading != NULL, "No leading edge\n");
    if (!Leading)
        return;
    ok_eq_pointer(Leading->StreamHeader, &Writes[2].Header);
    KsStreamPointerUnlock(Leading, TRUE);
    ok_done(&Writes[2], STATUS_SUCCESS);
}

static
NTSTATUS
SendProperty(
    _In_ HANDLE Handle,
    _In_ const GUID *Set,
    _In_ ULONG Id,
    _In_ ULONG Flags,
    _Inout_ PVOID Data,
    _In_ ULONG Length)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    KSPROPERTY Property;
    HANDLE Event;
    NTSTATUS Status;

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateEvent(&Event, EVENT_ALL_ACCESS, &ObjectAttributes, NotificationEvent, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    Property.Set = *Set;
    Property.Id = Id;
    Property.Flags = Flags;
    Status = ZwDeviceIoControlFile(Handle, Event, NULL, NULL, &IoStatus, IOCTL_KS_PROPERTY,
                                   &Property, sizeof(Property), Data, Length);
    if (Status == STATUS_PENDING)
    {
        ZwWaitForSingleObject(Event, FALSE, NULL);
        Status = IoStatus.Status;
    }
    ZwClose(Event);
    return Status;
}

static
NTSTATUS
SetPinState(
    _In_ HANDLE Pin,
    _In_ KSSTATE State)
{
    return SendProperty(Pin, &ConnectionSet, KSPROPERTY_CONNECTION_STATE, KSPROPERTY_TYPE_SET, &State, sizeof(State));
}

static
LONGLONG
GetClockTime(
    _In_ HANDLE Clock)
{
    LONGLONG Time = -1;
    NTSTATUS Status;

    Status = SendProperty(Clock, &ClockSet, KSPROPERTY_CLOCK_TIME, KSPROPERTY_TYPE_GET, &Time, sizeof(Time));
    ok_eq_hex(Status, STATUS_SUCCESS);
    return Time;
}

/* The clock of a pin runs while the pin does */
static
VOID
TestPinClock(
    _In_ HANDLE Pin)
{
    KSCLOCK_CREATE ClockCreate = { 0 };
    LARGE_INTEGER Delay;
    KSSTATE State = -1;
    LONGLONG Time;
    HANDLE Clock;
    NTSTATUS Status;

    Delay.QuadPart = -50 * 10000LL;
    Status = KsCreateClock(Pin, &ClockCreate, &Clock);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No clock\n"))
        return;

    ok(GetClockTime(Clock) == 0, "The clock does not start at 0\n");
    ok_eq_hex(SetPinState(Pin, KSSTATE_PAUSE), STATUS_SUCCESS);
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    ok(GetClockTime(Clock) == 0, "The clock runs before the pin\n");

    ok_eq_hex(SetPinState(Pin, KSSTATE_RUN), STATUS_SUCCESS);
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    Time = GetClockTime(Clock);
    ok(Time >= 30 * 10000 && Time < 50000 * 10000LL, "%ld us after 50 ms\n", (LONG)(Time / 10));
    Status = SendProperty(Clock, &ClockSet, KSPROPERTY_CLOCK_STATE, KSPROPERTY_TYPE_GET, &State, sizeof(State));
    ok_eq_hex(Status, STATUS_SUCCESS);
    ok_eq_int(State, KSSTATE_RUN);

    ok_eq_hex(SetPinState(Pin, KSSTATE_PAUSE), STATUS_SUCCESS);
    Time = GetClockTime(Clock);
    KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    ok(GetClockTime(Clock) == Time, "The clock runs while the pin pauses\n");

    /* The next stream begins at 0 again */
    ok_eq_hex(SetPinState(Pin, KSSTATE_STOP), STATUS_SUCCESS);
    ok_eq_hex(SetPinState(Pin, KSSTATE_PAUSE), STATUS_SUCCESS);
    ok(GetClockTime(Clock) == 0, "The clock goes on from the last stream\n");
    ok_eq_hex(SetPinState(Pin, KSSTATE_STOP), STATUS_SUCCESS);
    ZwClose(Clock);
}

/* A pin takes its time from another clock, if it is one */
static
VOID
TestMasterClock(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ HANDLE Pin)
{
    static const GUID StreamSet = { STATIC_KSPROPSETID_Stream };
    UNICODE_STRING Name = RTL_CONSTANT_STRING(KSTEST_REQUEST_DEVICE);
    KSCLOCK_CREATE ClockCreate = { 0 };
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Handle;
    NTSTATUS Status;

    Status = KsCreateClock(Pin, &ClockCreate, &Handle);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = SendProperty(Pin, &StreamSet, KSPROPERTY_STREAM_MASTERCLOCK, KSPROPERTY_TYPE_SET, &Handle, sizeof(Handle));
        ok_eq_hex(Status, STATUS_SUCCESS);
        ZwClose(Handle);
        Handle = NULL;
        Status = SendProperty(Pin, &StreamSet, KSPROPERTY_STREAM_MASTERCLOCK, KSPROPERTY_TYPE_SET, &Handle, sizeof(Handle));
        ok_eq_hex(Status, STATUS_SUCCESS);
    }

    /* This device has no functions of a clock, though it does not say so */
    Status = TestRequestDevice(DeviceObject, IOCTL_TEST_REQUEST_DEVICE, NULL, 0, NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;
    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = ZwOpenFile(&Handle, GENERIC_READ | SYNCHRONIZE, &ObjectAttributes, &IoStatus, FILE_SHARE_READ | FILE_SHARE_WRITE, 0);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        Status = SendProperty(Pin, &StreamSet, KSPROPERTY_STREAM_MASTERCLOCK, KSPROPERTY_TYPE_SET, &Handle, sizeof(Handle));
        ok_eq_hex(Status, STATUS_INVALID_PARAMETER);
        ZwClose(Handle);
        Handle = NULL;
        SendProperty(Pin, &StreamSet, KSPROPERTY_STREAM_MASTERCLOCK, KSPROPERTY_TYPE_SET, &Handle, sizeof(Handle));
    }
    TestRequestDevice(DeviceObject, IOCTL_TEST_REQUEST_DEVICE, NULL, 0, NULL);
}

static
BOOLEAN
NTAPI
GenerateCallback(
    _In_ PVOID Context,
    _In_ PKSEVENT_ENTRY EventEntry)
{
    return Context != EventEntry;
}

/* The events of a pin, which its driver signals */
static
VOID
TestGenerateEvents(VOID)
{
    static const KSEVENT_ITEM Items[] = { { 5, sizeof(KSEVENTDATA) }, { 6, sizeof(KSEVENTDATA) } };
    static const KSEVENT_SET Set = { &FilterGuid, RTL_NUMBER_OF(Items), Items };
    KSEVENT_ENTRY Entries[2];
    KEVENT Events[2];
    ULONG i, Pass;

    RtlZeroMemory(Entries, sizeof(Entries));
    for (i = 0; i < 2; i++)
    {
        KeInitializeEvent(&Events[i], SynchronizationEvent, FALSE);
        Entries[i].NotificationType = KSEVENTF_EVENT_OBJECT;
        Entries[i].Object = &Events[i];
        Entries[i].EventSet = &Set;
        Entries[i].EventItem = &Items[i];
        KsAddEvent(StreamPin, &Entries[i]);
    }

    for (Pass = 0; Pass < 5; Pass++)
    {
        static const ULONG Expected[] = { 1, 2, 0, 0, 1 };

        switch (Pass)
        {
            case 0: KsGenerateEvents(StreamPin, &FilterGuid, 5, 0, NULL, NULL, NULL); break;
            case 1: KsGenerateEvents(StreamPin, NULL, 6, 0, NULL, NULL, NULL); break;
            case 2: KsGenerateEvents(StreamPin, &ClockSet, 5, 0, NULL, NULL, NULL); break;
            case 3: KsGenerateEvents(StreamPin, NULL, 5, 0, NULL, GenerateCallback, &Entries[0]); break;
            case 4: KsGenerateEvents(StreamPin, NULL, 5, 0, NULL, GenerateCallback, &Entries[1]); break;
        }
        for (i = 0; i < 2; i++)
        {
            LONG State = KeResetEvent(&Events[i]);

            ok((State != 0) == ((Expected[Pass] & (1 << i)) != 0), "Pass %lu: event %lu is %ld\n", Pass, i, State);
        }
    }
    for (i = 0; i < 2; i++)
        RemoveEntryList(&Entries[i].ListEntry);
}

/* A pin that stops gives the requests of its client back */
static
VOID
TestStopPin(
    _In_ HANDLE Pin,
    _Inout_updates_(4) PREAD Writes)
{
    PKSSTREAM_POINTER Leading, Clone;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    KeClearEvent(&Processed);
    ok_eq_hex(SetPinState(Pin, KSSTATE_RUN), STATUS_SUCCESS);
    StartTransfer(Pin, IOCTL_KS_WRITE_STREAM, 100, &Writes[0]);
    StartTransfer(Pin, IOCTL_KS_WRITE_STREAM, 100, &Writes[1]);
    StartTransfer(Pin, IOCTL_KS_WRITE_STREAM, 100, &Writes[2]);
    Timeout.QuadPart = -5 * 1000 * 10000LL;
    Status = KeWaitForSingleObject(&Processed, Executive, KernelMode, FALSE, &Timeout);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(Status == STATUS_SUCCESS, "The pin does not process\n"))
        return;

    /* The driver uses the first frame, and has looked at the second one */
    Leading = KsPinGetLeadingEdgeStreamPointer(StreamPin, KSSTREAM_POINTER_STATE_LOCKED);
    ok(Leading != NULL, "No leading edge\n");
    if (!Leading)
        return;
    Status = KsStreamPointerClone(Leading, NULL, 0, &Clone);
    ok_eq_hex(Status, STATUS_SUCCESS);
    KsStreamPointerUnlock(Leading, TRUE);
    Leading = KsPinGetLeadingEdgeStreamPointer(StreamPin, KSSTREAM_POINTER_STATE_UNLOCKED);
    ok(Leading != NULL, "No leading edge\n");

    ok_eq_hex(SetPinState(Pin, KSSTATE_PAUSE), STATUS_SUCCESS);
    ok_pending(&Writes[1]);
    ok_eq_hex(SetPinState(Pin, KSSTATE_STOP), STATUS_SUCCESS);
    ok_done(&Writes[1], STATUS_CANCELLED);
    ok_done(&Writes[2], STATUS_CANCELLED);
    ok_pending(&Writes[0]);
    if (NT_SUCCESS(Status))
        KsStreamPointerDelete(Clone);
    ok_done(&Writes[0], STATUS_CANCELLED);

    /* The next stream starts with its own first frame */
    ok_eq_hex(SetPinState(Pin, KSSTATE_RUN), STATUS_SUCCESS);
    StartTransfer(Pin, IOCTL_KS_WRITE_STREAM, 100, &Writes[3]);
    Leading = KsPinGetLeadingEdgeStreamPointer(StreamPin, KSSTREAM_POINTER_STATE_LOCKED);
    ok(Leading != NULL, "No leading edge\n");
    if (!Leading)
        return;
    ok_eq_pointer(Leading->StreamHeader, &Writes[3].Header);
    KsStreamPointerUnlock(Leading, TRUE);
    ok_done(&Writes[3], STATUS_SUCCESS);
    ok_eq_hex(SetPinState(Pin, KSSTATE_STOP), STATUS_SUCCESS);
}

NTSTATUS
TestStreamPointers(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ ULONG ControlCode,
    _In_opt_ PVOID Buffer,
    _In_ SIZE_T InLength,
    _Inout_ PSIZE_T OutLength)
{
    HANDLE Filter, Pin;
    PREAD Requests;
    BOOLEAN Stuck = FALSE;
    ULONG i;
    NTSTATUS Status;

    Requests = ExAllocatePoolWithTag(NonPagedPool, 15 * sizeof(*Requests), 'tseT');
    if (skip(Requests != NULL, "Out of memory\n"))
        return STATUS_SUCCESS;
    RtlZeroMemory(Requests, 15 * sizeof(*Requests));
    ClonesCanceled = 0;

    if (CreateTestDevice(DeviceObject->DriverObject))
    {
        Status = OpenFilter(&Filter);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (NT_SUCCESS(Status))
        {
            Status = OpenPin(Filter, 5, &Pin);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
            {
                TestWritePointers(Pin, Requests);
                TestStopPin(Pin, Requests + 11);
                TestPinClock(Pin);
                TestMasterClock(DeviceObject, Pin);
                TestGenerateEvents();
                ZwClose(Pin);
            }
            KeClearEvent(&Processed);

            Status = OpenPin(Filter, 4, &Pin);
            ok_eq_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
            {
                TestReadPointers(Pin, Requests + 3);
                ZwClose(Pin);
            }
            ZwClose(Filter);
        }
    }

    /* Do not leave requests behind that use our buffers */
    for (i = 0; i < 15; i++)
    {
        if (!Requests[i].Event)
            continue;
        if (Requests[i].Status == STATUS_PENDING && WaitRead(&Requests[i], 0) == STATUS_TIMEOUT)
        {
            ok(FALSE, "Request %lu is stuck\n", i);
            Stuck = TRUE;
        }
        else
        {
            ZwClose(Requests[i].Event);
        }
    }
    if (!Stuck)
    {
        DeleteTestDevice();
        ExFreePoolWithTag(Requests, 'tseT');
    }
    return STATUS_SUCCESS;
}
