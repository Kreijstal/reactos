/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Device starts and enumerations against a shutdown, test driver
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <ntddk.h>

#include "PoShutdownPnp.h"

#define TAG_SHUTDOWNPNP 'PStK'

/* SHUTDOWN_ACTION */
#define TEST_SHUTDOWN_REBOOT 1

typedef NTSTATUS (NTAPI *PFN_NT_SHUTDOWN_SYSTEM)(ULONG Action);

typedef enum _SHUTDOWNPNP_KIND
{
    BusFdo,
    ChildPdo,
    ChildFdo,
} SHUTDOWNPNP_KIND;

typedef struct _SHUTDOWNPNP_EXTENSION
{
    SHUTDOWNPNP_KIND Kind;
    /* FDOs: the device below, and the PDO */
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT Pdo;
    /* BusFdo: the PDO of the child */
    PDEVICE_OBJECT Child;
} SHUTDOWNPNP_EXTENSION, *PSHUTDOWNPNP_EXTENSION;

static volatile LONG ChildStarting;
static volatile LONG ShutdownSeen;
static KEVENT EnumeratedEvent;
static WCHAR ParametersPath[256];

static KSTART_ROUTINE RestartThread;

static
UCHAR
ReadCmos(
    _In_ ULONG Address)
{
    UCHAR Value = 0;

    HalGetBusDataByOffset(Cmos, 0, Address, &Value, 0, sizeof(Value));
    return Value;
}

static
VOID
WriteCmos(
    _In_ ULONG Address,
    _In_ UCHAR Value)
{
    HalSetBusDataByOffset(Cmos, 0, Address, &Value, 0, sizeof(Value));
}

static
VOID
NTAPI
RestartThread(
    _In_ PVOID Context)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"NtShutdownSystem");
    PFN_NT_SHUTDOWN_SYSTEM pNtShutdownSystem;

    UNREFERENCED_PARAMETER(Context);

    pNtShutdownSystem = (PFN_NT_SHUTDOWN_SYSTEM)MmGetSystemRoutineAddress(&Name);
    if (pNtShutdownSystem)
        pNtShutdownSystem(TEST_SHUTDOWN_REBOOT);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
VOID
Delay(
    _In_ LONG Milliseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = Milliseconds * -10000LL;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

static
VOID
StartChildSlowly(VOID)
{
    HANDLE Thread;

    /* The devices may outlive the test: restart once, when the test asks for it */
    if (ReadCmos(CMOS_PRESENT) != SSDT_PRESENT ||
        !NT_SUCCESS(RtlDeleteRegistryValue(RTL_REGISTRY_ABSOLUTE, ParametersPath, POSHUTDOWNPNP_VALUE_RESTART)))
    {
        return;
    }

    InterlockedExchange(&ChildStarting, 1);
    WriteCmos(CMOS_RESULT, 0);
    WriteCmos(CMOS_STATE, STATE_ARMED);
    if (NT_SUCCESS(PsCreateSystemThread(&Thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, RestartThread, NULL)))
    {
        ZwClose(Thread);
        Delay(3000);
    }
    InterlockedExchange(&ChildStarting, 0);
}

static
NTSTATUS
NTAPI
ShutdownPnpAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT Fdo;
    PSHUTDOWNPNP_EXTENSION Extension;
    NTSTATUS Status;

    Status = IoCreateDevice(DriverObject, sizeof(SHUTDOWNPNP_EXTENSION), NULL,
                            FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(Status))
        return Status;

    Extension = Fdo->DeviceExtension;
    RtlZeroMemory(Extension, sizeof(*Extension));
    Extension->Kind = (Pdo->DriverObject == DriverObject) ? ChildFdo : BusFdo;
    Extension->Pdo = Pdo;
    Extension->LowerDevice = IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (Extension->LowerDevice == NULL)
    {
        IoDeleteDevice(Fdo);
        return STATUS_NO_SUCH_DEVICE;
    }
    Fdo->Flags |= Extension->LowerDevice->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE);
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static
NTSTATUS
CompleteIrp(
    _In_ PIRP Irp,
    _In_ NTSTATUS Status)
{
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
ReportDevice(
    _In_ PIRP Irp,
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_RELATIONS Relations;

    Relations = ExAllocatePoolWithTag(PagedPool, sizeof(*Relations), TAG_SHUTDOWNPNP);
    if (!Relations)
        return STATUS_INSUFFICIENT_RESOURCES;
    ObReferenceObject(DeviceObject);
    Relations->Count = 1;
    Relations->Objects[0] = DeviceObject;
    Irp->IoStatus.Information = (ULONG_PTR)Relations;
    return STATUS_SUCCESS;
}

static
NTSTATUS
ReturnString(
    _In_ PIRP Irp,
    _In_ PCWSTR String)
{
    SIZE_T Length = wcslen(String) * sizeof(WCHAR);
    PWCHAR Buffer;

    /* Terminated as a list too */
    Buffer = ExAllocatePoolWithTag(PagedPool, Length + 2 * sizeof(WCHAR), TAG_SHUTDOWNPNP);
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Buffer, Length + 2 * sizeof(WCHAR));
    RtlCopyMemory(Buffer, String, Length);
    Irp->IoStatus.Information = (ULONG_PTR)Buffer;
    return STATUS_SUCCESS;
}

