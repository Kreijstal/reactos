/*
 * PROJECT:     ReactOS Realtek RTL8821CU Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     USB transport: configuration, vendor register requests,
 *              bulk-out frames and firmware packets, the bulk-in reader
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * ndis.sys is the function driver of the USB device; everything here is a
 * URB sent with IOCTL_INTERNAL_USB_SUBMIT_URB to the next-lower device
 * object NdisMGetDeviceProperty() names, which is the hub's PDO (usbhub or
 * usbhub3, over usbehci/usbxhci).
 *
 * What rtw88's usb.c does with the Linux USB core maps as follows:
 *
 *   usb_control_msg(0x05, 0xc0/0x40)  -> RTW88UsbReadReg/WriteReg, a
 *                                        synchronous vendor request
 *   usb_submit_urb(bulk out, ZERO_PACKET) -> a bulk-out URB, followed by a
 *                                        zero-length one when the transfer
 *                                        ends on a packet boundary
 *   four bulk-in URBs, resubmitted   -> RTW88_RX_URB, drained in order on
 *                                        the chip worker
 *
 * Vendor requests and the synchronous bulk-outs block, so they run at
 * PASSIVE_LEVEL only (the hardware layer guarantees that).  Frame
 * transmission is asynchronous and may be started at DISPATCH_LEVEL.
 */

#include "rtw88.h"

#define NDEBUG
#include <debug.h>

#define RTW88_USB_CMD_REQ           0x05
#define RTW88_USB_CTRL_TIMEOUT_MS   500
#define RTW88_USB_BULK_TIMEOUT_MS   2000
#define RTW88_USB_CTRL_RETRIES      3

/* ------------------------------------------------------------------ */
/*  Synchronous URB                                                    */
/* ------------------------------------------------------------------ */

static NTSTATUS NTAPI
RTW88UsbSyncComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

