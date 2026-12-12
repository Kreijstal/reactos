/*
 * PROJECT:     LiberNT HID over I2C Transport Driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     HID minidriver for devices that follow the HID over I2C protocol
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <ntifs.h>
#include <hidport.h>
#include <acpiioct.h>
#include <initguid.h>
#include "../../bus/inteli2c/inteli2c.h"
#include "protocol.h"

#define NDEBUG
#include <debug.h>

#define HIDI2C_TAG 'C2iH'
#define HIDI2C_BCD_VERSION 0x0100
#define HIDI2C_QUEUED_REPORTS 32
#define HIDI2C_RESET_TIMEOUT_MS 5000
#define HIDI2C_POWER_ON_DELAY_MS 60
#define HIDI2C_WAKE_RETRY_DELAY_US 500
#define HIDI2C_MAXIMUM_REPORT_LENGTH 0xfff0
#define HIDI2C_COMMAND_HEADER_LENGTH 10

#define HIDI2C_OPCODE_RESET 0x01
#define HIDI2C_OPCODE_GET_REPORT 0x02
#define HIDI2C_OPCODE_SET_REPORT 0x03
#define HIDI2C_OPCODE_SET_POWER 0x08
#define HIDI2C_POWER_ON 0x00
#define HIDI2C_POWER_SLEEP 0x01

DEFINE_GUID(HIDI2C_DSM_GUID, 0x3cdff6f7, 0x4267, 0x4555, 0xad, 0x05, 0xb3, 0x0a, 0x3d, 0x89, 0x38, 0xde);

#define HIDI2C_DSM_REVISION 1
#define HIDI2C_DSM_FUNCTION_DESCRIPTOR_ADDRESS 1

#pragma pack(push, 1)
typedef struct _HIDI2C_DESCRIPTOR
{
    USHORT wHIDDescLength;
    USHORT bcdVersion;
    USHORT wReportDescLength;
    USHORT wReportDescRegister;
    USHORT wInputRegister;
    USHORT wMaxInputLength;
    USHORT wOutputRegister;
    USHORT wMaxOutputLength;
    USHORT wCommandRegister;
    USHORT wDataRegister;
    USHORT wVendorID;
    USHORT wProductID;
    USHORT wVersionID;
    ULONG Reserved;
} HIDI2C_DESCRIPTOR, *PHIDI2C_DESCRIPTOR;
#pragma pack(pop)

C_ASSERT(sizeof(HIDI2C_DESCRIPTOR) == 30);

typedef struct _HIDI2C_DEVICE_EXTENSION
{
    PDEVICE_OBJECT DeviceObject;
    PDEVICE_OBJECT LowerDevice;
    HIDI2C_CONNECTION Connection;
    PFILE_OBJECT BusFileObject;
    PDEVICE_OBJECT BusDeviceObject;
    KMUTEX BusLock;
    HANDLE ReaderThread;
    KEVENT StopReader;
    BOOLEAN DescriptorValid;
    BOOLEAN Started;
    volatile LONG ResetPending;
    KEVENT ResetEvent;
    USHORT DescriptorAddress;
    HIDI2C_DESCRIPTOR Descriptor;
    PUCHAR ReportDescriptor;
    PUCHAR InputBuffer;
    ULONG InputBufferLength;
    KSPIN_LOCK QueueLock;
    LIST_ENTRY PendingReads;
    PUCHAR ReportQueue;
    ULONG ReportSlotLength;
    ULONG ReportQueueHead;
    ULONG ReportQueueCount;
} HIDI2C_DEVICE_EXTENSION, *PHIDI2C_DEVICE_EXTENSION;

static
PHIDI2C_DEVICE_EXTENSION
HidI2cGetExtension(
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PHID_DEVICE_EXTENSION HidExtension = DeviceObject->DeviceExtension;

    return HidExtension->MiniDeviceExtension;
}

static
VOID
HidI2cDelay(
    _In_ ULONG Microseconds)
{
    LARGE_INTEGER Interval;

    Interval.QuadPart = -(LONGLONG)Microseconds * 10;
    KeDelayExecutionThread(KernelMode, FALSE, &Interval);
}

/* NT 5.2 has no Resource Hub. Preserve repeated starts by sending both
 * halves in one buffered transaction to the matching controller. */
