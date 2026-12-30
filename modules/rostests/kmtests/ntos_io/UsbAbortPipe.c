/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test aborting a USB transfer whose buffer is still being mapped
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

/*
 * Needs the serial adapter of QEMU on a UHCI controller, for which there is no driver, and
 * memory above 4 GB, so that the transfers of the controller need map registers:
 *   -m 4G -device ich9-usb-uhci1,id=uh -chardev null,id=us
 *   -device usb-serial,bus=uh.0,chardev=us,always-plugged=on
 * Reading from its bulk endpoint never ends by itself.
 */

#include <kmt_test.h>
#include <usb.h>
#include <usbioctl.h>
#include <usbdlib.h>

#define TAG_TEST 'bAsU'
#define RUN_PAGES 16
#define MAX_RUNS 512

typedef struct _REQUEST
{
    PIRP Irp;
    KEVENT Done;
    LONG Order;
    NTSTATUS Status;
    union
    {
        URB Urb;
        UCHAR Space[512];
    };
} REQUEST, *PREQUEST;

static LONG Order;

static PDEVICE_OBJECT DmaDevice;
static PDMA_ADAPTER Adapter;
static PVOID Runs[MAX_RUNS];
static volatile LONG RunCount;
static KEVENT RunEvent;

static IO_COMPLETION_ROUTINE RequestDone;
static
NTSTATUS
NTAPI
RequestDone(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID Context)
{
    PREQUEST Request = Context;

    Request->Status = Irp->IoStatus.Status;
    Request->Order = InterlockedIncrement(&Order);
    KeSetEvent(&Request->Done, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static
BOOLEAN
Send(PDEVICE_OBJECT Device, PREQUEST Request)
{
    PIO_STACK_LOCATION Stack;

    KeInitializeEvent(&Request->Done, NotificationEvent, FALSE);
    Request->Order = 0;
    Request->Status = STATUS_PENDING;
    Request->Irp = IoAllocateIrp(Device->StackSize, FALSE);
    ok(Request->Irp != NULL, "No IRP\n");
    if (Request->Irp == NULL)
        return FALSE;

    Request->Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Stack = IoGetNextIrpStackLocation(Request->Irp);
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    Stack->Parameters.Others.Argument1 = &Request->Urb;
    IoSetCompletionRoutine(Request->Irp, RequestDone, Request, TRUE, TRUE, TRUE);
    IoCallDriver(Device, Request->Irp);
    return TRUE;
}

static
BOOLEAN
WaitDone(PREQUEST Request, LONG Milliseconds)
{
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -10000LL * Milliseconds;
    return KeWaitForSingleObject(&Request->Done, Executive, KernelMode, FALSE, &Timeout) == STATUS_SUCCESS;
}

static
VOID
Finish(PREQUEST Request)
{
    if (Request->Irp == NULL)
        return;
    if (!WaitDone(Request, 0))
    {
        IoCancelIrp(Request->Irp);
        KeWaitForSingleObject(&Request->Done, Executive, KernelMode, FALSE, NULL);
    }
    IoFreeIrp(Request->Irp);
    Request->Irp = NULL;
}

static
NTSTATUS
SendAndWait(PDEVICE_OBJECT Device, PREQUEST Request)
{
    if (!Send(Device, Request))
        return STATUS_INSUFFICIENT_RESOURCES;
    ok(WaitDone(Request, 5000), "URB function %x did not complete\n", Request->Urb.UrbHeader.Function);
    Finish(Request);
    return Request->Status;
}

/* Whether the device object belongs to the serial adapter */
static
BOOLEAN
IsAdapter(PDEVICE_OBJECT Device)
{
    KEVENT Event;
    IO_STATUS_BLOCK IoStatus;
    PIRP Irp;
    PIO_STACK_LOCATION Stack;
    NTSTATUS Status;
    BOOLEAN Found;

    if (!(Device->Flags & DO_BUS_ENUMERATED_DEVICE))
        return FALSE;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, Device, NULL, 0, NULL, &Event, &IoStatus);
    if (Irp == NULL)
        return FALSE;
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MinorFunction = IRP_MN_QUERY_ID;
    Stack->Parameters.QueryId.IdType = BusQueryDeviceID;
    Status = IoCallDriver(Device, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = IoStatus.Status;
    }
    if (!NT_SUCCESS(Status) || !IoStatus.Information)
        return FALSE;

    trace("Device %p: %ls\n", Device, (PWSTR)IoStatus.Information);
    Found = _wcsnicmp((PWSTR)IoStatus.Information, L"USB\\VID_0403&PID_6001", 21) == 0;
    ExFreePool((PVOID)IoStatus.Information);
    return Found;
}

static
PDEVICE_OBJECT
FindAdapter(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Driver\\usbhub");
    PDRIVER_OBJECT Driver;
    PDEVICE_OBJECT Devices[32], Found = NULL;
    ULONG Count = 0, i;

    if (!NT_SUCCESS(ObReferenceObjectByName(&Name, OBJ_CASE_INSENSITIVE, NULL, 0, IoDriverObjectType,
                                            KernelMode, NULL, (PVOID *)&Driver)))
    {
        return NULL;
    }
    if (NT_SUCCESS(IoEnumerateDeviceObjectList(Driver, Devices, sizeof(Devices), &Count)))
    {
        for (i = 0; i < Count; i++)
        {
            if (Found == NULL && IsAdapter(Devices[i]))
                Found = Devices[i];
            else
                ObDereferenceObject(Devices[i]);
        }
    }
    ObDereferenceObject(Driver);
    return Found;
}

/* Configures the device and returns its bulk IN pipe */
static
USBD_PIPE_HANDLE
Configure(PDEVICE_OBJECT Device, PREQUEST Request, PUCHAR Buffer)
{
    PUSB_CONFIGURATION_DESCRIPTOR Config = (PVOID)Buffer;
    PUSB_INTERFACE_DESCRIPTOR Interface;
    PUSBD_INTERFACE_INFORMATION Info;
    NTSTATUS Status;
    USHORT Size;
    ULONG i;

    RtlZeroMemory(Request->Space, sizeof(Request->Space));
    UsbBuildGetDescriptorRequest(&Request->Urb, sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST),
                                 USB_CONFIGURATION_DESCRIPTOR_TYPE, 0, 0, Buffer, NULL, 256, NULL);
    Status = SendAndWait(Device, Request);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return NULL;

    Interface = (PVOID)(Buffer + Config->bLength);
    ok_eq_uint(Interface->bDescriptorType, USB_INTERFACE_DESCRIPTOR_TYPE);

    Size = GET_SELECT_CONFIGURATION_REQUEST_SIZE(1, Interface->bNumEndpoints);
    ok(Size <= sizeof(Request->Space), "%u bytes\n", Size);
    if (Size > sizeof(Request->Space))
        return NULL;
    RtlZeroMemory(Request->Space, sizeof(Request->Space));
    UsbBuildSelectConfigurationRequest(&Request->Urb, Size, Config);
    Info = &Request->Urb.UrbSelectConfiguration.Interface;
    Info->Length = GET_USBD_INTERFACE_SIZE(Interface->bNumEndpoints);
    Info->InterfaceNumber = Interface->bInterfaceNumber;
    Info->AlternateSetting = Interface->bAlternateSetting;
    Info->NumberOfPipes = Interface->bNumEndpoints;
    for (i = 0; i < Info->NumberOfPipes; i++)
        Info->Pipes[i].MaximumTransferSize = PAGE_SIZE;
    Status = SendAndWait(Device, Request);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return NULL;

    for (i = 0; i < Info->NumberOfPipes; i++)
    {
        if (Info->Pipes[i].PipeType == UsbdPipeTypeBulk && USBD_PIPE_DIRECTION_IN(&Info->Pipes[i]))
            return Info->Pipes[i].PipeHandle;
    }
    return NULL;
}

