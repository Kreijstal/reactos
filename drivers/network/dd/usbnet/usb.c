/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     USB transport: configuration choice, control transfers, the
 *              bulk-in and status readers and the bulk-out writer
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * ndis.sys is the function driver of the USB device; every transfer here
 * is a URB sent with IOCTL_INTERNAL_USB_SUBMIT_URB to the device object
 * below it (the hub's PDO, or usbccgp's for one function of a composite
 * device).
 *
 * The configuration is chosen as Linux chooses it.  A chip with a vendor
 * driver (r8152, ax88179_178a) gets the configuration whose first interface
 * is vendor-specific, which is what r8152's cfgselector does for an RTL8153
 * that also offers CDC-ECM.  Anything else gets its CDC-NCM configuration,
 * or else its CDC-ECM one; a configuration holding only RNDIS is never
 * chosen (usb_choose_configuration() steers away from it the same way), so
 * a Linux gadget that offers RNDIS first and ECM second, as QEMU's usb-net
 * does, runs as ECM.
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

#define USBNET_CTRL_TIMEOUT_MS      5000    /* USB_CTRL_GET_TIMEOUT */
#define USBNET_CTRL_BUFFER_SIZE     4096

#define USB_CLASS_COMM              0x02
#define USB_CLASS_CDC_DATA          0x0a
#define USB_CLASS_VENDOR_SPEC       0xff
#define USB_CDC_SUBCLASS_ETHERNET   0x06
#define USB_CDC_SUBCLASS_NCM        0x0d

/* ------------------------------------------------------------------ */
/*  Synchronous URBs                                                   */
/* ------------------------------------------------------------------ */

static NTSTATUS NTAPI
UsbNetSyncComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS
UsbNetSubmitSync(_In_ PUSBNET_ADAPTER Adapter, _In_ PURB Urb, _In_ ULONG TimeoutMs)
{
    PIO_STACK_LOCATION Stack;
    LARGE_INTEGER Timeout;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    if (Adapter->Flags & USBNET_STATE_REMOVED)
        return STATUS_DEVICE_REMOVED;

    Irp = IoAllocateIrp(Adapter->NextDeviceObject->StackSize, FALSE);
    if (Irp == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    Stack->Parameters.Others.Argument1 = Urb;
    IoSetCompletionRoutine(Irp, UsbNetSyncComplete, &Event, TRUE, TRUE, TRUE);

    IoCallDriver(Adapter->NextDeviceObject, Irp);

    /* Cancel and drain before the caller's URB and buffer go away. */
    Timeout.QuadPart = -10000LL * (LONGLONG)TimeoutMs;
    if (KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, &Timeout) ==
        STATUS_TIMEOUT)
    {
        IoCancelIrp(Irp);
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
    }

    Status = Irp->IoStatus.Status;
    if (NT_SUCCESS(Status) && !USBD_SUCCESS(Urb->UrbHeader.Status))
        Status = STATUS_UNSUCCESSFUL;
    IoFreeIrp(Irp);

    /* Like -ENODEV in Linux: the adapter was pulled, and nothing more is
     * sent to it; unbind and stop skip their register writes. */
    if (Status == STATUS_NO_SUCH_DEVICE || Status == STATUS_DEVICE_NOT_CONNECTED ||
        Status == STATUS_DEVICE_REMOVED || Urb->UrbHeader.Status == USBD_STATUS_DEVICE_GONE)
    {
        if (!(InterlockedOr(&Adapter->Flags, USBNET_STATE_REMOVED) & USBNET_STATE_REMOVED))
            DPRINT1("usbnet: the adapter is gone (0x%08lx usbd 0x%08lx)\n", Status,
                    Urb->UrbHeader.Status);
        Status = STATUS_DEVICE_REMOVED;
    }
    return Status;
}

/* ------------------------------------------------------------------ */
/*  Control transfers                                                  */
/* ------------------------------------------------------------------ */

/*
 * usb_control_msg() on the default pipe, for vendor and class requests.
 * PASSIVE_LEVEL only.  Returns the bytes moved in *Transferred.
 */
NTSTATUS
UsbNetControl(
    _In_ PUSBNET_ADAPTER Adapter,
    _In_ UCHAR RequestType,
    _In_ UCHAR Request,
    _In_ USHORT Value,
    _In_ USHORT Index,
    _Inout_updates_bytes_opt_(Length) PVOID Data,
    _In_ USHORT Length,
    _Out_opt_ PULONG Transferred)
{
    struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST Urb;
    BOOLEAN In = (RequestType & 0x80) != 0;
    UCHAR Type = (RequestType >> 5) & 3;
    UCHAR Recipient = RequestType & 0x1f;
    USHORT Function;
    NTSTATUS Status;

    if (Transferred)
        *Transferred = 0;
    if (Length > USBNET_CTRL_BUFFER_SIZE || (Length && Data == NULL))
        return STATUS_INVALID_PARAMETER;

    if (Type == 2)      /* vendor */
    {
        Function = Recipient == 1 ? URB_FUNCTION_VENDOR_INTERFACE :
                   Recipient == 2 ? URB_FUNCTION_VENDOR_ENDPOINT :
                                    URB_FUNCTION_VENDOR_DEVICE;
    }
    else if (Type == 1) /* class */
    {
        Function = Recipient == 1 ? URB_FUNCTION_CLASS_INTERFACE :
                   Recipient == 2 ? URB_FUNCTION_CLASS_ENDPOINT :
                                    URB_FUNCTION_CLASS_DEVICE;
    }
    else
    {
        return STATUS_INVALID_PARAMETER;
    }

    KeWaitForSingleObject(&Adapter->CtrlLock, Executive, KernelMode, FALSE, NULL);

    if (!In && Length)
        RtlCopyMemory(Adapter->CtrlBuffer, Data, Length);

    RtlZeroMemory(&Urb, sizeof(Urb));
    UsbBuildVendorRequest((PURB)&Urb,
                          Function,
                          sizeof(Urb),
                          (In ? USBD_TRANSFER_DIRECTION_IN : USBD_TRANSFER_DIRECTION_OUT) |
                          USBD_SHORT_TRANSFER_OK,
                          0,
                          Request,
                          Value,
                          Index,
                          Length ? Adapter->CtrlBuffer : NULL,
                          NULL,
                          Length,
                          NULL);

    Status = UsbNetSubmitSync(Adapter, (PURB)&Urb, USBNET_CTRL_TIMEOUT_MS);
    if (NT_SUCCESS(Status))
    {
        ULONG Done = min((ULONG)Length, Urb.TransferBufferLength);

        if (In && Done)
            RtlCopyMemory(Data, Adapter->CtrlBuffer, Done);
        if (Transferred)
            *Transferred = Done;
    }

    KeSetEvent(&Adapter->CtrlLock, IO_NO_INCREMENT, FALSE);

    if (!NT_SUCCESS(Status) && Status != STATUS_DEVICE_REMOVED &&
        Adapter->CtrlErrors++ < 16)
    {
        DPRINT1("usbnet: control %02x/%02x value %04x index %04x len %u failed: "
                "0x%08lx usbd 0x%08lx\n", RequestType, Request, Value, Index,
                Length, Status, Urb.Hdr.Status);
    }
    return Status;
}