/* Caller owns the event, URB and transfer buffer through RTW88UsbWait. */
static NTSTATUS
RTW88UsbBegin(PRTW88_ADAPTER Adapter, PURB Urb, PKEVENT Event, PIRP *Pending)
{
    PIRP Irp;
    PIO_STACK_LOCATION Stack;

    if (Adapter->Flags & RTW88_FLAG_SURPRISE_REMOVED)
        return STATUS_DEVICE_REMOVED;

    Irp = IoAllocateIrp(Adapter->NextDeviceObject->StackSize, FALSE);
    if (Irp == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    KeInitializeEvent(Event, NotificationEvent, FALSE);

    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    Stack->Parameters.Others.Argument1 = Urb;
    IoSetCompletionRoutine(Irp, RTW88UsbSyncComplete, Event, TRUE, TRUE, TRUE);

    IoCallDriver(Adapter->NextDeviceObject, Irp);

    *Pending = Irp;
    return STATUS_SUCCESS;
}

/* Cancel and drain before releasing any storage, including on removal. */
static NTSTATUS
RTW88UsbWait(PURB Urb, PKEVENT Event, PIRP Irp, ULONG TimeoutMs)
{
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    Timeout.QuadPart = -10000LL * (LONGLONG)TimeoutMs;
    if (KeWaitForSingleObject(Event, Executive, KernelMode, FALSE, &Timeout) ==
        STATUS_TIMEOUT)
    {
        IoCancelIrp(Irp);
        KeWaitForSingleObject(Event, Executive, KernelMode, FALSE, NULL);
    }

    Status = Irp->IoStatus.Status;
    if (NT_SUCCESS(Status) && !USBD_SUCCESS(Urb->UrbHeader.Status))
        Status = STATUS_UNSUCCESSFUL;
    IoFreeIrp(Irp);
    return Status;
}

static NTSTATUS
RTW88UsbSubmitSync(PRTW88_ADAPTER Adapter, PURB Urb, ULONG TimeoutMs)
{
    KEVENT Event;
    PIRP Irp;
    NTSTATUS Status = RTW88UsbBegin(Adapter, Urb, &Event, &Irp);

    if (!NT_SUCCESS(Status))
        return Status;
    return RTW88UsbWait(Urb, &Event, Irp, TimeoutMs);
}

/* ------------------------------------------------------------------ */
/*  Vendor register requests (rtw_usb_read / rtw_usb_write)            */
/* ------------------------------------------------------------------ */

static NTSTATUS
RTW88UsbVendorRequest(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ BOOLEAN In,
    _In_ ULONG Address,
    _Inout_updates_bytes_(Length) PVOID Data,
    _In_ ULONG Length)
{
    struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST Urb;
    NTSTATUS Status = STATUS_UNSUCCESSFUL;
    ULONG Try;

    if (Length == 0 || Length > 254)
        return STATUS_INVALID_PARAMETER;

    /* One nonpaged bounce buffer, one request at a time. */
    KeWaitForSingleObject(&Adapter->RegLockEvent, Executive, KernelMode, FALSE, NULL);

    for (Try = 0; Try < RTW88_USB_CTRL_RETRIES; ++Try)
    {
        if (!In)
            RtlCopyMemory(Adapter->RegBuffer, Data, Length);

        RtlZeroMemory(&Urb, sizeof(Urb));
        UsbBuildVendorRequest((PURB)&Urb,
                              URB_FUNCTION_VENDOR_DEVICE,
                              sizeof(Urb),
                              In ? USBD_TRANSFER_DIRECTION_IN
                                 : USBD_TRANSFER_DIRECTION_OUT,
                              0,
                              RTW88_USB_CMD_REQ,
                              (USHORT)Address,
                              0,
                              Adapter->RegBuffer,
                              NULL,
                              Length,
                              NULL);

        Status = RTW88UsbSubmitSync(Adapter, (PURB)&Urb, RTW88_USB_CTRL_TIMEOUT_MS);
        /* A short register read would mix new bytes with the preceding
         * request in the shared bounce buffer. Retry the whole register. */
        if (NT_SUCCESS(Status) && Urb.TransferBufferLength != Length)
            Status = STATUS_DEVICE_DATA_ERROR;
        if (NT_SUCCESS(Status))
        {
            if (In)
                RtlCopyMemory(Data, Adapter->RegBuffer, Length);
            break;
        }
        if (Status == STATUS_DEVICE_REMOVED || Status == STATUS_NO_SUCH_DEVICE)
            break;
    }

    KeSetEvent(&Adapter->RegLockEvent, IO_NO_INCREMENT, FALSE);

    if (!NT_SUCCESS(Status) && Adapter->UsbErrors++ < 8)
        DPRINT1("rtw88: USB vendor %s 0x%04lx len %lu failed: 0x%08lx usbd 0x%08lx\n",
                In ? "read" : "write", Address, Length, Status,
                Urb.Hdr.Status);
    return Status;
}

static int
RTW88BusReadReg(void *Context, unsigned int Address, void *Buffer, unsigned int Length)
{
    return NT_SUCCESS(RTW88UsbVendorRequest((PRTW88_ADAPTER)Context, TRUE, Address,
                                            Buffer, Length)) ? 0 : -1;
}

static int
RTW88BusWriteReg(void *Context, unsigned int Address, const void *Buffer, unsigned int Length)
{
    return NT_SUCCESS(RTW88UsbVendorRequest((PRTW88_ADAPTER)Context, FALSE, Address,
                                            (PVOID)Buffer, Length)) ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/*  Synchronous bulk-out (firmware reserved pages, H2C packets)        */
/* ------------------------------------------------------------------ */

static NTSTATUS
RTW88UsbBulkOutSync(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ ULONG Pipe,
    _In_reads_bytes_(Length) const VOID *Buffer,
    _In_ ULONG Length)
{
    struct _URB_BULK_OR_INTERRUPT_TRANSFER Urb;
    NTSTATUS Status;

    if (Pipe >= Adapter->BulkOutCount)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&Urb, sizeof(Urb));
    UsbBuildInterruptOrBulkTransferRequest((PURB)&Urb, sizeof(Urb),
                                           Adapter->BulkOutPipe[Pipe],
                                           (PVOID)Buffer, NULL, Length,
                                           USBD_TRANSFER_DIRECTION_OUT, NULL);
    Status = RTW88UsbSubmitSync(Adapter, (PURB)&Urb, RTW88_USB_BULK_TIMEOUT_MS);

    /* URB_ZERO_PACKET: a transfer that fills its last packet exactly is
     * only finished by a zero-length one. */
    if (NT_SUCCESS(Status) && Adapter->BulkOutMaxPacket[Pipe] &&
        (Length % Adapter->BulkOutMaxPacket[Pipe]) == 0)
    {
        RtlZeroMemory(&Urb, sizeof(Urb));
        UsbBuildInterruptOrBulkTransferRequest((PURB)&Urb, sizeof(Urb),
                                               Adapter->BulkOutPipe[Pipe],
                                               NULL, NULL, 0,
                                               USBD_TRANSFER_DIRECTION_OUT, NULL);
        Status = RTW88UsbSubmitSync(Adapter, (PURB)&Urb, RTW88_USB_BULK_TIMEOUT_MS);
    }

    if (!NT_SUCCESS(Status) && Adapter->UsbErrors++ < 8)
        DPRINT1("rtw88: USB bulk-out pipe %lu len %lu failed: 0x%08lx usbd 0x%08lx\n",
                Pipe, Length, Status, Urb.Hdr.Status);
    return Status;
}

/* Only during initialization, after the synchronous transfer has drained
 * and before the chip worker can submit any data frames. */
NTSTATUS
RTW88UsbResetTxPipe(PRTW88_ADAPTER Adapter, ULONG Pipe)
{
    struct _URB_PIPE_REQUEST Urb;

    if (Pipe >= Adapter->BulkOutCount)
        return STATUS_INVALID_PARAMETER;

    RtlZeroMemory(&Urb, sizeof(Urb));
    Urb.Hdr.Length = sizeof(Urb);
    Urb.Hdr.Function = URB_FUNCTION_SYNC_RESET_PIPE_AND_CLEAR_STALL;
    Urb.PipeHandle = Adapter->BulkOutPipe[Pipe];
    return RTW88UsbSubmitSync(Adapter, (PURB)&Urb, RTW88_USB_BULK_TIMEOUT_MS);
}

static int
RTW88BusBulkOutSync(void *Context, unsigned int Pipe, const void *Buffer, unsigned int Length)
{
    return NT_SUCCESS(RTW88UsbBulkOutSync((PRTW88_ADAPTER)Context, Pipe, Buffer,
                                          Length)) ? 0 : -1;
}

/* Only the two 8821CU startup commands use this path. Keep the
 * nonpaged packet and URB alive even when completion runs inline. */
typedef struct _RTW88_STARTUP_TX
{
    KEVENT Event;
    PIRP Irp;
    struct _URB_BULK_OR_INTERRUPT_TRANSFER Urb;
    UCHAR Packet[80]; /* 48-byte descriptor and 32-byte H2C */
} RTW88_STARTUP_TX;

static void *
RTW88BeginStartupTx(void *Context, unsigned int Pipe, const void *Buffer, unsigned int Length)
{
    PRTW88_ADAPTER Adapter = Context;
    RTW88_STARTUP_TX *Tx;
    NTSTATUS Status;

    if (Pipe >= Adapter->BulkOutCount || Length != sizeof(Tx->Packet) ||
        !Adapter->BulkOutMaxPacket[Pipe] || Length % Adapter->BulkOutMaxPacket[Pipe] == 0)
        return NULL;

    Tx = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Tx), RTW88_TAG);
    if (!Tx)
        return NULL;
    RtlZeroMemory(Tx, sizeof(*Tx));
    RtlCopyMemory(Tx->Packet, Buffer, Length);
    UsbBuildInterruptOrBulkTransferRequest((PURB)&Tx->Urb, sizeof(Tx->Urb),
                                           Adapter->BulkOutPipe[Pipe],
                                           Tx->Packet, NULL, Length,
                                           USBD_TRANSFER_DIRECTION_OUT, NULL);
    Status = RTW88UsbBegin(Adapter, (PURB)&Tx->Urb, &Tx->Event, &Tx->Irp);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Tx, RTW88_TAG);
        return NULL;
    }
    return Tx;
}

