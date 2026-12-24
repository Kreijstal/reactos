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

static const GUID FilterGuid =
    { 0x5e0c5a3d, 0x1c62, 0x4b0f, { 0x9e, 0x57, 0x8a, 0x3f, 0x7d, 0x2b, 0x6c, 0x11 } };
static const GUID StandardInterface = { STATIC_KSINTERFACESETID_Standard };
static const GUID StandardMedium = { STATIC_KSMEDIUMSETID_Standard };
static const GUID TypeWildcard = { STATIC_KSDATAFORMAT_TYPE_WILDCARD };

static PDRIVER_OBJECT AvDriver;
static PDEVICE_OBJECT Pdo;
static KEVENT Processed;
static LONG RemovalCalls;
static LONG ItemsFreed;
static LONG FiltersClosed;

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
StartRead(
    _In_ HANDLE Pin,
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
    Read->Header.Data = Read->Data;
    Read->Status = ZwDeviceIoControlFile(Pin, Read->Event, NULL, NULL, &Read->IoStatus, IOCTL_KS_READ_STREAM,
                                         NULL, 0, &Read->Header, sizeof(Read->Header));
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