NTSTATUS
UsbNetGetDescriptor(
    _In_ PUSBNET_ADAPTER Adapter,
    _In_ UCHAR Type,
    _In_ UCHAR Index,
    _In_ USHORT LanguageId,
    _Out_writes_bytes_(Length) PVOID Buffer,
    _In_ ULONG Length,
    _Out_ PULONG Returned)
{
    struct _URB_CONTROL_DESCRIPTOR_REQUEST Urb;
    PVOID Bounce;
    NTSTATUS Status;

    *Returned = 0;
    Bounce = ExAllocatePoolWithTag(NonPagedPool, Length, USBNET_TAG);
    if (Bounce == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    RtlZeroMemory(&Urb, sizeof(Urb));
    UsbBuildGetDescriptorRequest((PURB)&Urb, sizeof(Urb), Type, Index, LanguageId,
                                 Bounce, NULL, Length, NULL);
    Status = UsbNetSubmitSync(Adapter, (PURB)&Urb, USBNET_CTRL_TIMEOUT_MS);
    if (NT_SUCCESS(Status))
    {
        *Returned = min(Length, Urb.TransferBufferLength);
        RtlCopyMemory(Buffer, Bounce, *Returned);
    }
    ExFreePoolWithTag(Bounce, USBNET_TAG);
    return Status;
}

NTSTATUS
UsbNetResetPipe(_In_ PUSBNET_ADAPTER Adapter, _In_ USBD_PIPE_HANDLE Pipe)
{
    struct _URB_PIPE_REQUEST Urb;

    RtlZeroMemory(&Urb, sizeof(Urb));
    Urb.Hdr.Length = sizeof(Urb);
    Urb.Hdr.Function = URB_FUNCTION_SYNC_RESET_PIPE_AND_CLEAR_STALL;
    Urb.PipeHandle = Pipe;
    return UsbNetSubmitSync(Adapter, (PURB)&Urb, USBNET_CTRL_TIMEOUT_MS);
}

/* ------------------------------------------------------------------ */
/*  Configuration                                                      */
/* ------------------------------------------------------------------ */

static VOID
UsbNetTakePipes(
    _In_ PUSBNET_ADAPTER Adapter,
    _In_ PUSBD_INTERFACE_INFORMATION Info,
    _In_ BOOLEAN Interrupt,
    _In_ BOOLEAN Bulk)
{
    ULONG i;

    for (i = 0; i < Info->NumberOfPipes; ++i)
    {
        PUSBD_PIPE_INFORMATION Pipe = &Info->Pipes[i];
        BOOLEAN In = USB_ENDPOINT_DIRECTION_IN(Pipe->EndpointAddress);

        DPRINT1("usbnet: interface %u alt %u pipe %lu: ep 0x%02x %s max %u\n",
                Info->InterfaceNumber, Info->AlternateSetting, i,
                Pipe->EndpointAddress,
                Pipe->PipeType == UsbdPipeTypeBulk ? "bulk" :
                Pipe->PipeType == UsbdPipeTypeInterrupt ? "interrupt" : "other",
                Pipe->MaximumPacketSize);

        if (Pipe->MaximumPacketSize == 0)
            continue;

        if (Interrupt && Pipe->PipeType == UsbdPipeTypeInterrupt && In &&
            Adapter->InterruptPipe == NULL)
        {
            Adapter->InterruptPipe = Pipe->PipeHandle;
            Adapter->InterruptMaxPacket = Pipe->MaximumPacketSize;
            Adapter->InterruptAddress = Pipe->EndpointAddress;
        }
        else if (Bulk && Pipe->PipeType == UsbdPipeTypeBulk)
        {
            /* usbnet_get_endpoints(): the first bulk pipe of each
             * direction. */
            if (In && Adapter->BulkInPipe == NULL)
            {
                Adapter->BulkInPipe = Pipe->PipeHandle;
                Adapter->BulkInMaxPacket = Pipe->MaximumPacketSize;
                Adapter->BulkInAddress = Pipe->EndpointAddress;
                Adapter->HighSpeedOrBetter = Pipe->MaximumPacketSize >= 512;
                Adapter->SuperSpeed = Pipe->MaximumPacketSize >= 1024;
            }
            else if (!In && Adapter->BulkOutPipe == NULL)
            {
                Adapter->BulkOutPipe = Pipe->PipeHandle;
                Adapter->BulkOutMaxPacket = Pipe->MaximumPacketSize;
                Adapter->BulkOutAddress = Pipe->EndpointAddress;
            }
        }
    }
}

/*
 * The first interface descriptor (alternate setting 0) of each interface,
 * in descriptor order.
 */
static PUSB_INTERFACE_DESCRIPTOR
UsbNetNextInterface(
    _In_ PUSB_CONFIGURATION_DESCRIPTOR Config,
    _In_opt_ PUSB_INTERFACE_DESCRIPTOR After)
{
    PVOID Start = After ? (PVOID)((PUCHAR)After + After->bLength) : (PVOID)Config;

    return USBD_ParseConfigurationDescriptorEx(Config, Start, -1, 0, -1, -1, -1);
}

/* Score one configuration for this device; see the comment at the top. */
static ULONG
UsbNetScoreConfiguration(
    _In_ PUSB_CONFIGURATION_DESCRIPTOR Config,
    _In_opt_ PCUSBNET_DRIVER_INFO Vendor,
    _Out_ PCUSBNET_DRIVER_INFO *Info,
    _Out_ PUSB_INTERFACE_DESCRIPTOR *Primary)
{
    PUSB_INTERFACE_DESCRIPTOR Interface, First;
    PUSB_INTERFACE_DESCRIPTOR Ecm = NULL, Ncm = NULL;

    *Info = NULL;
    *Primary = NULL;

    First = UsbNetNextInterface(Config, NULL);
    if (First == NULL)
        return 0;

    if (Vendor != NULL && First->bInterfaceClass == USB_CLASS_VENDOR_SPEC)
    {
        *Info = Vendor;
        *Primary = First;
        return 3;
    }

    for (Interface = First; Interface != NULL;
         Interface = UsbNetNextInterface(Config, Interface))
    {
        if (Interface->bInterfaceClass != USB_CLASS_COMM)
            continue;
        if (Interface->bInterfaceSubClass == USB_CDC_SUBCLASS_NCM && Ncm == NULL)
            Ncm = Interface;
        else if (Interface->bInterfaceSubClass == USB_CDC_SUBCLASS_ETHERNET && Ecm == NULL)
            Ecm = Interface;
    }

    if (Ncm != NULL)
    {
        *Info = &UsbNetCdcNcmInfo;
        *Primary = Ncm;
        return 2;
    }
    if (Ecm != NULL)
    {
        *Info = &UsbNetCdcEcmInfo;
        *Primary = Ecm;
        return 1;
    }
    return 0;
}

static NTSTATUS
UsbNetReadConfiguration(
    _In_ PUSBNET_ADAPTER Adapter,
    _In_ UCHAR Index,
    _Out_ PUSB_CONFIGURATION_DESCRIPTOR *Config)
{
    USB_CONFIGURATION_DESCRIPTOR Short;
    PUSB_CONFIGURATION_DESCRIPTOR Full;
    ULONG Returned;
    NTSTATUS Status;

    *Config = NULL;
    Status = UsbNetGetDescriptor(Adapter, USB_CONFIGURATION_DESCRIPTOR_TYPE, Index, 0,
                                 &Short, sizeof(Short), &Returned);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Returned < sizeof(Short) || Short.wTotalLength < sizeof(Short))
        return STATUS_DEVICE_DATA_ERROR;

    Full = ExAllocatePoolWithTag(NonPagedPool, Short.wTotalLength, USBNET_TAG);
    if (Full == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    Status = UsbNetGetDescriptor(Adapter, USB_CONFIGURATION_DESCRIPTOR_TYPE, Index, 0,
                                 Full, Short.wTotalLength, &Returned);
    if (NT_SUCCESS(Status) && Returned < Short.wTotalLength)
        Status = STATUS_DEVICE_DATA_ERROR;
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Full, USBNET_TAG);
        return Status;
    }

    *Config = Full;
    return STATUS_SUCCESS;
}