static NTSTATUS
HidI2cIoctl(PDEVICE_OBJECT Device, PFILE_OBJECT File, ULONG Code,
            PVOID Input, ULONG InputLength, PVOID Output, ULONG OutputLength)
{
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    PIRP Irp;
    NTSTATUS Status;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(Code, Device, Input, InputLength,
                                        Output, OutputLength, FALSE, &Event, &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(Irp)->FileObject = File;
    Status = IoCallDriver(Device, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    return Status;
}

static NTSTATUS
HidI2cBusWriteRead(PHIDI2C_DEVICE_EXTENSION Extension,
                   PVOID WriteBuffer, ULONG WriteLength, PVOID ReadBuffer, ULONG ReadLength)
{
    PINTELI2C_TRANSFER_REQUEST Request;
    PINTELI2C_TRANSFER_ENTRY Entry;
    ULONG Count = !!WriteLength + !!ReadLength;
    ULONG Offset = FIELD_OFFSET(INTELI2C_TRANSFER_REQUEST, Transfers) + Count * sizeof(*Entry);
    ULONG Size;
    NTSTATUS Status;

    if (!Extension->BusFileObject || !Count || WriteLength > MAXUSHORT || ReadLength > MAXUSHORT)
        return STATUS_INVALID_PARAMETER;
    Size = Offset + WriteLength + ReadLength;
    Request = ExAllocatePoolWithTag(NonPagedPool, Size, HIDI2C_TAG);
    if (!Request)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Request, Size);
    Request->Version = INTELI2C_INTERFACE_VERSION;
    Request->ControllerIndex = Extension->Connection.Controller;
    Request->SlaveAddress = Extension->Connection.Address;
    Request->AddressMode = Extension->Connection.TenBit;
    Request->ConnectionSpeed = Extension->Connection.Speed;
    Request->TransferCount = Count;
    Entry = Request->Transfers;
    if (WriteLength)
    {
        Entry->Direction = IntelI2cTransferDirectionWrite;
        Entry->BufferLength = WriteLength;
        Entry->BufferOffset = Offset;
        RtlCopyMemory((PUCHAR)Request + Offset, WriteBuffer, WriteLength);
        Offset += WriteLength;
        ++Entry;
    }
    if (ReadLength)
    {
        Entry->Direction = IntelI2cTransferDirectionRead;
        Entry->BufferLength = ReadLength;
        Entry->BufferOffset = Offset;
    }
    Status = HidI2cIoctl(Extension->BusDeviceObject, Extension->BusFileObject,
                         IOCTL_INTELI2C_EXECUTE_TRANSFER, Request, Size, Request, Size);
    if (NT_SUCCESS(Status) && ReadLength)
    {
        if (Entry->Transferred != ReadLength)
            Status = STATUS_DEVICE_PROTOCOL_ERROR;
        else
            RtlCopyMemory(ReadBuffer, (PUCHAR)Request + Offset, ReadLength);
    }
    ExFreePoolWithTag(Request, HIDI2C_TAG);
    return Status;
}

static NTSTATUS
HidI2cBusWrite(PHIDI2C_DEVICE_EXTENSION Extension, PVOID Data, ULONG Size)
{
    return HidI2cBusWriteRead(Extension, Data, Size, NULL, 0);
}

static
VOID
HidI2cLockBus(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension)
{
    KeWaitForSingleObject(&DeviceExtension->BusLock, Executive, KernelMode, FALSE, NULL);
}

static
VOID
HidI2cUnlockBus(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension)
{
    KeReleaseMutex(&DeviceExtension->BusLock, FALSE);
}

static
ULONG
HidI2cEncodeCommand(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension,
    _Out_writes_bytes_(5) PUCHAR Buffer,
    _In_ UCHAR Opcode,
    _In_ UCHAR ReportType,
    _In_ UCHAR ReportId)
{
    ULONG Length = 0;

    Buffer[Length++] = (UCHAR)DeviceExtension->Descriptor.wCommandRegister;
    Buffer[Length++] = (UCHAR)(DeviceExtension->Descriptor.wCommandRegister >> 8);
    if (ReportId < 0x0f)
    {
        Buffer[Length++] = (UCHAR)((ReportType << 4) | ReportId);
        Buffer[Length++] = Opcode;
    }
    else
    {
        Buffer[Length++] = (UCHAR)((ReportType << 4) | 0x0f);
        Buffer[Length++] = Opcode;
        Buffer[Length++] = ReportId;
    }
    return Length;
}

static
NTSTATUS
HidI2cSetPower(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension,
    _In_ UCHAR PowerState)
{
    UCHAR Command[5];
    ULONG Length;
    NTSTATUS Status;

    HidI2cLockBus(DeviceExtension);
    Length = HidI2cEncodeCommand(DeviceExtension, Command, HIDI2C_OPCODE_SET_POWER, 0, PowerState);
    Status = HidI2cBusWrite(DeviceExtension, Command, Length);
    if (!NT_SUCCESS(Status) && PowerState == HIDI2C_POWER_ON)
    {
        HidI2cDelay(HIDI2C_WAKE_RETRY_DELAY_US);
        Status = HidI2cBusWrite(DeviceExtension, Command, Length);
    }
    HidI2cUnlockBus(DeviceExtension);
    if (NT_SUCCESS(Status) && PowerState == HIDI2C_POWER_ON)
        HidI2cDelay(HIDI2C_POWER_ON_DELAY_MS * 1000);
    return Status;
}

static
NTSTATUS
HidI2cFetchReport(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension,
    _In_ UCHAR ReportType,
    _Inout_ PHID_XFER_PACKET Packet)
{
    UCHAR Command[7];
    PUCHAR Response;
    ULONG CommandLength;
    ULONG ResponseLength;
    ULONG ReportLength;
    ULONG Skip;
    NTSTATUS Status;

    if (!Packet->reportBuffer || !Packet->reportBufferLen)
        return STATUS_INVALID_PARAMETER;
    Skip = Packet->reportId ? 0 : 1;
    if (Packet->reportBufferLen <= Skip || Packet->reportBufferLen > HIDI2C_MAXIMUM_REPORT_LENGTH)
        return STATUS_INVALID_PARAMETER;
    ResponseLength = sizeof(USHORT) + Packet->reportBufferLen - Skip;
    Response = ExAllocatePoolWithTag(NonPagedPool, ResponseLength, HIDI2C_TAG);
    if (!Response)
        return STATUS_INSUFFICIENT_RESOURCES;

    CommandLength = HidI2cEncodeCommand(DeviceExtension, Command, HIDI2C_OPCODE_GET_REPORT, ReportType, Packet->reportId);
    Command[CommandLength++] = (UCHAR)DeviceExtension->Descriptor.wDataRegister;
    Command[CommandLength++] = (UCHAR)(DeviceExtension->Descriptor.wDataRegister >> 8);
    HidI2cLockBus(DeviceExtension);
    Status = HidI2cBusWriteRead(DeviceExtension, Command, CommandLength, Response, ResponseLength);
    HidI2cUnlockBus(DeviceExtension);
    if (NT_SUCCESS(Status))
    {
        ReportLength = Response[0] | ((ULONG)Response[1] << 8);
        if (ReportLength <= sizeof(USHORT) || ReportLength > ResponseLength)
        {
            Status = STATUS_DEVICE_DATA_ERROR;
        }
        else
        {
            ReportLength = min(ReportLength, ResponseLength) - sizeof(USHORT);
            if (Skip)
                Packet->reportBuffer[0] = 0;
            RtlCopyMemory(Packet->reportBuffer + Skip, Response + sizeof(USHORT), ReportLength);
            Packet->reportBufferLen = ReportLength + Skip;
        }
    }
    ExFreePoolWithTag(Response, HIDI2C_TAG);
    return Status;
}

static
NTSTATUS
HidI2cSendReport(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension,
    _In_ UCHAR ReportType,
    _In_ PHID_XFER_PACKET Packet,
    _In_ BOOLEAN UseOutputRegister)
{
    PUCHAR Command;
    ULONG DataLength;
    ULONG Length = 0;
    ULONG LengthOffset;
    NTSTATUS Status;

    if (!Packet->reportBuffer || !Packet->reportBufferLen)
        return STATUS_INVALID_PARAMETER;
    DataLength = Packet->reportBufferLen - 1;
    if (DataLength > HIDI2C_MAXIMUM_REPORT_LENGTH)
        return STATUS_INVALID_BUFFER_SIZE;
    Command = ExAllocatePoolWithTag(NonPagedPool, DataLength + HIDI2C_COMMAND_HEADER_LENGTH, HIDI2C_TAG);
    if (!Command)
        return STATUS_INSUFFICIENT_RESOURCES;

    if (UseOutputRegister)
    {
        Command[Length++] = (UCHAR)DeviceExtension->Descriptor.wOutputRegister;
        Command[Length++] = (UCHAR)(DeviceExtension->Descriptor.wOutputRegister >> 8);
    }
    else
    {
        Length = HidI2cEncodeCommand(DeviceExtension, Command, HIDI2C_OPCODE_SET_REPORT, ReportType, Packet->reportId);
        Command[Length++] = (UCHAR)DeviceExtension->Descriptor.wDataRegister;
        Command[Length++] = (UCHAR)(DeviceExtension->Descriptor.wDataRegister >> 8);
    }
    LengthOffset = Length;
    Length += sizeof(USHORT);
    if (Packet->reportId)
        Command[Length++] = Packet->reportId;
    RtlCopyMemory(Command + Length, Packet->reportBuffer + 1, DataLength);
    Length += DataLength;
    Command[LengthOffset] = (UCHAR)(Length - LengthOffset);
    Command[LengthOffset + 1] = (UCHAR)((Length - LengthOffset) >> 8);
    HidI2cLockBus(DeviceExtension);
    Status = HidI2cBusWrite(DeviceExtension, Command, Length);
    HidI2cUnlockBus(DeviceExtension);
    ExFreePoolWithTag(Command, HIDI2C_TAG);
    return Status;
}

static
VOID
NTAPI
HidI2cCancelRead(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE_EXTENSION DeviceExtension = HidI2cGetExtension(DeviceObject);
    KIRQL OldIrql;

    IoReleaseCancelSpinLock(Irp->CancelIrql);
    KeAcquireSpinLock(&DeviceExtension->QueueLock, &OldIrql);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
    KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
    Irp->IoStatus.Status = STATUS_CANCELLED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static
PIRP
HidI2cRemovePendingRead(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension)
{
    while (!IsListEmpty(&DeviceExtension->PendingReads))
    {
        PLIST_ENTRY Entry = RemoveHeadList(&DeviceExtension->PendingReads);
        PIRP Irp = CONTAINING_RECORD(Entry, IRP, Tail.Overlay.ListEntry);

        if (IoSetCancelRoutine(Irp, NULL))
            return Irp;
        InitializeListHead(&Irp->Tail.Overlay.ListEntry);
    }
    return NULL;
}

static
ULONG
HidI2cCopyReport(
    _Inout_ PIRP Irp,
    _In_reads_bytes_(Length) const UCHAR *Report,
    _In_ ULONG Length)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);

    Length = min(Length, IoStack->Parameters.DeviceIoControl.OutputBufferLength);
    RtlCopyMemory(Irp->UserBuffer, Report, Length);
    return Length;
}

