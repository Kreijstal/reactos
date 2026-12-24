/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A slow device: completes a read a second after it was cancelled
 */

#include <kmt_test.h>

#define IOCTL_GET_STATE 1

/* What the user-mode part gets to see */
#define STATE_IDLE      0
#define STATE_PENDING   1
#define STATE_CANCELLED 2
#define STATE_COMPLETED 3

static KMT_IRP_HANDLER CreateHandler;
static KMT_IRP_HANDLER ReadHandler;
static KMT_MESSAGE_HANDLER StateHandler;
static KDEFERRED_ROUTINE CompleteRead;
static DRIVER_CANCEL CancelRead;

static KTIMER Timer;
static KDPC Dpc;
static PUCHAR Data;
static LONG State;

NTSTATUS
TestEntry(
    IN PDRIVER_OBJECT DriverObject,
    IN PCUNICODE_STRING RegistryPath,
    OUT PCWSTR *DeviceName,
    IN OUT INT *Flags)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(DriverObject);
    UNREFERENCED_PARAMETER(RegistryPath);

    *DeviceName = L"MmLockedExit";
    *Flags = TESTENTRY_NO_EXCLUSIVE_DEVICE;
    KeInitializeTimer(&Timer);
    KmtRegisterIrpHandler(IRP_MJ_CREATE, NULL, CreateHandler);
    KmtRegisterIrpHandler(IRP_MJ_READ, NULL, ReadHandler);
    KmtRegisterMessageHandler(0, NULL, StateHandler);
    return STATUS_SUCCESS;
}

VOID
TestUnload(
    IN PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(DriverObject);
}

static
NTSTATUS
CreateHandler(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PIO_STACK_LOCATION IoStackLocation)
{
    UNREFERENCED_PARAMETER(IoStackLocation);

    /* The I/O manager locks the pages of the caller */
    DeviceObject->Flags |= DO_DIRECT_IO;
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static
VOID
NTAPI
CompleteRead(
    IN PKDPC TimerDpc,
    IN PVOID Context,
    IN PVOID SystemArgument1,
    IN PVOID SystemArgument2)
{
    PIRP Irp = Context;

    UNREFERENCED_PARAMETER(TimerDpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    ok(Data[0] == 0xAA && Data[PAGE_SIZE - 1] == 0xAA, "The page has %x and %x\n", Data[0], Data[PAGE_SIZE - 1]);
    RtlFillMemory(Data, PAGE_SIZE, 0x55);
    InterlockedExchange(&State, STATE_COMPLETED);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = PAGE_SIZE;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static
VOID
NTAPI
CancelRead(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    LARGE_INTEGER DueTime;

    UNREFERENCED_PARAMETER(DeviceObject);

    IoReleaseCancelSpinLock(Irp->CancelIrql);
    InterlockedExchange(&State, STATE_CANCELLED);
    KeInitializeDpc(&Dpc, CompleteRead, Irp);
    DueTime.QuadPart = -10 * 1000 * 1000;
    KeSetTimer(&Timer, DueTime, &Dpc);
}

static
NTSTATUS
ReadHandler(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp,
    IN PIO_STACK_LOCATION IoStackLocation)
{
    NTSTATUS Status = STATUS_PENDING;
    KIRQL Irql;

    Data = NULL;
    if (Irp->MdlAddress != NULL && IoStackLocation->Parameters.Read.Length == PAGE_SIZE)
        Data = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    ok(Data != NULL, "No page to read into\n");
    if (Data == NULL)
    {
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_PARAMETER;
    }

    IoMarkIrpPending(Irp);
    InterlockedExchange(&State, STATE_PENDING);
    IoAcquireCancelSpinLock(&Irql);
    if (Irp->Cancel)
    {
        Irp->CancelIrql = Irql;
        CancelRead(DeviceObject, Irp);
    }
    else
    {
        IoSetCancelRoutine(Irp, CancelRead);
        IoReleaseCancelSpinLock(Irql);
    }
    return Status;
}

static
NTSTATUS
StateHandler(
    IN PDEVICE_OBJECT DeviceObject,
    IN ULONG ControlCode,
    IN PVOID Buffer OPTIONAL,
    IN SIZE_T InLength,
    IN OUT PSIZE_T OutLength)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(InLength);

    if (ControlCode != IOCTL_GET_STATE || Buffer == NULL || *OutLength < sizeof(LONG))
        return STATUS_INVALID_PARAMETER;
    *(PLONG)Buffer = State;
    *OutLength = sizeof(LONG);
    /* The next read starts anew */
    InterlockedCompareExchange(&State, STATE_IDLE, STATE_COMPLETED);
    return STATUS_SUCCESS;
}