static DRIVER_CONTROL GotRegisters;
static
IO_ALLOCATION_ACTION
NTAPI
GotRegisters(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID MapRegisterBase, PVOID Context)
{
    Runs[RunCount] = MapRegisterBase;
    InterlockedIncrement(&RunCount);
    KeSetEvent(&RunEvent, IO_NO_INCREMENT, FALSE);
    return DeallocateObjectKeepRegisters;
}

/* Takes all map registers there are. One more request waits then, and everybody else behind it. */
static
BOOLEAN
TakeRegisters(VOID)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;
    KIRQL OldIrql;

    RunCount = 0;
    Timeout.QuadPart = -10000LL * 1000;
    while (RunCount < MAX_RUNS - 1)
    {
        KeInitializeEvent(&RunEvent, SynchronizationEvent, FALSE);
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        Status = Adapter->DmaOperations->AllocateAdapterChannel(Adapter, DmaDevice, RUN_PAGES,
                                                                GotRegisters, NULL);
        KeLowerIrql(OldIrql);
        ok_eq_hex(Status, STATUS_SUCCESS);
        if (!NT_SUCCESS(Status))
            return FALSE;
        if (KeWaitForSingleObject(&RunEvent, Executive, KernelMode, FALSE, &Timeout) != STATUS_SUCCESS)
            return TRUE;
    }
    return FALSE;
}

static
VOID
FreeRegisters(BOOLEAN OneWaits)
{
    LONG i, Count = RunCount;
    KIRQL OldIrql;

    for (i = 0; i < Count; i++)
    {
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        Adapter->DmaOperations->FreeMapRegisters(Adapter, Runs[i], RUN_PAGES);
        KeLowerIrql(OldIrql);
    }
    if (OneWaits)
    {
        KeWaitForSingleObject(&RunEvent, Executive, KernelMode, FALSE, NULL);
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        Adapter->DmaOperations->FreeMapRegisters(Adapter, Runs[Count], RUN_PAGES);
        KeLowerIrql(OldIrql);
    }
}

static
VOID
BuildRead(PREQUEST Request, USBD_PIPE_HANDLE Pipe, PUCHAR Buffer)
{
    RtlZeroMemory(Request->Space, sizeof(Request->Space));
    UsbBuildInterruptOrBulkTransferRequest(&Request->Urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                           Pipe, Buffer, NULL, 512,
                                           USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK, NULL);
}