static
NTSTATUS
PdoPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PDEVICE_CAPABILITIES Capabilities;
    NTSTATUS Status = Irp->IoStatus.Status;

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
        case IRP_MN_REMOVE_DEVICE:
            Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_ID:
            if (IoStack->Parameters.QueryId.IdType == BusQueryDeviceID ||
                IoStack->Parameters.QueryId.IdType == BusQueryHardwareIDs)
            {
                Status = ReturnString(Irp, POSHUTDOWNPNP_CHILD_ID);
            }
            else if (IoStack->Parameters.QueryId.IdType == BusQueryInstanceID)
            {
                Status = ReturnString(Irp, L"0");
            }
            break;

        case IRP_MN_QUERY_CAPABILITIES:
            Capabilities = IoStack->Parameters.DeviceCapabilities.Capabilities;
            Capabilities->UniqueID = TRUE;
            Capabilities->SilentInstall = TRUE;
            Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_DEVICE_RELATIONS:
            if (IoStack->Parameters.QueryDeviceRelations.Type == TargetDeviceRelation)
                Status = ReportDevice(Irp, DeviceObject);
            break;
    }

    return CompleteIrp(Irp, Status);
}

static
NTSTATUS
QueryBusRelations(
    _In_ PDEVICE_OBJECT Fdo,
    _In_ PIRP Irp)
{
    PSHUTDOWNPNP_EXTENSION Extension = Fdo->DeviceExtension;
    PSHUTDOWNPNP_EXTENSION ChildExtension;
    NTSTATUS Status;

    if (ShutdownSeen)
        KeSetEvent(&EnumeratedEvent, IO_NO_INCREMENT, FALSE);

    if (!Extension->Child)
    {
        Status = IoCreateDevice(Fdo->DriverObject, sizeof(SHUTDOWNPNP_EXTENSION), NULL, FILE_DEVICE_UNKNOWN,
                                FILE_AUTOGENERATED_DEVICE_NAME | FILE_DEVICE_SECURE_OPEN, FALSE, &Extension->Child);
        if (!NT_SUCCESS(Status))
        {
            Extension->Child = NULL;
            return Status;
        }
        ChildExtension = Extension->Child->DeviceExtension;
        RtlZeroMemory(ChildExtension, sizeof(*ChildExtension));
        ChildExtension->Kind = ChildPdo;
        Extension->Child->Flags &= ~DO_DEVICE_INITIALIZING;
    }

    return ReportDevice(Irp, Extension->Child);
}

static
NTSTATUS
NTAPI
ShutdownPnpDispatchPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PSHUTDOWNPNP_EXTENSION Extension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    PDEVICE_OBJECT LowerDevice = Extension->LowerDevice;
    NTSTATUS Status;

    if (Extension->Kind == ChildPdo)
        return PdoPnp(DeviceObject, Irp);

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            /* Both PDOs only complete it with success */
            if (Extension->Kind == ChildFdo)
                StartChildSlowly();
            else
                IoRegisterShutdownNotification(DeviceObject);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_DEVICE_RELATIONS:
            if (Extension->Kind != BusFdo || IoStack->Parameters.QueryDeviceRelations.Type != BusRelations)
                break;
            Status = QueryBusRelations(DeviceObject, Irp);
            if (!NT_SUCCESS(Status))
                return CompleteIrp(Irp, Status);
            Irp->IoStatus.Status = Status;
            break;

        case IRP_MN_REMOVE_DEVICE:
            if (Extension->Kind == BusFdo)
                IoUnregisterShutdownNotification(DeviceObject);
            if (Extension->Child)
                IoDeleteDevice(Extension->Child);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            IoSkipCurrentIrpStackLocation(Irp);
            Status = IoCallDriver(LowerDevice, Irp);
            IoDetachDevice(LowerDevice);
            IoDeleteDevice(DeviceObject);
            return Status;

        case IRP_MN_QUERY_REMOVE_DEVICE:
        case IRP_MN_CANCEL_REMOVE_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_CANCEL_STOP_DEVICE:
        case IRP_MN_STOP_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;
    }

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(LowerDevice, Irp);
}