/* SELECT_CONFIGURATION with alternate setting 0 of every interface. */
static NDIS_STATUS
UsbNetSelectConfiguration(_In_ PUSBNET_ADAPTER Adapter)
{
    PUSB_CONFIGURATION_DESCRIPTOR Config = Adapter->ConfigDescriptor;
    PUSBD_INTERFACE_LIST_ENTRY List;
    PUSB_INTERFACE_DESCRIPTOR Interface;
    ULONG Count = 0, i, j;
    NTSTATUS Status;
    PURB Urb;

    for (Interface = UsbNetNextInterface(Config, NULL); Interface != NULL;
         Interface = UsbNetNextInterface(Config, Interface))
        Count++;
    if (Count == 0)
        return NDIS_STATUS_ADAPTER_NOT_FOUND;

    List = ExAllocatePoolWithTag(NonPagedPool, (Count + 1) * sizeof(*List), USBNET_TAG);
    if (List == NULL)
        return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(List, (Count + 1) * sizeof(*List));

    for (i = 0, Interface = UsbNetNextInterface(Config, NULL); Interface != NULL;
         Interface = UsbNetNextInterface(Config, Interface))
        List[i++].InterfaceDescriptor = Interface;

    Urb = USBD_CreateConfigurationRequestEx(Config, List);
    if (Urb == NULL)
    {
        ExFreePoolWithTag(List, USBNET_TAG);
        return NDIS_STATUS_RESOURCES;
    }

    for (i = 0; i < Count; ++i)
        for (j = 0; j < List[i].Interface->NumberOfPipes; ++j)
            List[i].Interface->Pipes[j].MaximumTransferSize = USBNET_RX_URB_MAX_SIZE;

    Status = UsbNetSubmitSync(Adapter, Urb, USBNET_CTRL_TIMEOUT_MS);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("usbnet: SELECT_CONFIGURATION %u failed: 0x%08lx usbd 0x%08lx\n",
                Config->bConfigurationValue, Status, Urb->UrbHeader.Status);
        ExFreePool(Urb);
        ExFreePoolWithTag(List, USBNET_TAG);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Adapter->ConfigHandle = Urb->UrbSelectConfiguration.ConfigurationHandle;

    /* The status endpoint lives on the control interface (vendor or CDC
     * communication); vendor chips have their bulk pipes there too. */
    for (i = 0; i < Count; ++i)
    {
        PUSBD_INTERFACE_INFORMATION Info = List[i].Interface;

        if (Info->InterfaceNumber == Adapter->ControlInterface)
            UsbNetTakePipes(Adapter, Info, TRUE, Adapter->CdcCommDescriptor == NULL);
    }

    ExFreePool(Urb);
    ExFreePoolWithTag(List, USBNET_TAG);
    return NDIS_STATUS_SUCCESS;
}