static
VOID
BuildAbort(PREQUEST Request, USBD_PIPE_HANDLE Pipe)
{
    RtlZeroMemory(Request->Space, sizeof(Request->Space));
    Request->Urb.UrbHeader.Length = sizeof(struct _URB_PIPE_REQUEST);
    Request->Urb.UrbHeader.Function = URB_FUNCTION_ABORT_PIPE;
    Request->Urb.UrbPipeRequest.PipeHandle = Pipe;
}

static
VOID
TestAbort(PDEVICE_OBJECT Device, PREQUEST Read, PREQUEST Abort, USBD_PIPE_HANDLE Pipe, PUCHAR Buffer, BOOLEAN Mapping)
{
    BOOLEAN Waits = FALSE;

    trace("Abort of a transfer that is %s\n", Mapping ? "being mapped" : "with the controller");

    if (Mapping)
    {
        Waits = TakeRegisters();
        trace("%ld map registers taken\n", RunCount * RUN_PAGES);
        ok(Waits, "The map registers did not run out\n");
    }

    BuildRead(Read, Pipe, Buffer);
    BuildAbort(Abort, Pipe);
    if (Send(Device, Read))
    {
        ok(!WaitDone(Read, 100), "The read completed with %lx\n", Read->Status);

        if (Send(Device, Abort))
        {
            if (Waits)
                ok(!WaitDone(Abort, 300) || Read->Order != 0, "The abort completed before the transfer\n");
        }
        if (Mapping)
        {
            FreeRegisters(Waits);
            Mapping = FALSE;
        }

        ok(WaitDone(Abort, 3000), "The abort did not complete\n");
        ok(WaitDone(Read, 3000), "The aborted transfer did not complete\n");
        if (Read->Order != 0)
        {
            ok(Read->Order < Abort->Order, "Transfer %ld, abort %ld\n", Read->Order, Abort->Order);
            ok_eq_hex(Read->Status, STATUS_CANCELLED);
            ok_eq_hex(Read->Urb.UrbHeader.Status, USBD_STATUS_CANCELED);
        }
        ok_eq_hex(Abort->Status, STATUS_SUCCESS);
        Finish(Abort);
        Finish(Read);
    }
    if (Mapping)
        FreeRegisters(Waits);
}

START_TEST(UsbAbortPipe)
{
    DEVICE_DESCRIPTION Description;
    PDEVICE_OBJECT Device;
    PREQUEST Requests;
    USBD_PIPE_HANDLE Pipe;
    PUCHAR Buffer;
    ULONG Registers = 0;
    NTSTATUS Status;

    Device = FindAdapter();
    if (skip(Device != NULL, "No USB serial adapter\n"))
        return;

    Requests = ExAllocatePoolZero(NonPagedPool, 2 * sizeof(REQUEST), TAG_TEST);
    Buffer = ExAllocatePoolZero(NonPagedPool, PAGE_SIZE, TAG_TEST);
    Status = IoCreateDevice(KmtDriverObject, 0, NULL, FILE_DEVICE_UNKNOWN, 0, FALSE, &DmaDevice);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(Requests != NULL && Buffer != NULL && NT_SUCCESS(Status), "No memory\n"))
        goto Cleanup;

    RtlZeroMemory(&Description, sizeof(Description));
    Description.Version = DEVICE_DESCRIPTION_VERSION;
    Description.Master = TRUE;
    Description.ScatterGather = TRUE;
    Description.Dma32BitAddresses = TRUE;
    Description.InterfaceType = PCIBus;
    Description.DmaWidth = Width32Bits;
    Description.DmaSpeed = Compatible;
    Description.MaximumLength = MAXULONG;
    Adapter = IoGetDmaAdapter(NULL, &Description, &Registers);
    ok(Adapter != NULL, "No DMA adapter\n");
    trace("%lu map registers\n", Registers);

    Pipe = Configure(Device, &Requests[0], Buffer);
    ok(Pipe != NULL, "No bulk pipe\n");
    if (Pipe != NULL && Adapter != NULL)
    {
        TestAbort(Device, &Requests[0], &Requests[1], Pipe, Buffer, FALSE);
        if (!skip(Registers == RUN_PAGES, "No memory above 4 GB\n"))
        {
            TestAbort(Device, &Requests[0], &Requests[1], Pipe, Buffer, TRUE);
            /* The pipe goes on working */
            TestAbort(Device, &Requests[0], &Requests[1], Pipe, Buffer, FALSE);
        }
    }

    if (Adapter != NULL)
    {
        Adapter->DmaOperations->PutDmaAdapter(Adapter);
    }

Cleanup:
    if (NT_SUCCESS(Status))
        IoDeleteDevice(DmaDevice);
    if (Buffer != NULL)
        ExFreePoolWithTag(Buffer, TAG_TEST);
    if (Requests != NULL)
        ExFreePoolWithTag(Requests, TAG_TEST);
    ObDereferenceObject(Device);
}