static int
RTW88FinishStartupTx(void *Token)
{
    RTW88_STARTUP_TX *Tx = Token;
    NTSTATUS Status = RTW88UsbWait((PURB)&Tx->Urb, &Tx->Event, Tx->Irp,
                                  RTW88_USB_BULK_TIMEOUT_MS);

    if (NT_SUCCESS(Status) && Tx->Urb.TransferBufferLength != sizeof(Tx->Packet))
        Status = STATUS_DEVICE_DATA_ERROR;
    if (!NT_SUCCESS(Status))
        DPRINT1("rtw88: startup USB completion 0x%08lx usbd 0x%08lx bytes %lu\n",
                Status, Tx->Urb.Hdr.Status, Tx->Urb.TransferBufferLength);
    ExFreePoolWithTag(Tx, RTW88_TAG);
    return NT_SUCCESS(Status) ? 0 : -1;
}

const RTW88_BUS RTW88UsbBus =
{
    NULL,
    RTW88BusReadReg,
    RTW88BusWriteReg,
    RTW88BusBulkOutSync,
    RTW88BeginStartupTx,
    RTW88FinishStartupTx,
};

/* ------------------------------------------------------------------ */
/*  Asynchronous bulk-out (frames)                                     */
/* ------------------------------------------------------------------ */