/* usb_set_interface(): SELECT_INTERFACE, then the new pipes. */
NTSTATUS
UsbNetSelectAlternate(
    _In_ PUSBNET_ADAPTER Adapter,
    _In_ UCHAR InterfaceNumber,
    _In_ UCHAR AlternateSetting)
{
    PUSB_INTERFACE_DESCRIPTOR Descriptor;
    PUSBD_INTERFACE_INFORMATION Info;
    ULONG Size, i;
    NTSTATUS Status;
    PURB Urb;

    Descriptor = USBD_ParseConfigurationDescriptorEx(Adapter->ConfigDescriptor,
                                                     Adapter->ConfigDescriptor,
                                                     InterfaceNumber, AlternateSetting,
                                                     -1, -1, -1);
    if (Descriptor == NULL)
        return STATUS_NOT_FOUND;

    Size = GET_SELECT_INTERFACE_REQUEST_SIZE(max(Descriptor->bNumEndpoints, 1));
    Urb = ExAllocatePoolWithTag(NonPagedPool, Size, USBNET_TAG);
    if (Urb == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Urb, Size);

    UsbBuildSelectInterfaceRequest(Urb, (USHORT)Size, Adapter->ConfigHandle,
                                   InterfaceNumber, AlternateSetting);
    Info = &Urb->UrbSelectInterface.Interface;
    Info->Length = GET_USBD_INTERFACE_SIZE(Descriptor->bNumEndpoints);
    Info->InterfaceNumber = InterfaceNumber;
    Info->AlternateSetting = AlternateSetting;
    Info->NumberOfPipes = Descriptor->bNumEndpoints;
    for (i = 0; i < Descriptor->bNumEndpoints; ++i)
        Info->Pipes[i].MaximumTransferSize = USBNET_RX_URB_MAX_SIZE;

    Status = UsbNetSubmitSync(Adapter, Urb, USBNET_CTRL_TIMEOUT_MS);
    if (NT_SUCCESS(Status))
    {
        if (InterfaceNumber == Adapter->DataInterface)
        {
            Adapter->BulkInPipe = NULL;
            Adapter->BulkOutPipe = NULL;
        }
        UsbNetTakePipes(Adapter, Info, FALSE, TRUE);
    }
    else
    {
        DPRINT1("usbnet: SELECT_INTERFACE %u alt %u failed: 0x%08lx usbd 0x%08lx\n",
                InterfaceNumber, AlternateSetting, Status, Urb->UrbHeader.Status);
    }

    ExFreePoolWithTag(Urb, USBNET_TAG);
    return Status;
}

/*
 * Read the descriptors, choose the configuration and the minidriver for it,
 * and select it.  The minidriver's Bind does the rest.
 */