static
VOID
HidI2cDeliverReport(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension,
    _In_reads_bytes_(Length) const UCHAR *Report,
    _In_ ULONG Length)
{
    PIRP Irp;
    KIRQL OldIrql;

    KeAcquireSpinLock(&DeviceExtension->QueueLock, &OldIrql);
    if (!DeviceExtension->Started)
    {
        KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
        return;
    }
    Irp = HidI2cRemovePendingRead(DeviceExtension);
    if (!Irp)
    {
        PUCHAR Slot;
        ULONG Index;

        if (DeviceExtension->ReportQueueCount == HIDI2C_QUEUED_REPORTS)
        {
            DeviceExtension->ReportQueueHead = (DeviceExtension->ReportQueueHead + 1) % HIDI2C_QUEUED_REPORTS;
            DeviceExtension->ReportQueueCount--;
        }
        Index = (DeviceExtension->ReportQueueHead + DeviceExtension->ReportQueueCount) % HIDI2C_QUEUED_REPORTS;
        Slot = DeviceExtension->ReportQueue + Index * DeviceExtension->ReportSlotLength;
        Slot[0] = (UCHAR)Length;
        Slot[1] = (UCHAR)(Length >> 8);
        RtlCopyMemory(Slot + sizeof(USHORT), Report, Length);
        DeviceExtension->ReportQueueCount++;
    }
    KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
    if (Irp)
    {
        Irp->IoStatus.Information = HidI2cCopyReport(Irp, Report, Length);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
}

static
VOID
HidI2cFailPendingReads(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension,
    _In_ NTSTATUS Status)
{
    PIRP Irp;
    KIRQL OldIrql;

    for (;;)
    {
        KeAcquireSpinLock(&DeviceExtension->QueueLock, &OldIrql);
        Irp = HidI2cRemovePendingRead(DeviceExtension);
        DeviceExtension->ReportQueueCount = 0;
        DeviceExtension->ReportQueueHead = 0;
        KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
        if (!Irp)
            break;
        Irp->IoStatus.Status = Status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
}

static
NTSTATUS
HidI2cReadReport(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension,
    _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    KIRQL OldIrql;
    ULONG Length;

    if (!Irp->UserBuffer || !IoStack->Parameters.DeviceIoControl.OutputBufferLength)
    {
        Irp->IoStatus.Status = STATUS_INVALID_USER_BUFFER;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_USER_BUFFER;
    }

    KeAcquireSpinLock(&DeviceExtension->QueueLock, &OldIrql);
    if (!DeviceExtension->Started)
    {
        KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_READY;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_READY;
    }
    if (DeviceExtension->ReportQueueCount)
    {
        PUCHAR Slot = DeviceExtension->ReportQueue + DeviceExtension->ReportQueueHead * DeviceExtension->ReportSlotLength;

        Length = HidI2cCopyReport(Irp, Slot + sizeof(USHORT), Slot[0] | ((ULONG)Slot[1] << 8));
        DeviceExtension->ReportQueueHead = (DeviceExtension->ReportQueueHead + 1) % HIDI2C_QUEUED_REPORTS;
        DeviceExtension->ReportQueueCount--;
        KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
        Irp->IoStatus.Information = Length;
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    IoMarkIrpPending(Irp);
    InsertTailList(&DeviceExtension->PendingReads, &Irp->Tail.Overlay.ListEntry);
    IoSetCancelRoutine(Irp, HidI2cCancelRead);
    if (Irp->Cancel && IoSetCancelRoutine(Irp, NULL))
    {
        RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
        KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
        Irp->IoStatus.Status = STATUS_CANCELLED;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_PENDING;
    }
    KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
    return STATUS_PENDING;
}

/* Some firmware supplies only a GPIO interrupt, which the legacy ACPI
 * bus cannot translate. Run synchronous bus operations on a passive thread.
 * The HID class still receives ordinary, cancellable asynchronous reads. */
static VOID NTAPI
HidI2cReader(PVOID Context)
{
    PHIDI2C_DEVICE_EXTENSION Extension = Context;
    LARGE_INTEGER Interval;
    const uint8_t *Payload;
    size_t Length;
    NTSTATUS Status;
    HIDI2C_RESULT Result;

    Interval.QuadPart = -100000; /* 10 milliseconds */
    while (KeWaitForSingleObject(&Extension->StopReader, Executive, KernelMode,
                                 FALSE, &Interval) == STATUS_TIMEOUT)
    {
        if (!Extension->Started && !Extension->ResetPending)
            continue;
        HidI2cLockBus(Extension);
        Status = HidI2cBusWriteRead(Extension, NULL, 0,
                                    Extension->InputBuffer, Extension->InputBufferLength);
        HidI2cUnlockBus(Extension);
        if (!NT_SUCCESS(Status))
            continue;
        Result = HidI2cParseInput(Extension->InputBuffer, Extension->InputBufferLength,
                                  &Payload, &Length);
        if (Result == HidI2cResetComplete && InterlockedExchange(&Extension->ResetPending, 0))
            KeSetEvent(&Extension->ResetEvent, IO_NO_INCREMENT, FALSE);
        else if (Result == HidI2cData)
            HidI2cDeliverReport(Extension, Payload, (ULONG)Length);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static
NTSTATUS
HidI2cEvaluateDescriptorAddress(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension)
{
    UCHAR InputBuffer[FIELD_OFFSET(ACPI_EVAL_INPUT_BUFFER_COMPLEX, Argument) + ACPI_METHOD_ARGUMENT_LENGTH(sizeof(GUID)) + 3 * ACPI_METHOD_ARGUMENT_LENGTH(sizeof(ULONG))];
    UCHAR OutputBuffer[FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument) + ACPI_METHOD_ARGUMENT_LENGTH(sizeof(ULONGLONG))];
    PACPI_EVAL_INPUT_BUFFER_COMPLEX Input = (PACPI_EVAL_INPUT_BUFFER_COMPLEX)InputBuffer;
    PACPI_EVAL_OUTPUT_BUFFER Output = (PACPI_EVAL_OUTPUT_BUFFER)OutputBuffer;
    PACPI_METHOD_ARGUMENT Argument;
    IO_STATUS_BLOCK IoStatus;
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status;

    RtlZeroMemory(InputBuffer, sizeof(InputBuffer));
    RtlZeroMemory(OutputBuffer, sizeof(OutputBuffer));
    Input->Signature = ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE;
    Input->MethodName[0] = '_';
    Input->MethodName[1] = 'D';
    Input->MethodName[2] = 'S';
    Input->MethodName[3] = 'M';
    Input->Size = sizeof(InputBuffer) - FIELD_OFFSET(ACPI_EVAL_INPUT_BUFFER_COMPLEX, Argument);
    Input->ArgumentCount = 4;
    Argument = Input->Argument;
    ACPI_METHOD_SET_ARGUMENT_BUFFER(Argument, &HIDI2C_DSM_GUID, sizeof(GUID));
    Argument = ACPI_METHOD_NEXT_ARGUMENT(Argument);
    ACPI_METHOD_SET_ARGUMENT_INTEGER(Argument, HIDI2C_DSM_REVISION);
    Argument = ACPI_METHOD_NEXT_ARGUMENT(Argument);
    ACPI_METHOD_SET_ARGUMENT_INTEGER(Argument, HIDI2C_DSM_FUNCTION_DESCRIPTOR_ADDRESS);
    Argument = ACPI_METHOD_NEXT_ARGUMENT(Argument);
    Argument->Type = ACPI_METHOD_ARGUMENT_PACKAGE;
    Argument->DataLength = sizeof(ULONG);
    Argument->Argument = 0;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildDeviceIoControlRequest(IOCTL_ACPI_EVAL_METHOD, DeviceExtension->LowerDevice, InputBuffer, sizeof(InputBuffer), OutputBuffer, sizeof(OutputBuffer), FALSE, &Event, &IoStatus);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = IoCallDriver(DeviceExtension->LowerDevice, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    if (!NT_SUCCESS(Status))
        return Status;
    if (IoStatus.Information < FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument) + ACPI_METHOD_ARGUMENT_LENGTH(sizeof(ULONG)) ||
        Output->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
        Output->Count < 1 ||
        Output->Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER)
    {
        return STATUS_ACPI_INVALID_DATA;
    }
    DeviceExtension->DescriptorAddress = (USHORT)Output->Argument[0].Argument;
    return STATUS_SUCCESS;
}

static NTSTATUS
HidI2cOpenBus(PHIDI2C_DEVICE_EXTENSION Extension)
{
    ACPI_EVAL_INPUT_BUFFER Input;
    PACPI_EVAL_OUTPUT_BUFFER Output;
    PWCHAR Interfaces, Name;
    NTSTATUS Status;
    ULONG Size = 4096;

    Input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    RtlCopyMemory(Input.MethodName, "_CRS", 4);
    Output = ExAllocatePoolWithTag(PagedPool, Size, HIDI2C_TAG);
    if (!Output)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Output, Size);
    Status = HidI2cIoctl(Extension->LowerDevice, NULL, IOCTL_ACPI_EVAL_METHOD,
                         &Input, sizeof(Input), Output, Size);
    if (NT_SUCCESS(Status) &&
        (Output->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || Output->Count != 1 ||
         Output->Argument[0].Type != ACPI_METHOD_ARGUMENT_BUFFER ||
         Output->Argument[0].DataLength > Size - FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument[0].Data) ||
         !HidI2cParseResources(Output->Argument[0].Data, Output->Argument[0].DataLength,
                               &Extension->Connection)))
        Status = STATUS_DEVICE_CONFIGURATION_ERROR;
    ExFreePoolWithTag(Output, HIDI2C_TAG);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = IoGetDeviceInterfaces(&GUID_DEVINTERFACE_INTEL_I2C, NULL, 0, &Interfaces);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = STATUS_DEVICE_NOT_CONNECTED;
    for (Name = Interfaces; *Name; Name += wcslen(Name) + 1)
    {
        UNICODE_STRING Path;
        PFILE_OBJECT File;
        PDEVICE_OBJECT Device;
        INTELI2C_CONTROLLER_INFORMATION Info;

        RtlInitUnicodeString(&Path, Name);
        Status = IoGetDeviceObjectPointer(&Path, FILE_READ_DATA | FILE_WRITE_DATA, &File, &Device);
        if (!NT_SUCCESS(Status))
            continue;
        RtlZeroMemory(&Info, sizeof(Info));
        Status = HidI2cIoctl(Device, File, IOCTL_INTELI2C_QUERY_CONTROLLER,
                             NULL, 0, &Info, sizeof(Info));
        if (NT_SUCCESS(Status) && Info.Version == INTELI2C_INTERFACE_VERSION &&
            Info.ControllerIndex == Extension->Connection.Controller)
        {
            Extension->BusFileObject = File;
            Extension->BusDeviceObject = Device;
            break;
        }
        ObDereferenceObject(File);
        Status = STATUS_DEVICE_NOT_CONNECTED;
    }
    ExFreePool(Interfaces);
    return Status;
}

static
VOID
HidI2cReleaseHardware(
    _Inout_ PHIDI2C_DEVICE_EXTENSION DeviceExtension)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&DeviceExtension->QueueLock, &OldIrql);
    DeviceExtension->Started = FALSE;
    KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
    HidI2cFailPendingReads(DeviceExtension, STATUS_DEVICE_NOT_CONNECTED);
    if (DeviceExtension->ReaderThread)
    {
        KeSetEvent(&DeviceExtension->StopReader, IO_NO_INCREMENT, FALSE);
        ZwWaitForSingleObject(DeviceExtension->ReaderThread, FALSE, NULL);
        ZwClose(DeviceExtension->ReaderThread);
        DeviceExtension->ReaderThread = NULL;
    }
    if (DeviceExtension->BusFileObject)
    {
        if (DeviceExtension->DescriptorValid)
            HidI2cSetPower(DeviceExtension, HIDI2C_POWER_SLEEP);
        ObDereferenceObject(DeviceExtension->BusFileObject);
        DeviceExtension->BusFileObject = NULL;
        DeviceExtension->BusDeviceObject = NULL;
    }
    if (DeviceExtension->ReportDescriptor)
    {
        ExFreePoolWithTag(DeviceExtension->ReportDescriptor, HIDI2C_TAG);
        DeviceExtension->ReportDescriptor = NULL;
    }
    if (DeviceExtension->InputBuffer)
    {
        ExFreePoolWithTag(DeviceExtension->InputBuffer, HIDI2C_TAG);
        DeviceExtension->InputBuffer = NULL;
    }
    if (DeviceExtension->ReportQueue)
    {
        ExFreePoolWithTag(DeviceExtension->ReportQueue, HIDI2C_TAG);
        DeviceExtension->ReportQueue = NULL;
    }
    DeviceExtension->DescriptorValid = FALSE;
    RtlZeroMemory(&DeviceExtension->Descriptor, sizeof(DeviceExtension->Descriptor));
}