PRTW88_TX_CONTEXT
RTW88UsbAllocateTx(_In_ PRTW88_ADAPTER Adapter)
{
    PSLIST_ENTRY Entry = ExInterlockedPopEntrySList(&Adapter->TxFreeList,
                                                    &Adapter->TxFreeLock);

    return Entry ? CONTAINING_RECORD(Entry, RTW88_TX_CONTEXT, Link) : NULL;
}

VOID
RTW88UsbFreeTx(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_TX_CONTEXT Tx)
{
    Tx->Nbl = NULL;
    Tx->Probe = FALSE;
    ExInterlockedPushEntrySList(&Adapter->TxFreeList, (PSLIST_ENTRY)&Tx->Link,
                                &Adapter->TxFreeLock);
}

static VOID
RTW88UsbBuildTxUrb(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_TX_CONTEXT Tx,
                   _In_ BOOLEAN Zlp)
{
    PIO_STACK_LOCATION Stack;

    RtlZeroMemory(Tx->Urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER));
    UsbBuildInterruptOrBulkTransferRequest(Tx->Urb,
                                           sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                           Adapter->BulkOutPipe[Tx->Pipe],
                                           Zlp ? NULL : Tx->Buffer, NULL,
                                           Zlp ? 0 : Tx->Length,
                                           USBD_TRANSFER_DIRECTION_OUT, NULL);

    IoReuseIrp(Tx->Irp, STATUS_SUCCESS);
    Stack = IoGetNextIrpStackLocation(Tx->Irp);
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    Stack->Parameters.Others.Argument1 = Tx->Urb;
}

static NTSTATUS NTAPI
RTW88UsbTxComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    PRTW88_TX_CONTEXT Tx = (PRTW88_TX_CONTEXT)Context;
    PRTW88_ADAPTER Adapter = Tx->Adapter;
    BOOLEAN Success = NT_SUCCESS(Irp->IoStatus.Status) &&
                      USBD_SUCCESS(Tx->Urb->UrbHeader.Status);

    UNREFERENCED_PARAMETER(DeviceObject);

    if (Success && Tx->NeedZlp && !Tx->ZlpPhase &&
        !(Adapter->Flags & (RTW88_FLAG_HALTING | RTW88_FLAG_SURPRISE_REMOVED)))
    {
        /* The second half of URB_ZERO_PACKET. */
        Tx->ZlpPhase = TRUE;
        RTW88UsbBuildTxUrb(Adapter, Tx, TRUE);
        IoSetCompletionRoutine(Tx->Irp, RTW88UsbTxComplete, Tx, TRUE, TRUE, TRUE);
        IoCallDriver(Adapter->NextDeviceObject, Tx->Irp);
        return STATUS_MORE_PROCESSING_REQUIRED;
    }

    if (!Success && Adapter->UsbErrors++ < 8)
        DPRINT1("rtw88: TX URB failed: 0x%08lx usbd 0x%08lx (pipe %lu len %lu)\n",
                Irp->IoStatus.Status, Tx->Urb->UrbHeader.Status, Tx->Pipe, Tx->Length);

    RTW88TxComplete(Adapter, Tx, Success);

    if (InterlockedDecrement(&Adapter->TxPending) == 0)
        KeSetEvent(&Adapter->TxIdleEvent, IO_NO_INCREMENT, FALSE);

    return STATUS_MORE_PROCESSING_REQUIRED;
}

NDIS_STATUS
RTW88UsbSubmitTx(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_TX_CONTEXT Tx)
{
    USHORT MaxPacket;

    if (Adapter->Flags & (RTW88_FLAG_HALTING | RTW88_FLAG_SURPRISE_REMOVED))
        return NDIS_STATUS_FAILURE;
    if (Tx->Pipe >= Adapter->BulkOutCount)
        return NDIS_STATUS_INVALID_PARAMETER;

    MaxPacket = Adapter->BulkOutMaxPacket[Tx->Pipe];
    Tx->NeedZlp = (MaxPacket != 0 && (Tx->Length % MaxPacket) == 0);
    Tx->ZlpPhase = FALSE;

    RTW88UsbBuildTxUrb(Adapter, Tx, FALSE);
    IoSetCompletionRoutine(Tx->Irp, RTW88UsbTxComplete, Tx, TRUE, TRUE, TRUE);

    if (InterlockedIncrement(&Adapter->TxPending) == 1)
        KeClearEvent(&Adapter->TxIdleEvent);

    IoCallDriver(Adapter->NextDeviceObject, Tx->Irp);
    return NDIS_STATUS_SUCCESS;
}