NDIS_STATUS
UsbNetUsbProbe(_In_ PUSBNET_ADAPTER Adapter)
{
    PUSB_DEVICE_DESCRIPTOR Device = &Adapter->DeviceDescriptor;
    PCUSBNET_DRIVER_INFO Vendor, BestInfo = NULL;
    PUSB_CONFIGURATION_DESCRIPTOR Best = NULL;
    PUSB_INTERFACE_DESCRIPTOR BestPrimary = NULL;
    ULONG BestScore = 0, Returned;
    NTSTATUS Status;
    UCHAR Index;

    Status = UsbNetGetDescriptor(Adapter, USB_DEVICE_DESCRIPTOR_TYPE, 0, 0,
                                 Device, sizeof(*Device), &Returned);
    if (!NT_SUCCESS(Status) || Returned < sizeof(*Device))
    {
        DPRINT1("usbnet: cannot read the device descriptor: 0x%08lx\n", Status);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Vendor = UsbNetMatchVendor(Device->idVendor, Device->idProduct);
    DPRINT1("usbnet: USB %04x:%04x rev %04x, USB %x.%02x, class %02x, %u configuration(s)%s%s\n",
            Device->idVendor, Device->idProduct, Device->bcdDevice,
            Device->bcdUSB >> 8, Device->bcdUSB & 0xff, Device->bDeviceClass,
            Device->bNumConfigurations, Vendor ? ", vendor driver " : "",
            Vendor ? Vendor->Name : "");

    for (Index = 0; Index < max(Device->bNumConfigurations, 1); ++Index)
    {
        PUSB_CONFIGURATION_DESCRIPTOR Config;
        PCUSBNET_DRIVER_INFO Info;
        PUSB_INTERFACE_DESCRIPTOR Primary;
        ULONG Score;

        Status = UsbNetReadConfiguration(Adapter, Index, &Config);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("usbnet: configuration index %u unreadable: 0x%08lx\n", Index, Status);
            continue;
        }

        Score = UsbNetScoreConfiguration(Config, Vendor, &Info, &Primary);
        DPRINT1("usbnet: configuration %u (value %u, %u interface(s)): %s\n",
                Index, Config->bConfigurationValue, Config->bNumInterfaces,
                Info ? Info->Name : "nothing usable");

        if (Score > BestScore)
        {
            if (Best)
                ExFreePoolWithTag(Best, USBNET_TAG);
            Best = Config;
            BestScore = Score;
            BestInfo = Info;
            BestPrimary = Primary;
        }
        else
        {
            ExFreePoolWithTag(Config, USBNET_TAG);
        }
    }

    if (Best == NULL)
    {
        DPRINT1("usbnet: no vendor, CDC-NCM or CDC-ECM configuration; not ours\n");
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Adapter->ConfigDescriptor = Best;
    Adapter->Info = BestInfo;
    Adapter->ControlInterface = BestPrimary->bInterfaceNumber;
    Adapter->CdcCommDescriptor = (BestInfo == &UsbNetCdcEcmInfo ||
                                  BestInfo == &UsbNetCdcNcmInfo) ? BestPrimary : NULL;

    DPRINT1("usbnet: using configuration %u, interface %u, %s\n",
            Best->bConfigurationValue, Adapter->ControlInterface, BestInfo->Name);

    return UsbNetSelectConfiguration(Adapter);
}

/* ------------------------------------------------------------------ */
/*  Bulk-in and status readers                                         */
/* ------------------------------------------------------------------ */

static VOID UsbNetSubmitRx(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_RX_URB Rx);
static VOID UsbNetSubmitIntr(_In_ PUSBNET_ADAPTER Adapter);
static VOID UsbNetIssueIntr(_In_ PUSBNET_ADAPTER Adapter);

static BOOLEAN
UsbNetIoAllowed(_In_ PUSBNET_ADAPTER Adapter)
{
    return !(Adapter->Flags & (USBNET_STATE_HALTING | USBNET_STATE_REMOVED));
}

static BOOLEAN
UsbNetIsFatal(_In_ NTSTATUS Status)
{
    return Status == STATUS_CANCELLED || Status == STATUS_DEVICE_REMOVED ||
           Status == STATUS_NO_SUCH_DEVICE || Status == STATUS_DEVICE_NOT_CONNECTED;
}

static NTSTATUS NTAPI
UsbNetRxComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    PUSBNET_RX_URB Rx = (PUSBNET_RX_URB)Context;
    PUSBNET_ADAPTER Adapter = Rx->Adapter;
    NTSTATUS Status = Irp->IoStatus.Status;
    ULONG Length = Rx->Urb->UrbBulkOrInterruptTransfer.TransferBufferLength;
    BOOLEAN Resubmit;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (NT_SUCCESS(Status) && !USBD_SUCCESS(Rx->Urb->UrbHeader.Status))
        Status = STATUS_UNSUCCESSFUL;

    if (NT_SUCCESS(Status))
    {
        if (Length > 0)
            UsbNetProcessRx(Adapter, Rx->Buffer, Length);
    }
    else if (!UsbNetIsFatal(Status))
    {
        UsbNetRxError(Adapter);
        if (Adapter->CtrlErrors++ < 16)
            DPRINT1("usbnet: bulk-in failed: 0x%08lx usbd 0x%08lx\n",
                    Status, Rx->Urb->UrbHeader.Status);
    }

    /* A failed transfer is retried from the worker, after a pause and a
     * clear-halt (usbnet's EVENT_RX_HALT), so a dead pipe cannot spin. */
    Resubmit = Adapter->RxRunning && UsbNetIoAllowed(Adapter) && NT_SUCCESS(Status);
    if (!NT_SUCCESS(Status) && !UsbNetIsFatal(Status) && Adapter->RxRunning)
        UsbNetDeferEvent(Adapter, USBNET_EVENT_RX_RESUBMIT);

    InterlockedExchange(&Rx->Submitted, 0);
    if (Resubmit)
        UsbNetSubmitRx(Adapter, Rx);

    if (InterlockedDecrement(&Adapter->RxOutstanding) == 0)
        KeSetEvent(&Adapter->RxIdleEvent, IO_NO_INCREMENT, FALSE);

    return STATUS_MORE_PROCESSING_REQUIRED;
}

static VOID
UsbNetSubmitRx(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_RX_URB Rx)
{
    PIO_STACK_LOCATION Stack;

    if (InterlockedCompareExchange(&Rx->Submitted, 1, 0) != 0)
        return;

    RtlZeroMemory(Rx->Urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER));
    UsbBuildInterruptOrBulkTransferRequest(Rx->Urb,
                                           sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                           Adapter->BulkInPipe,
                                           Rx->Buffer, NULL, Adapter->RxUrbSize,
                                           USBD_TRANSFER_DIRECTION_IN |
                                           USBD_SHORT_TRANSFER_OK, NULL);

    IoReuseIrp(Rx->Irp, STATUS_SUCCESS);
    Stack = IoGetNextIrpStackLocation(Rx->Irp);
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    Stack->Parameters.Others.Argument1 = Rx->Urb;
    IoSetCompletionRoutine(Rx->Irp, UsbNetRxComplete, Rx, TRUE, TRUE, TRUE);

    if (InterlockedIncrement(&Adapter->RxOutstanding) == 1)
        KeClearEvent(&Adapter->RxIdleEvent);
    IoCallDriver(Adapter->NextDeviceObject, Rx->Irp);
}

static NTSTATUS NTAPI
UsbNetIntrComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)Context;
    NTSTATUS Status = Irp->IoStatus.Status;
    ULONG Length = Adapter->IntrUrb->UrbBulkOrInterruptTransfer.TransferBufferLength;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (NT_SUCCESS(Status) && !USBD_SUCCESS(Adapter->IntrUrb->UrbHeader.Status))
        Status = STATUS_UNSUCCESSFUL;

    if (NT_SUCCESS(Status))
    {
        if (Length > 0 && Adapter->Info->Status != NULL)
            Adapter->Info->Status(Adapter, Adapter->IntrBuffer, Length);
    }
    else if (!UsbNetIsFatal(Status) && Adapter->IntrErrors++ < 8)
    {
        DPRINT1("usbnet: status endpoint failed: 0x%08lx usbd 0x%08lx\n",
                Status, Adapter->IntrUrb->UrbHeader.Status);
    }

    /* IntrSubmitted stays 1 across a resubmission, so UsbNetStopReaders
     * never sees the endpoint idle while its IRP is about to go back. */
    if (Adapter->IntrRunning && UsbNetIoAllowed(Adapter) && NT_SUCCESS(Status))
    {
        UsbNetIssueIntr(Adapter);
    }
    else
    {
        if (!NT_SUCCESS(Status) && !UsbNetIsFatal(Status) && Adapter->IntrRunning)
            UsbNetDeferEvent(Adapter, USBNET_EVENT_INTR_RESUBMIT);
        InterlockedExchange(&Adapter->IntrSubmitted, 0);
        KeSetEvent(&Adapter->IntrIdleEvent, IO_NO_INCREMENT, FALSE);
    }

    return STATUS_MORE_PROCESSING_REQUIRED;
}