static
NTSTATUS
HidI2cReset(
    _In_ PHIDI2C_DEVICE_EXTENSION DeviceExtension)
{
    UCHAR Command[5];
    LARGE_INTEGER Timeout;
    ULONG Length;
    NTSTATUS Status;

    Status = HidI2cSetPower(DeviceExtension, HIDI2C_POWER_ON);
    if (!NT_SUCCESS(Status))
        return Status;
    HidI2cLockBus(DeviceExtension);
    KeClearEvent(&DeviceExtension->ResetEvent);
    InterlockedExchange(&DeviceExtension->ResetPending, 1);
    Length = HidI2cEncodeCommand(DeviceExtension, Command, HIDI2C_OPCODE_RESET, 0, 0);
    Status = HidI2cBusWrite(DeviceExtension, Command, Length);
    HidI2cUnlockBus(DeviceExtension);
    if (!NT_SUCCESS(Status))
    {
        InterlockedExchange(&DeviceExtension->ResetPending, 0);
        return Status;
    }
    Timeout.QuadPart = -(LONGLONG)HIDI2C_RESET_TIMEOUT_MS * 10000;
    if (KeWaitForSingleObject(&DeviceExtension->ResetEvent, Executive, KernelMode, FALSE, &Timeout) == STATUS_TIMEOUT)
    {
        InterlockedExchange(&DeviceExtension->ResetPending, 0);
        DPRINT1("HIDI2C: device did not acknowledge the reset within %u ms\n", HIDI2C_RESET_TIMEOUT_MS);
        return STATUS_IO_TIMEOUT;
    }
    return HidI2cSetPower(DeviceExtension, HIDI2C_POWER_ON);
}