VOID
RTW88UsbWaitTxIdle(_In_ PRTW88_ADAPTER Adapter)
{
    LARGE_INTEGER Timeout;
    ULONG i;

    Timeout.QuadPart = -10000LL * 2000;
    if (KeWaitForSingleObject(&Adapter->TxIdleEvent, Executive, KernelMode,
                              FALSE, &Timeout) == STATUS_TIMEOUT)
    {
        DPRINT1("rtw88: %ld transmits still pending; cancelling\n",
                Adapter->TxPending);
        for (i = 0; i < RTW88_TX_CONTEXT_COUNT; ++i)
            IoCancelIrp(Adapter->TxContexts[i].Irp);
        KeWaitForSingleObject(&Adapter->TxIdleEvent, Executive, KernelMode,
                              FALSE, NULL);
    }
}

/* ------------------------------------------------------------------ */
/*  Bulk-in                                                            */
/* ------------------------------------------------------------------ */

static NTSTATUS NTAPI
RTW88UsbRxComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    PRTW88_RX_URB Rx = (PRTW88_RX_URB)Context;
    PRTW88_ADAPTER Adapter = Rx->Adapter;

    UNREFERENCED_PARAMETER(DeviceObject);

    Rx->Status = Irp->IoStatus.Status;
    if (NT_SUCCESS(Rx->Status) && !USBD_SUCCESS(Rx->Urb->UrbHeader.Status))
        Rx->Status = STATUS_UNSUCCESSFUL;
    Rx->Length = Rx->Urb->UrbBulkOrInterruptTransfer.TransferBufferLength;
    InterlockedExchange(&Rx->State, 2);

    if (InterlockedDecrement(&Adapter->RxOutstanding) == 0)
        KeSetEvent(&Adapter->RxIdleEvent, IO_NO_INCREMENT, FALSE);

    /* The chip worker parses it and puts it back. */
    KeSetEvent(&Adapter->ChipWake, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static VOID
RTW88UsbSubmitRx(_In_ PRTW88_ADAPTER Adapter, _In_ PRTW88_RX_URB Rx)
{
    PIO_STACK_LOCATION Stack;

    RtlZeroMemory(Rx->Urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER));
    UsbBuildInterruptOrBulkTransferRequest(Rx->Urb,
                                           sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                           Adapter->BulkInPipe,
                                           Rx->Buffer, NULL, RTW88_RX_BUFFER_SIZE,
                                           USBD_TRANSFER_DIRECTION_IN |
                                           USBD_SHORT_TRANSFER_OK, NULL);

    IoReuseIrp(Rx->Irp, STATUS_SUCCESS);
    Stack = IoGetNextIrpStackLocation(Rx->Irp);
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    Stack->Parameters.Others.Argument1 = Rx->Urb;
    IoSetCompletionRoutine(Rx->Irp, RTW88UsbRxComplete, Rx, TRUE, TRUE, TRUE);

    InterlockedExchange(&Rx->State, 1);
    if (InterlockedIncrement(&Adapter->RxOutstanding) == 1)
        KeClearEvent(&Adapter->RxIdleEvent);
    IoCallDriver(Adapter->NextDeviceObject, Rx->Irp);
}

NDIS_STATUS
RTW88UsbStartReceive(_In_ PRTW88_ADAPTER Adapter)
{
    ULONG i;

    if (Adapter->RxRunning)
        return NDIS_STATUS_SUCCESS;

    Adapter->RxRunning = TRUE;
    Adapter->RxNext = 0;
    for (i = 0; i < RTW88_RX_URB_COUNT; ++i)
        RTW88UsbSubmitRx(Adapter, &Adapter->RxUrbs[i]);

    DPRINT1("rtw88: bulk-in reader started (%u x %u bytes)\n",
            RTW88_RX_URB_COUNT, RTW88_RX_BUFFER_SIZE);
    return NDIS_STATUS_SUCCESS;
}

VOID
RTW88UsbStopReceive(_In_ PRTW88_ADAPTER Adapter)
{
    ULONG i;

    if (!Adapter->RxRunning)
        return;

    Adapter->RxRunning = FALSE;
    for (i = 0; i < RTW88_RX_URB_COUNT; ++i)
        if (Adapter->RxUrbs[i].State == 1)
            IoCancelIrp(Adapter->RxUrbs[i].Irp);

    KeWaitForSingleObject(&Adapter->RxIdleEvent, Executive, KernelMode, FALSE, NULL);
    for (i = 0; i < RTW88_RX_URB_COUNT; ++i)
        Adapter->RxUrbs[i].State = 0;
}