static VOID
UsbNetIssueIntr(_In_ PUSBNET_ADAPTER Adapter)
{
    PIO_STACK_LOCATION Stack;
    ULONG Length;

    /* One packet, as usbnet's init_status() and r8152 (INTBUFSIZE 2) ask
     * for: a longer transfer would only complete at a short packet, and an
     * RTL8153 status report fills its 2-byte packet exactly. */
    Length = Adapter->InterruptMaxPacket ? Adapter->InterruptMaxPacket : 8;
    Length = min(Length, (ULONG)USBNET_INTR_BUFFER_SIZE);

    RtlZeroMemory(Adapter->IntrUrb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER));
    UsbBuildInterruptOrBulkTransferRequest(Adapter->IntrUrb,
                                           sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                           Adapter->InterruptPipe,
                                           Adapter->IntrBuffer, NULL, Length,
                                           USBD_TRANSFER_DIRECTION_IN |
                                           USBD_SHORT_TRANSFER_OK, NULL);

    IoReuseIrp(Adapter->IntrIrp, STATUS_SUCCESS);
    Stack = IoGetNextIrpStackLocation(Adapter->IntrIrp);
    Stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    Stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    Stack->Parameters.Others.Argument1 = Adapter->IntrUrb;
    IoSetCompletionRoutine(Adapter->IntrIrp, UsbNetIntrComplete, Adapter, TRUE, TRUE, TRUE);

    KeClearEvent(&Adapter->IntrIdleEvent);
    IoCallDriver(Adapter->NextDeviceObject, Adapter->IntrIrp);
}

static VOID
UsbNetSubmitIntr(_In_ PUSBNET_ADAPTER Adapter)
{
    if (InterlockedCompareExchange(&Adapter->IntrSubmitted, 1, 0) == 0)
        UsbNetIssueIntr(Adapter);
}

VOID
UsbNetStartBulkIn(_In_ PUSBNET_ADAPTER Adapter)
{
    ULONG i;

    if (Adapter->BulkInPipe == NULL || Adapter->RxRunning || !UsbNetIoAllowed(Adapter))
        return;

    Adapter->RxRunning = TRUE;
    for (i = 0; i < USBNET_RX_URB_COUNT; ++i)
        UsbNetSubmitRx(Adapter, &Adapter->RxUrbs[i]);
    DPRINT1("usbnet: bulk-in reader started (%u x %lu bytes)\n",
            USBNET_RX_URB_COUNT, Adapter->RxUrbSize);
}

/*
 * Cancel until nothing is outstanding: a completion that had already
 * decided to resubmit when RxRunning went FALSE puts its IRP back after
 * the first round of cancels, so one round is not enough.
 */
VOID
UsbNetStopBulkIn(_In_ PUSBNET_ADAPTER Adapter)
{
    LARGE_INTEGER Timeout;
    ULONG i;

    if (!Adapter->RxRunning && Adapter->RxOutstanding == 0)
        return;

    Adapter->RxRunning = FALSE;
    Timeout.QuadPart = -10000LL * 50;
    while (Adapter->RxOutstanding > 0)
    {
        for (i = 0; i < USBNET_RX_URB_COUNT; ++i)
            if (Adapter->RxUrbs[i].Irp != NULL && Adapter->RxUrbs[i].Submitted)
                IoCancelIrp(Adapter->RxUrbs[i].Irp);
        KeWaitForSingleObject(&Adapter->RxIdleEvent, Executive, KernelMode, FALSE, &Timeout);
    }
}

/* usbnet_open()'s URB part: the status endpoint, then the bulk-in queue. */
VOID
UsbNetStartReaders(_In_ PUSBNET_ADAPTER Adapter)
{
    if (Adapter->InterruptPipe != NULL && !Adapter->IntrRunning && UsbNetIoAllowed(Adapter))
    {
        Adapter->IntrRunning = TRUE;
        Adapter->IntrErrors = 0;
        UsbNetSubmitIntr(Adapter);
        DPRINT1("usbnet: status endpoint polled\n");
    }

    UsbNetStartBulkIn(Adapter);
}

/*
 * The worker's half of a failed read: clear a halted pipe and put the
 * idle transfers back.  PASSIVE_LEVEL.
 */
VOID
UsbNetRecoverReaders(_In_ PUSBNET_ADAPTER Adapter, _In_ BOOLEAN Rx, _In_ BOOLEAN Intr)
{
    ULONG i;

    UsbNetSleep(50);
    if (!UsbNetIoAllowed(Adapter))
        return;

    if (Rx && Adapter->RxRunning)
    {
        if (Adapter->RxOutstanding == 0)
            UsbNetResetPipe(Adapter, Adapter->BulkInPipe);
        for (i = 0; i < USBNET_RX_URB_COUNT && Adapter->RxRunning; ++i)
            UsbNetSubmitRx(Adapter, &Adapter->RxUrbs[i]);
    }

    if (Intr && Adapter->IntrRunning && !Adapter->IntrSubmitted)
    {
        UsbNetResetPipe(Adapter, Adapter->InterruptPipe);
        if (Adapter->IntrRunning)
            UsbNetSubmitIntr(Adapter);
    }
}