static
NTSTATUS
HidI2cStartHardware(
    _Inout_ PHIDI2C_DEVICE_EXTENSION DeviceExtension,
    _In_opt_ PCM_RESOURCE_LIST Resources)
{
    PHIDI2C_DESCRIPTOR Descriptor = &DeviceExtension->Descriptor;
    UCHAR Register[sizeof(USHORT)];
    KIRQL OldIrql;
    NTSTATUS Status;

    OBJECT_ATTRIBUTES Attributes;

    UNREFERENCED_PARAMETER(Resources);
    HidI2cReleaseHardware(DeviceExtension);
    Status = HidI2cEvaluateDescriptorAddress(DeviceExtension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("HIDI2C: _DSM did not return the HID descriptor address, status=0x%08lx\n", Status);
        return Status;
    }
    Status = HidI2cOpenBus(DeviceExtension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("HIDI2C: controller open failed, status=0x%08lx\n", Status);
        return Status;
    }

    Register[0] = (UCHAR)DeviceExtension->DescriptorAddress;
    Register[1] = (UCHAR)(DeviceExtension->DescriptorAddress >> 8);
    HidI2cLockBus(DeviceExtension);
    Status = HidI2cBusWriteRead(DeviceExtension, Register, sizeof(Register), Descriptor, sizeof(*Descriptor));
    if (!NT_SUCCESS(Status))
    {
        HidI2cDelay(HIDI2C_WAKE_RETRY_DELAY_US);
        Status = HidI2cBusWriteRead(DeviceExtension, Register, sizeof(Register), Descriptor, sizeof(*Descriptor));
    }
    HidI2cUnlockBus(DeviceExtension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("HIDI2C: HID descriptor read at 0x%04x failed, status=0x%08lx\n", DeviceExtension->DescriptorAddress, Status);
        goto Fail;
    }
    if (Descriptor->bcdVersion != HIDI2C_BCD_VERSION || Descriptor->wHIDDescLength != sizeof(*Descriptor) || !Descriptor->wReportDescLength || Descriptor->wMaxInputLength < sizeof(USHORT))
    {
        DPRINT1("HIDI2C: unsupported HID descriptor, version=0x%04x length=%u report=%u input=%u\n", Descriptor->bcdVersion, Descriptor->wHIDDescLength, Descriptor->wReportDescLength, Descriptor->wMaxInputLength);
        Status = STATUS_DEVICE_PROTOCOL_ERROR;
        goto Fail;
    }
    DeviceExtension->DescriptorValid = TRUE;

    DeviceExtension->InputBufferLength = Descriptor->wMaxInputLength;
    DeviceExtension->ReportSlotLength = DeviceExtension->InputBufferLength;
    DeviceExtension->InputBuffer = ExAllocatePoolWithTag(NonPagedPool, DeviceExtension->InputBufferLength, HIDI2C_TAG);
    DeviceExtension->ReportQueue = ExAllocatePoolWithTag(NonPagedPool, DeviceExtension->ReportSlotLength * HIDI2C_QUEUED_REPORTS, HIDI2C_TAG);
    DeviceExtension->ReportDescriptor = ExAllocatePoolWithTag(NonPagedPool, Descriptor->wReportDescLength, HIDI2C_TAG);
    if (!DeviceExtension->InputBuffer || !DeviceExtension->ReportQueue || !DeviceExtension->ReportDescriptor)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Fail;
    }

    KeInitializeEvent(&DeviceExtension->StopReader, NotificationEvent, FALSE);
    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = PsCreateSystemThread(&DeviceExtension->ReaderThread, SYNCHRONIZE, &Attributes, NULL,
                                  NULL, HidI2cReader, DeviceExtension);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Status = HidI2cReset(DeviceExtension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("HIDI2C: reset failed, status=0x%08lx\n", Status);
        goto Fail;
    }

    Register[0] = (UCHAR)Descriptor->wReportDescRegister;
    Register[1] = (UCHAR)(Descriptor->wReportDescRegister >> 8);
    HidI2cLockBus(DeviceExtension);
    Status = HidI2cBusWriteRead(DeviceExtension, Register, sizeof(Register), DeviceExtension->ReportDescriptor, Descriptor->wReportDescLength);
    HidI2cUnlockBus(DeviceExtension);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("HIDI2C: report descriptor read failed, status=0x%08lx\n", Status);
        goto Fail;
    }

    KeAcquireSpinLock(&DeviceExtension->QueueLock, &OldIrql);
    DeviceExtension->ReportQueueHead = 0;
    DeviceExtension->ReportQueueCount = 0;
    DeviceExtension->Started = TRUE;
    KeReleaseSpinLock(&DeviceExtension->QueueLock, OldIrql);
    DPRINT1("HIDI2C: device %04x:%04x version %04x started, report descriptor %u bytes, input %u bytes\n", Descriptor->wVendorID, Descriptor->wProductID, Descriptor->wVersionID, Descriptor->wReportDescLength, Descriptor->wMaxInputLength);
    return STATUS_SUCCESS;