static
NTSTATUS
NTAPI
ShutdownPnpDispatchPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PSHUTDOWNPNP_EXTENSION Extension = DeviceObject->DeviceExtension;

    PoStartNextPowerIrp(Irp);
    if (Extension->Kind == ChildPdo)
        return CompleteIrp(Irp, STATUS_SUCCESS);

    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(Extension->LowerDevice, Irp);
}

/* The first devices to know about the shutdown are the ones registered for it */
static
NTSTATUS
NTAPI
ShutdownPnpDispatchShutdown(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PSHUTDOWNPNP_EXTENSION Extension = DeviceObject->DeviceExtension;
    LARGE_INTEGER Timeout;
    UCHAR Result = RESULT_VALID;

    if (Extension->Kind != BusFdo)
        return CompleteIrp(Irp, STATUS_SUCCESS);

    if (ChildStarting)
        Result |= RESULT_STARTING;
    WriteCmos(CMOS_RESULT, Result);

    InterlockedExchange(&ShutdownSeen, 1);
    IoInvalidateDeviceRelations(Extension->Pdo, BusRelations);
    Timeout.QuadPart = -6 * 1000 * 10000LL;
    if (KeWaitForSingleObject(&EnumeratedEvent, Executive, KernelMode, FALSE, &Timeout) == STATUS_SUCCESS)
        WriteCmos(CMOS_RESULT, Result | RESULT_ENUMERATED);

    return CompleteIrp(Irp, STATUS_SUCCESS);
}

static
NTSTATUS
NTAPI
ShutdownPnpDispatchOther(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PSHUTDOWNPNP_EXTENSION Extension = DeviceObject->DeviceExtension;

    if (Extension->Kind == ChildPdo)
        return CompleteIrp(Irp, STATUS_INVALID_DEVICE_REQUEST);

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(Extension->LowerDevice, Irp);
}

static
VOID
NTAPI
ShutdownPnpUnload(
    _In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    static const WCHAR Suffix[] = L"\\Parameters";
    ULONG Present, Armed, Result, i;

    if (RegistryPath->Length + sizeof(Suffix) > sizeof(ParametersPath))
        return STATUS_NAME_TOO_LONG;
    RtlCopyMemory(ParametersPath, RegistryPath->Buffer, RegistryPath->Length);
    RtlCopyMemory((PUCHAR)ParametersPath + RegistryPath->Length, Suffix, sizeof(Suffix));

    KeInitializeEvent(&EnumeratedEvent, NotificationEvent, FALSE);

    /* Tell the user mode half about the last boot */
    Present = (ReadCmos(CMOS_PRESENT) == SSDT_PRESENT);
    Armed = Present && (ReadCmos(CMOS_STATE) == STATE_ARMED);
    Result = ReadCmos(CMOS_RESULT);
    if (Armed)
        WriteCmos(CMOS_STATE, 0);
    RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, ParametersPath);
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ParametersPath, POSHUTDOWNPNP_VALUE_PRESENT,
                          REG_DWORD, &Present, sizeof(Present));
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ParametersPath, POSHUTDOWNPNP_VALUE_ARMED,
                          REG_DWORD, &Armed, sizeof(Armed));
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, ParametersPath, POSHUTDOWNPNP_VALUE_RESULT,
                          REG_DWORD, &Result, sizeof(Result));

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = ShutdownPnpDispatchOther;
    DriverObject->MajorFunction[IRP_MJ_PNP] = ShutdownPnpDispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = ShutdownPnpDispatchPower;
    DriverObject->MajorFunction[IRP_MJ_SHUTDOWN] = ShutdownPnpDispatchShutdown;
    DriverObject->DriverExtension->AddDevice = ShutdownPnpAddDevice;
    DriverObject->DriverUnload = ShutdownPnpUnload;

    return STATUS_SUCCESS;
}