VOID
UsbNetStopReaders(_In_ PUSBNET_ADAPTER Adapter)
{
    LARGE_INTEGER Timeout;

    UsbNetStopBulkIn(Adapter);

    if (Adapter->IntrRunning || Adapter->IntrSubmitted)
    {
        Adapter->IntrRunning = FALSE;
        Timeout.QuadPart = -10000LL * 50;
        while (Adapter->IntrSubmitted)
        {
            if (Adapter->IntrIrp != NULL)
                IoCancelIrp(Adapter->IntrIrp);
            KeWaitForSingleObject(&Adapter->IntrIdleEvent, Executive, KernelMode, FALSE,
                                  &Timeout);
        }
    }
}

/* ------------------------------------------------------------------ */
/*  Bulk-out                                                           */
/* ------------------------------------------------------------------ */

PUSBNET_TX_CONTEXT
UsbNetAllocateTx(_In_ PUSBNET_ADAPTER Adapter)
{
    PSLIST_ENTRY Entry = ExInterlockedPopEntrySList(&Adapter->TxFreeList,
                                                    &Adapter->TxFreeLock);

    return Entry ? CONTAINING_RECORD(Entry, USBNET_TX_CONTEXT, Link) : NULL;
}

VOID
UsbNetFreeTx(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_TX_CONTEXT Tx)
{
    Tx->Nbl = NULL;
    ExInterlockedPushEntrySList(&Adapter->TxFreeList, &Tx->Link, &Adapter->TxFreeLock);
}

static VOID
UsbNetBuildTxUrb(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_TX_CONTEXT Tx, _In_ BOOLEAN Zlp)
{
    PIO_STACK_LOCATION Stack;

    RtlZeroMemory(Tx->Urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER));
    UsbBuildInterruptOrBulkTransferRequest(Tx->Urb,
                                           sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                           Adapter->BulkOutPipe,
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
UsbNetTxIrpComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context)
{
    PUSBNET_TX_CONTEXT Tx = (PUSBNET_TX_CONTEXT)Context;
    PUSBNET_ADAPTER Adapter = Tx->Adapter;
    BOOLEAN Success = NT_SUCCESS(Irp->IoStatus.Status) &&
                      USBD_SUCCESS(Tx->Urb->UrbHeader.Status);

    UNREFERENCED_PARAMETER(DeviceObject);

    if (Success && Tx->NeedZlp && !Tx->ZlpPhase && UsbNetIoAllowed(Adapter))
    {
        /* The second half of URB_ZERO_PACKET. */
        Tx->ZlpPhase = TRUE;
        UsbNetBuildTxUrb(Adapter, Tx, TRUE);
        IoSetCompletionRoutine(Tx->Irp, UsbNetTxIrpComplete, Tx, TRUE, TRUE, TRUE);
        IoCallDriver(Adapter->NextDeviceObject, Tx->Irp);
        return STATUS_MORE_PROCESSING_REQUIRED;
    }

    if (!Success && !UsbNetIsFatal(Irp->IoStatus.Status) && Adapter->CtrlErrors++ < 16)
        DPRINT1("usbnet: bulk-out of %lu bytes failed: 0x%08lx usbd 0x%08lx\n",
                Tx->Length, Irp->IoStatus.Status, Tx->Urb->UrbHeader.Status);

    UsbNetTxComplete(Adapter, Tx, Success);

    if (InterlockedDecrement(&Adapter->TxPending) == 0)
        KeSetEvent(&Adapter->TxIdleEvent, IO_NO_INCREMENT, FALSE);

    return STATUS_MORE_PROCESSING_REQUIRED;
}

/*
 * usbnet_start_xmit()'s tail.  A transfer that is a whole number of
 * max-size packets would not end on the bus: the minidriver says whether
 * that is fixed with a zero-length packet or with one pad byte (the
 * default, which is what usbnet does for most devices), or whether its
 * framing makes it moot.
 */
NDIS_STATUS
UsbNetSubmitTx(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_TX_CONTEXT Tx)
{
    USHORT MaxPacket = Adapter->BulkOutMaxPacket;
    ULONG Flags = Adapter->Info->Flags;

    if (!UsbNetIoAllowed(Adapter))
        return NDIS_STATUS_FAILURE;

    Tx->NeedZlp = FALSE;
    Tx->ZlpPhase = FALSE;
    if (MaxPacket != 0 && (Tx->Length % MaxPacket) == 0 && !(Flags & USBNET_FLAG_NO_TX_PAD))
    {
        if ((Flags & USBNET_FLAG_SEND_ZLP) || Tx->Length >= USBNET_TX_BUFFER_SIZE)
            Tx->NeedZlp = TRUE;
        else
            Tx->Buffer[Tx->Length++] = 0;
    }

    UsbNetBuildTxUrb(Adapter, Tx, FALSE);
    IoSetCompletionRoutine(Tx->Irp, UsbNetTxIrpComplete, Tx, TRUE, TRUE, TRUE);

    if (InterlockedIncrement(&Adapter->TxPending) == 1)
        KeClearEvent(&Adapter->TxIdleEvent);

    IoCallDriver(Adapter->NextDeviceObject, Tx->Irp);
    return NDIS_STATUS_SUCCESS;
}

VOID
UsbNetWaitTxIdle(_In_ PUSBNET_ADAPTER Adapter)
{
    LARGE_INTEGER Timeout;
    ULONG i;

    Timeout.QuadPart = -10000LL * 2000;
    if (KeWaitForSingleObject(&Adapter->TxIdleEvent, Executive, KernelMode,
                              FALSE, &Timeout) == STATUS_TIMEOUT)
    {
        DPRINT1("usbnet: %ld transmits still pending; cancelling\n", Adapter->TxPending);
        for (i = 0; i < USBNET_TX_CONTEXT_COUNT; ++i)
            if (Adapter->TxContexts[i].Irp != NULL)
                IoCancelIrp(Adapter->TxContexts[i].Irp);
        KeWaitForSingleObject(&Adapter->TxIdleEvent, Executive, KernelMode, FALSE, NULL);
    }
}