Fail:
    HidI2cReleaseHardware(DeviceExtension);
    return Status;
}

static
NTSTATUS
HidI2cCompleteWithBuffer(
    _Inout_ PIRP Irp,
    _In_reads_bytes_(Length) const VOID *Data,
    _In_ ULONG Length)
{
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_SUCCESS;

    if (!Irp->UserBuffer || IoStack->Parameters.DeviceIoControl.OutputBufferLength < Length)
    {
        Status = STATUS_BUFFER_TOO_SMALL;
        Irp->IoStatus.Information = 0;
    }
    else
    {
        RtlCopyMemory(Irp->UserBuffer, Data, Length);
        Irp->IoStatus.Information = Length;
    }
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
HidI2cInternalDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE_EXTENSION DeviceExtension = HidI2cGetExtension(DeviceObject);
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    ULONG IoControlCode = IoStack->Parameters.DeviceIoControl.IoControlCode;
    PHID_XFER_PACKET Packet;
    NTSTATUS Status;

    if (IoControlCode == IOCTL_HID_READ_REPORT)
        return HidI2cReadReport(DeviceExtension, Irp);

    Irp->IoStatus.Information = 0;
    if (!DeviceExtension->Started)
    {
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_READY;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_DEVICE_NOT_READY;
    }

    switch (IoControlCode)
    {
        case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        {
            HID_DESCRIPTOR HidDescriptor;

            RtlZeroMemory(&HidDescriptor, sizeof(HidDescriptor));
            HidDescriptor.bLength = sizeof(HidDescriptor);
            HidDescriptor.bDescriptorType = HID_HID_DESCRIPTOR_TYPE;
            HidDescriptor.bcdHID = DeviceExtension->Descriptor.bcdVersion;
            HidDescriptor.bNumDescriptors = 1;
            HidDescriptor.DescriptorList[0].bReportType = HID_REPORT_DESCRIPTOR_TYPE;
            HidDescriptor.DescriptorList[0].wReportLength = DeviceExtension->Descriptor.wReportDescLength;
            return HidI2cCompleteWithBuffer(Irp, &HidDescriptor, sizeof(HidDescriptor));
        }

        case IOCTL_HID_GET_REPORT_DESCRIPTOR:
            return HidI2cCompleteWithBuffer(Irp, DeviceExtension->ReportDescriptor, DeviceExtension->Descriptor.wReportDescLength);

        case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        {
            HID_DEVICE_ATTRIBUTES Attributes;

            RtlZeroMemory(&Attributes, sizeof(Attributes));
            Attributes.Size = sizeof(Attributes);
            Attributes.VendorID = DeviceExtension->Descriptor.wVendorID;
            Attributes.ProductID = DeviceExtension->Descriptor.wProductID;
            Attributes.VersionNumber = DeviceExtension->Descriptor.wVersionID;
            return HidI2cCompleteWithBuffer(Irp, &Attributes, sizeof(Attributes));
        }

        case IOCTL_HID_GET_FEATURE:
        case IOCTL_HID_GET_INPUT_REPORT:
            Packet = Irp->UserBuffer;
            if (!Packet)
                Status = STATUS_INVALID_PARAMETER;
            else
                Status = HidI2cFetchReport(DeviceExtension, IoControlCode == IOCTL_HID_GET_FEATURE ? HIDI2C_REPORT_TYPE_FEATURE : HIDI2C_REPORT_TYPE_INPUT, Packet);
            if (NT_SUCCESS(Status))
                Irp->IoStatus.Information = Packet->reportBufferLen;
            break;

        case IOCTL_HID_SET_FEATURE:
        case IOCTL_HID_SET_OUTPUT_REPORT:
        case IOCTL_HID_WRITE_REPORT:
            Packet = Irp->UserBuffer;
            if (!Packet)
            {
                Status = STATUS_INVALID_PARAMETER;
            }
            else if (IoControlCode == IOCTL_HID_WRITE_REPORT && DeviceExtension->Descriptor.wMaxOutputLength)
            {
                Status = HidI2cSendReport(DeviceExtension, HIDI2C_REPORT_TYPE_OUTPUT, Packet, TRUE);
            }
            else
            {
                Status = HidI2cSendReport(DeviceExtension, IoControlCode == IOCTL_HID_SET_FEATURE ? HIDI2C_REPORT_TYPE_FEATURE : HIDI2C_REPORT_TYPE_OUTPUT, Packet, FALSE);
            }
            if (NT_SUCCESS(Status))
                Irp->IoStatus.Information = Packet->reportBufferLen;
            break;

        case IOCTL_HID_ACTIVATE_DEVICE:
        case IOCTL_HID_DEACTIVATE_DEVICE:
            Status = STATUS_SUCCESS;
            break;

        default:
            Status = STATUS_NOT_SUPPORTED;
            break;
    }
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static
NTSTATUS
NTAPI
HidI2cPnpCompletion(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static
NTSTATUS
NTAPI
HidI2cPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE_EXTENSION DeviceExtension = HidI2cGetExtension(DeviceObject);
    PIO_STACK_LOCATION IoStack = IoGetCurrentIrpStackLocation(Irp);
    KEVENT Event;
    NTSTATUS Status;

    switch (IoStack->MinorFunction)
    {
        case IRP_MN_START_DEVICE:
            KeInitializeEvent(&Event, NotificationEvent, FALSE);
            IoCopyCurrentIrpStackLocationToNext(Irp);
            IoSetCompletionRoutine(Irp, HidI2cPnpCompletion, &Event, TRUE, TRUE, TRUE);
            Status = IoCallDriver(DeviceExtension->LowerDevice, Irp);
            if (Status == STATUS_PENDING)
            {
                KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
                Status = Irp->IoStatus.Status;
            }
            if (NT_SUCCESS(Status))
                Status = HidI2cStartHardware(DeviceExtension, IoStack->Parameters.StartDevice.AllocatedResourcesTranslated);
            Irp->IoStatus.Status = Status;
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            return Status;

        case IRP_MN_STOP_DEVICE:
        case IRP_MN_SURPRISE_REMOVAL:
        case IRP_MN_REMOVE_DEVICE:
            HidI2cReleaseHardware(DeviceExtension);
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;

        case IRP_MN_QUERY_STOP_DEVICE:
        case IRP_MN_QUERY_REMOVE_DEVICE:
            Irp->IoStatus.Status = STATUS_SUCCESS;
            break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(DeviceExtension->LowerDevice, Irp);
}

static
NTSTATUS
NTAPI
HidI2cPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE_EXTENSION DeviceExtension = HidI2cGetExtension(DeviceObject);

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(DeviceExtension->LowerDevice, Irp);
}

static
NTSTATUS
NTAPI
HidI2cPassThrough(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    PHIDI2C_DEVICE_EXTENSION DeviceExtension = HidI2cGetExtension(DeviceObject);

    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(DeviceExtension->LowerDevice, Irp);
}

static
NTSTATUS
NTAPI
HidI2cCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static
NTSTATUS
NTAPI
HidI2cAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT DeviceObject)
{
    PHID_DEVICE_EXTENSION HidExtension = DeviceObject->DeviceExtension;
    PHIDI2C_DEVICE_EXTENSION DeviceExtension = HidExtension->MiniDeviceExtension;

    UNREFERENCED_PARAMETER(DriverObject);
    RtlZeroMemory(DeviceExtension, sizeof(*DeviceExtension));
    DeviceExtension->DeviceObject = DeviceObject;
    DeviceExtension->LowerDevice = HidExtension->NextDeviceObject;
    KeInitializeMutex(&DeviceExtension->BusLock, 0);
    KeInitializeEvent(&DeviceExtension->ResetEvent, NotificationEvent, FALSE);
    KeInitializeSpinLock(&DeviceExtension->QueueLock);
    InitializeListHead(&DeviceExtension->PendingReads);
    return STATUS_SUCCESS;
}

static
VOID
NTAPI
HidI2cUnload(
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
    HID_MINIDRIVER_REGISTRATION Registration;

    DriverObject->MajorFunction[IRP_MJ_CREATE] = HidI2cCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE] = HidI2cCreateClose;
    DriverObject->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = HidI2cInternalDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP] = HidI2cPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = HidI2cPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = HidI2cPassThrough;
    DriverObject->DriverExtension->AddDevice = HidI2cAddDevice;
    DriverObject->DriverUnload = HidI2cUnload;

    RtlZeroMemory(&Registration, sizeof(Registration));
    Registration.Revision = HID_REVISION;
    Registration.DriverObject = DriverObject;
    Registration.RegistryPath = RegistryPath;
    Registration.DeviceExtensionSize = sizeof(HIDI2C_DEVICE_EXTENSION);
    Registration.DevicesArePolled = FALSE;
    return HidRegisterMinidriver(&Registration);
}