ULONG
RTW88UsbDrainReceive(_In_ PRTW88_ADAPTER Adapter,
                     _In_ RTW88_RX_FRAME_CALLBACK Callback)
{
    ULONG Frames = 0, Rounds;

    /* The bulk-in pipe is a FIFO: buffers complete in submission order, so
     * draining from RxNext keeps frames in the order they arrived. */
    for (Rounds = 0; Rounds < RTW88_RX_URB_COUNT; ++Rounds)
    {
        PRTW88_RX_URB Rx = &Adapter->RxUrbs[Adapter->RxNext];

        if (InterlockedCompareExchange(&Rx->State, 0, 0) != 2)
            break;

        if (NT_SUCCESS(Rx->Status))
        {
            if (Rx->Length > 0)
                Frames += Rtw88HwReceive(Adapter->Hw, Rx->Buffer, Rx->Length,
                                         Callback, Adapter);
        }
        else
        {
            Adapter->RxErrorCount++;
            if (Adapter->UsbErrors++ < 8)
                DPRINT1("rtw88: bulk-in URB failed: 0x%08lx usbd 0x%08lx\n",
                        Rx->Status, Rx->Urb->UrbHeader.Status);
        }

        if (Adapter->RxRunning &&
            Rx->Status != STATUS_CANCELLED &&
            Rx->Status != STATUS_DEVICE_REMOVED &&
            Rx->Status != STATUS_NO_SUCH_DEVICE &&
            !(Adapter->Flags & (RTW88_FLAG_HALTING | RTW88_FLAG_SURPRISE_REMOVED)))
            RTW88UsbSubmitRx(Adapter, Rx);
        else
            InterlockedExchange(&Rx->State, 0);

        Adapter->RxNext = (Adapter->RxNext + 1) % RTW88_RX_URB_COUNT;
    }

    return Frames;
}

/* ------------------------------------------------------------------ */
/*  Bring-up                                                           */
/* ------------------------------------------------------------------ */

static NTSTATUS
RTW88UsbGetDescriptor(
    _In_ PRTW88_ADAPTER Adapter,
    _In_ UCHAR Type,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG Returned)
{
    struct _URB_CONTROL_DESCRIPTOR_REQUEST Urb;
    NTSTATUS Status;

    RtlZeroMemory(&Urb, sizeof(Urb));
    UsbBuildGetDescriptorRequest((PURB)&Urb, sizeof(Urb), Type, 0, 0,
                                 Buffer, NULL, Length, NULL);
    Status = RTW88UsbSubmitSync(Adapter, (PURB)&Urb, 2000);
    *Returned = NT_SUCCESS(Status) ? Urb.TransferBufferLength : 0;
    return Status;
}