/* ------------------------------------------------------------------ */
/*  Allocation                                                         */
/* ------------------------------------------------------------------ */

NDIS_STATUS
UsbNetUsbAllocate(_In_ PUSBNET_ADAPTER Adapter)
{
    CCHAR StackSize = Adapter->NextDeviceObject->StackSize;
    ULONG i;

    if (Adapter->RxUrbSize == 0 || Adapter->RxUrbSize > USBNET_RX_URB_MAX_SIZE)
        Adapter->RxUrbSize = 2048;

    for (i = 0; i < USBNET_RX_URB_COUNT; ++i)
    {
        PUSBNET_RX_URB Rx = &Adapter->RxUrbs[i];

        Rx->Adapter = Adapter;
        Rx->Irp = IoAllocateIrp(StackSize, FALSE);
        Rx->Urb = ExAllocatePoolWithTag(NonPagedPool,
                                        sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                        USBNET_TAG);
        Rx->Buffer = ExAllocatePoolWithTag(NonPagedPool, Adapter->RxUrbSize, USBNET_TAG);
        if (!Rx->Irp || !Rx->Urb || !Rx->Buffer)
            return NDIS_STATUS_RESOURCES;
    }

    for (i = 0; i < USBNET_TX_CONTEXT_COUNT; ++i)
    {
        PUSBNET_TX_CONTEXT Tx = &Adapter->TxContexts[i];

        Tx->Adapter = Adapter;
        Tx->Irp = IoAllocateIrp(StackSize, FALSE);
        Tx->Urb = ExAllocatePoolWithTag(NonPagedPool,
                                        sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                        USBNET_TAG);
        /* One spare byte for the pad usbnet appends. */
        Tx->Buffer = ExAllocatePoolWithTag(NonPagedPool, USBNET_TX_BUFFER_SIZE + 1,
                                           USBNET_TAG);
        if (!Tx->Irp || !Tx->Urb || !Tx->Buffer)
            return NDIS_STATUS_RESOURCES;
        UsbNetFreeTx(Adapter, Tx);
    }

    if (Adapter->InterruptPipe != NULL)
    {
        Adapter->IntrIrp = IoAllocateIrp(StackSize, FALSE);
        Adapter->IntrUrb = ExAllocatePoolWithTag(NonPagedPool,
                                                 sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                                 USBNET_TAG);
        Adapter->IntrBuffer = ExAllocatePoolWithTag(NonPagedPool, USBNET_INTR_BUFFER_SIZE,
                                                    USBNET_TAG);
        if (!Adapter->IntrIrp || !Adapter->IntrUrb || !Adapter->IntrBuffer)
            return NDIS_STATUS_RESOURCES;
    }

    return NDIS_STATUS_SUCCESS;
}

/* Early allocations: before the probe, which needs the control buffer. */
static VOID
UsbNetFreeIrpAndPool(PIRP *Irp, PVOID *Urb, PVOID *Buffer)
{
    if (*Irp) IoFreeIrp(*Irp);
    if (*Urb) ExFreePoolWithTag(*Urb, USBNET_TAG);
    if (*Buffer) ExFreePoolWithTag(*Buffer, USBNET_TAG);
    *Irp = NULL;
    *Urb = NULL;
    *Buffer = NULL;
}

VOID
UsbNetUsbFree(_In_ PUSBNET_ADAPTER Adapter)
{
    ULONG i;

    for (i = 0; i < USBNET_RX_URB_COUNT; ++i)
    {
        PUSBNET_RX_URB Rx = &Adapter->RxUrbs[i];
        UsbNetFreeIrpAndPool(&Rx->Irp, (PVOID *)&Rx->Urb, (PVOID *)&Rx->Buffer);
    }
    for (i = 0; i < USBNET_TX_CONTEXT_COUNT; ++i)
    {
        PUSBNET_TX_CONTEXT Tx = &Adapter->TxContexts[i];
        UsbNetFreeIrpAndPool(&Tx->Irp, (PVOID *)&Tx->Urb, (PVOID *)&Tx->Buffer);
    }
    UsbNetFreeIrpAndPool(&Adapter->IntrIrp, (PVOID *)&Adapter->IntrUrb,
                         (PVOID *)&Adapter->IntrBuffer);

    if (Adapter->ConfigDescriptor)
        ExFreePoolWithTag(Adapter->ConfigDescriptor, USBNET_TAG);
    Adapter->ConfigDescriptor = NULL;
    if (Adapter->CtrlBuffer)
        ExFreePoolWithTag(Adapter->CtrlBuffer, USBNET_TAG);
    Adapter->CtrlBuffer = NULL;
}

/* Exported for init.c: the bounce buffer and its lock. */
NDIS_STATUS
UsbNetUsbEarlyInit(_In_ PUSBNET_ADAPTER Adapter)
{
    KeInitializeEvent(&Adapter->CtrlLock, SynchronizationEvent, TRUE);
    KeInitializeEvent(&Adapter->RxIdleEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&Adapter->TxIdleEvent, NotificationEvent, TRUE);
    KeInitializeEvent(&Adapter->IntrIdleEvent, NotificationEvent, TRUE);
    InitializeSListHead(&Adapter->TxFreeList);
    KeInitializeSpinLock(&Adapter->TxFreeLock);

    Adapter->CtrlBuffer = ExAllocatePoolWithTag(NonPagedPool, USBNET_CTRL_BUFFER_SIZE,
                                                USBNET_TAG);
    return Adapter->CtrlBuffer ? NDIS_STATUS_SUCCESS : NDIS_STATUS_RESOURCES;
}