static NDIS_STATUS
RTW88UsbSelectConfiguration(_In_ PRTW88_ADAPTER Adapter)
{
    PUSB_CONFIGURATION_DESCRIPTOR Config = Adapter->ConfigDescriptor;
    PUSB_INTERFACE_DESCRIPTOR Interface;
    USBD_INTERFACE_LIST_ENTRY List[2];
    PUSBD_INTERFACE_INFORMATION Info;
    PURB Urb;
    NTSTATUS Status;
    ULONG i;

    Interface = USBD_ParseConfigurationDescriptorEx(Config, Config, 0, 0, -1, -1, -1);
    if (Interface == NULL)
    {
        DPRINT1("rtw88: no interface 0 in the configuration descriptor\n");
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    RtlZeroMemory(List, sizeof(List));
    List[0].InterfaceDescriptor = Interface;

    Urb = USBD_CreateConfigurationRequestEx(Config, List);
    if (Urb == NULL)
        return NDIS_STATUS_RESOURCES;

    for (i = 0; i < List[0].Interface->NumberOfPipes; ++i)
        List[0].Interface->Pipes[i].MaximumTransferSize = RTW88_RX_BUFFER_SIZE;

    Status = RTW88UsbSubmitSync(Adapter, Urb, 5000);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("rtw88: select-configuration failed: 0x%08lx usbd 0x%08lx\n",
                Status, Urb->UrbHeader.Status);
        ExFreePool(Urb);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Adapter->ConfigHandle = Urb->UrbSelectConfiguration.ConfigurationHandle;
    Info = List[0].Interface;

    /* rtw_usb_parse(): one bulk in, up to four bulk out in descriptor
     * order (which is what the queue-to-pipe table indexes), and an
     * interrupt in that rtw88 never reads. */
    Adapter->BulkOutCount = 0;
    for (i = 0; i < Info->NumberOfPipes; ++i)
    {
        PUSBD_PIPE_INFORMATION Pipe = &Info->Pipes[i];
        BOOLEAN In = USB_ENDPOINT_DIRECTION_IN(Pipe->EndpointAddress);

        DPRINT1("rtw88: pipe %lu: ep 0x%02x %s max %u\n", i, Pipe->EndpointAddress,
                Pipe->PipeType == UsbdPipeTypeBulk ? "bulk" :
                Pipe->PipeType == UsbdPipeTypeInterrupt ? "interrupt" : "other",
                Pipe->MaximumPacketSize);

        if (Pipe->PipeType != UsbdPipeTypeBulk)
            continue;
        if (In)
        {
            if (Adapter->BulkInPipe == NULL)
            {
                Adapter->BulkInPipe = Pipe->PipeHandle;
                Adapter->BulkInMaxPacket = Pipe->MaximumPacketSize;
            }
        }
        else if (Adapter->BulkOutCount < RTW88_MAX_BULK_OUT)
        {
            Adapter->BulkOutPipe[Adapter->BulkOutCount] = Pipe->PipeHandle;
            Adapter->BulkOutMaxPacket[Adapter->BulkOutCount] = Pipe->MaximumPacketSize;
            Adapter->BulkOutAddress[Adapter->BulkOutCount] = Pipe->EndpointAddress;
            Adapter->BulkOutCount++;
        }
    }

    ExFreePool(Urb);

    if (Adapter->BulkInPipe == NULL || Adapter->BulkOutCount == 0)
    {
        DPRINT1("rtw88: interface lacks bulk pipes (in %p, out %lu)\n",
                Adapter->BulkInPipe, Adapter->BulkOutCount);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Adapter->UsbSpeed = (Adapter->BulkOutMaxPacket[0] >= 1024) ?
                        RTW88_USB_SPEED_SUPER : RTW88_USB_SPEED_HIGH;
    if (Adapter->BulkOutMaxPacket[0] < 512)
        DPRINT1("rtw88: WARNING: bulk max packet %u: full-speed port? This "
                "adapter needs USB 2.0 high speed\n", Adapter->BulkOutMaxPacket[0]);

    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
RTW88UsbInitialize(_In_ PRTW88_ADAPTER Adapter)
{
    USB_DEVICE_DESCRIPTOR Device;
    USB_CONFIGURATION_DESCRIPTOR Short;
    ULONG Returned, i;
    NTSTATUS Status;
    NDIS_STATUS NdisStatus;

    NdisMGetDeviceProperty(Adapter->MiniportAdapterHandle,
                           &Adapter->PhysicalDeviceObject,
                           &Adapter->FunctionalDeviceObject,
                           &Adapter->NextDeviceObject,
                           NULL, NULL);
    if (Adapter->NextDeviceObject == NULL)
    {
        DPRINT1("rtw88: no lower device object\n");
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    KeInitializeEvent(&Adapter->RegLockEvent, SynchronizationEvent, TRUE);
    KeInitializeEvent(&Adapter->RxIdleEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&Adapter->TxIdleEvent, NotificationEvent, TRUE);
    InitializeSListHead(&Adapter->TxFreeList);
    KeInitializeSpinLock(&Adapter->TxFreeLock);

    Adapter->RegBuffer = ExAllocatePoolWithTag(NonPagedPool, 256, RTW88_TAG);
    if (Adapter->RegBuffer == NULL)
        return NDIS_STATUS_RESOURCES;

    Status = RTW88UsbGetDescriptor(Adapter, USB_DEVICE_DESCRIPTOR_TYPE,
                                   &Device, sizeof(Device), &Returned);
    if (!NT_SUCCESS(Status) || Returned < sizeof(Device))
    {
        DPRINT1("rtw88: cannot read the device descriptor: 0x%08lx\n", Status);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    Adapter->VendorId = Device.idVendor;
    Adapter->ProductId = Device.idProduct;
    Adapter->BcdDevice = Device.bcdDevice;

    Status = RTW88UsbGetDescriptor(Adapter, USB_CONFIGURATION_DESCRIPTOR_TYPE,
                                   &Short, sizeof(Short), &Returned);
    if (!NT_SUCCESS(Status) || Returned < sizeof(Short) ||
        Short.wTotalLength < sizeof(Short))
    {
        DPRINT1("rtw88: cannot read the configuration descriptor: 0x%08lx\n", Status);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Adapter->ConfigDescriptor = ExAllocatePoolWithTag(NonPagedPool, Short.wTotalLength,
                                                      RTW88_TAG);
    if (Adapter->ConfigDescriptor == NULL)
        return NDIS_STATUS_RESOURCES;
    Status = RTW88UsbGetDescriptor(Adapter, USB_CONFIGURATION_DESCRIPTOR_TYPE,
                                   Adapter->ConfigDescriptor, Short.wTotalLength,
                                   &Returned);
    if (!NT_SUCCESS(Status) || Returned < Short.wTotalLength)
    {
        DPRINT1("rtw88: short configuration descriptor (%lu of %u)\n",
                Returned, Short.wTotalLength);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    NdisStatus = RTW88UsbSelectConfiguration(Adapter);
    if (NdisStatus != NDIS_STATUS_SUCCESS)
        return NdisStatus;

    DPRINT1("rtw88: USB %04x:%04x rev %04x, bulk-in max %u, %lu bulk-out pipe(s) "
            "(eps %02x %02x %02x %02x), %s speed\n",
            Adapter->VendorId, Adapter->ProductId, Adapter->BcdDevice,
            Adapter->BulkInMaxPacket, Adapter->BulkOutCount,
            Adapter->BulkOutAddress[0], Adapter->BulkOutAddress[1],
            Adapter->BulkOutAddress[2], Adapter->BulkOutAddress[3],
            Adapter->UsbSpeed == RTW88_USB_SPEED_SUPER ? "super" : "high");

    /* Receive buffers and transmit contexts, IRPs preallocated so neither
     * path allocates once running. */
    for (i = 0; i < RTW88_RX_URB_COUNT; ++i)
    {
        PRTW88_RX_URB Rx = &Adapter->RxUrbs[i];

        Rx->Adapter = Adapter;
        Rx->Irp = IoAllocateIrp(Adapter->NextDeviceObject->StackSize, FALSE);
        Rx->Urb = ExAllocatePoolWithTag(NonPagedPool,
                                        sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                        RTW88_TAG);
        Rx->Buffer = ExAllocatePoolWithTag(NonPagedPool, RTW88_RX_BUFFER_SIZE, RTW88_TAG);
        if (!Rx->Irp || !Rx->Urb || !Rx->Buffer)
            return NDIS_STATUS_RESOURCES;
    }

    for (i = 0; i < RTW88_TX_CONTEXT_COUNT; ++i)
    {
        PRTW88_TX_CONTEXT Tx = &Adapter->TxContexts[i];

        Tx->Adapter = Adapter;
        Tx->Irp = IoAllocateIrp(Adapter->NextDeviceObject->StackSize, FALSE);
        Tx->Urb = ExAllocatePoolWithTag(NonPagedPool,
                                        sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                        RTW88_TAG);
        Tx->Buffer = ExAllocatePoolWithTag(NonPagedPool, RTW88_TX_BUFFER_SIZE, RTW88_TAG);
        if (!Tx->Irp || !Tx->Urb || !Tx->Buffer)
            return NDIS_STATUS_RESOURCES;
        RTW88UsbFreeTx(Adapter, Tx);
    }

    return NDIS_STATUS_SUCCESS;
}

VOID
RTW88UsbShutdown(_In_ PRTW88_ADAPTER Adapter)
{
    ULONG i;

    RTW88UsbStopReceive(Adapter);
    if (Adapter->NextDeviceObject != NULL)
        RTW88UsbWaitTxIdle(Adapter);

    for (i = 0; i < RTW88_RX_URB_COUNT; ++i)
    {
        PRTW88_RX_URB Rx = &Adapter->RxUrbs[i];
        if (Rx->Irp) IoFreeIrp(Rx->Irp);
        if (Rx->Urb) ExFreePoolWithTag(Rx->Urb, RTW88_TAG);
        if (Rx->Buffer) ExFreePoolWithTag(Rx->Buffer, RTW88_TAG);
        RtlZeroMemory(Rx, sizeof(*Rx));
    }
    for (i = 0; i < RTW88_TX_CONTEXT_COUNT; ++i)
    {
        PRTW88_TX_CONTEXT Tx = &Adapter->TxContexts[i];
        if (Tx->Irp) IoFreeIrp(Tx->Irp);
        if (Tx->Urb) ExFreePoolWithTag(Tx->Urb, RTW88_TAG);
        if (Tx->Buffer) ExFreePoolWithTag(Tx->Buffer, RTW88_TAG);
        RtlZeroMemory(Tx, sizeof(*Tx));
    }
    if (Adapter->ConfigDescriptor)
        ExFreePoolWithTag(Adapter->ConfigDescriptor, RTW88_TAG);
    Adapter->ConfigDescriptor = NULL;
    if (Adapter->RegBuffer)
        ExFreePoolWithTag(Adapter->RegBuffer, RTW88_TAG);
    Adapter->RegBuffer = NULL;
}
