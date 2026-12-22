/*
 * PROJECT:     ReactOS Bluetooth USB transport
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Atheros AR3012 USB RAM patch and radio configuration
 *
 * Protocol and device IDs from Linux drivers/bluetooth/ath3k.c
 * (Copyright 2008-2009 Atheros Communications Inc., GPL-2.0-or-later).
 */

#ifndef AR3012_HOST_TEST
#include "bthusb.h"

#define NDEBUG
#include <debug.h>
#endif

#define AR3012_DOWNLOAD        0x01
#define AR3012_GET_STATE       0x05
#define AR3012_NORMAL_MODE     0x07
#define AR3012_GET_VERSION     0x09
#define AR3012_SWITCH_PID      0x0a
#define AR3012_MODE_MASK       0x3f
#define AR3012_NORMAL          0x0e
#define AR3012_CONFIGURED      0x40
#define AR3012_PATCHED         0x80

#define AR3012_HEADER_SIZE     20
#define AR3012_VERSION_SIZE    20
#define AR3012_PATCH           4
#define AR3012_CONFIG          2
#define AR3012_MAX_FILE        (512 * 1024)
#define AR3012_DIRECTORY       L"\\SystemRoot\\System32\\drivers\\ar3k\\"

BOOLEAN
BthUsbIsAr3012(USHORT Vendor, USHORT Product, USHORT Revision)
{
    static const struct { USHORT Vendor, Product; } Ids[] =
    {
        {0x0489, 0xe036}, {0x0489, 0xe03c}, {0x0489, 0xe04d}, {0x0489, 0xe04e},
        {0x0489, 0xe056}, {0x0489, 0xe057}, {0x0489, 0xe05f}, {0x0489, 0xe076},
        {0x0489, 0xe078}, {0x0489, 0xe095}, {0x04c5, 0x1330}, {0x04ca, 0x3004},
        {0x04ca, 0x3005}, {0x04ca, 0x3006}, {0x04ca, 0x3007}, {0x04ca, 0x3008},
        {0x04ca, 0x300b}, {0x04ca, 0x300d}, {0x04ca, 0x300f}, {0x04ca, 0x3010},
        {0x04ca, 0x3014}, {0x04ca, 0x3018}, {0x0930, 0x0219}, {0x0930, 0x021c},
        {0x0930, 0x0220}, {0x0930, 0x0227}, {0x0b05, 0x17d0}, {0x0cf3, 0x0036},
        {0x0cf3, 0x3004}, {0x0cf3, 0x3008}, {0x0cf3, 0x311d}, {0x0cf3, 0x311e},
        {0x0cf3, 0x311f}, {0x0cf3, 0x3121}, {0x0cf3, 0x817a}, {0x0cf3, 0x817b},
        {0x0cf3, 0xe003}, {0x0cf3, 0xe004}, {0x0cf3, 0xe005}, {0x0cf3, 0xe006},
        {0x13d3, 0x3362}, {0x13d3, 0x3375}, {0x13d3, 0x3393}, {0x13d3, 0x3395},
        {0x13d3, 0x3402}, {0x13d3, 0x3408}, {0x13d3, 0x3423}, {0x13d3, 0x3432},
        {0x13d3, 0x3472}, {0x13d3, 0x3474}, {0x13d3, 0x3487}, {0x13d3, 0x3490}
    };
    ULONG Index;

    /* After the PID switch the new instance must go straight to HCI. */
    if (Revision > 1)
        return FALSE;
    for (Index = 0; Index < RTL_NUMBER_OF(Ids); Index++)
    {
        if (Vendor == Ids[Index].Vendor && Product == Ids[Index].Product)
            return TRUE;
    }
    return FALSE;
}

#ifndef AR3012_HOST_TEST
/* Request zero denotes the bulk data phase. All other transfers are
 * device-recipient vendor requests on the default control pipe. */
static NTSTATUS
Ar3012Transfer(PBTHUSB_DEVICE Dev, UCHAR Request, PUCHAR Buffer, ULONG Length)
{
    WDF_MEMORY_DESCRIPTOR Argument;
    WDF_REQUEST_SEND_OPTIONS Options;
    URB Urb;
    NTSTATUS Status;
    ULONG Actual;

    RtlZeroMemory(&Urb, sizeof(Urb));
    if (Request)
    {
        ULONG Flags = (Request == AR3012_GET_STATE || Request == AR3012_GET_VERSION)
                      ? USBD_TRANSFER_DIRECTION_IN : USBD_TRANSFER_DIRECTION_OUT;

        UsbBuildVendorRequest(&Urb, URB_FUNCTION_VENDOR_DEVICE, sizeof(struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST),
                              Flags, 0, Request, 0, 0, Buffer, NULL, Length, NULL);
    }
    else
    {
        UsbBuildInterruptOrBulkTransferRequest(&Urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                                               Dev->Ar3012Pipe, Buffer, NULL, Length,
                                               USBD_TRANSFER_DIRECTION_OUT, NULL);
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&Argument, &Urb, sizeof(Urb));
    WDF_REQUEST_SEND_OPTIONS_INIT(&Options, 0);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&Options, WDF_REL_TIMEOUT_IN_SEC(3));
    Status = WdfIoTargetSendInternalIoctlOthersSynchronously(WdfDeviceGetIoTarget(Dev->Device),
                                                            NULL, IOCTL_INTERNAL_USB_SUBMIT_URB,
                                                            &Argument, NULL, NULL, &Options, NULL);
    if (Urb.UrbHeader.Status == USBD_STATUS_DEVICE_GONE)
        return STATUS_DEVICE_NOT_CONNECTED;
    if (!NT_SUCCESS(Status))
        return Status;
    Actual = Request ? Urb.UrbControlVendorClassRequest.TransferBufferLength :
                       Urb.UrbBulkOrInterruptTransfer.TransferBufferLength;
    if (!USBD_SUCCESS(Urb.UrbHeader.Status) || Actual != Length)
        return STATUS_DEVICE_DATA_ERROR;
    return STATUS_SUCCESS;
}
#endif

static ULONG
Ar3012Read32(const UCHAR *Data)
{
    return Data[0] | ((ULONG)Data[1] << 8) | ((ULONG)Data[2] << 16) | ((ULONG)Data[3] << 24);
}

static BOOLEAN
Ar3012ValidImage(const UCHAR *Data, ULONG Size, ULONG Type, ULONG Rom, ULONG Build)
{
    if (Size <= AR3012_HEADER_SIZE || Ar3012Read32(Data + 8) != Size - AR3012_HEADER_SIZE ||
        Ar3012Read32(Data + 16) != Type)
    {
        return FALSE;
    }

    /* Only the patch has a trailer. The configuration is selected by clock. */
    if (Type == AR3012_PATCH)
    {
        return Size >= AR3012_HEADER_SIZE + 8 &&
               Ar3012Read32(Data + Size - 8) == Rom &&
               Ar3012Read32(Data + Size - 4) > Build;
    }
    return Type == AR3012_CONFIG;
}

static NTSTATUS
Ar3012Download(PBTHUSB_DEVICE Dev, PUCHAR Buffer, const UCHAR *Data, ULONG Size)
{
    NTSTATUS Status;
    ULONG Offset, Count;

    RtlCopyMemory(Buffer, Data, AR3012_HEADER_SIZE);
    Status = Ar3012Transfer(Dev, AR3012_DOWNLOAD, Buffer, AR3012_HEADER_SIZE);
    if (!NT_SUCCESS(Status))
        return Status;

    for (Offset = AR3012_HEADER_SIZE; Offset < Size; Offset += Count)
    {
        Count = min(Size - Offset, BTHUSB_AR3012_BLOCK_SIZE);
        RtlCopyMemory(Buffer, Data + Offset, Count);
        /* Some hosts need a gap between DFU transfers. */
        KeStallExecutionProcessor(50);
        Status = Ar3012Transfer(Dev, 0, Buffer, Count);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
Ar3012Initialize(PBTHUSB_DEVICE Dev, PUCHAR Buffer)
{
    static const ULONG Clocks[] = {26, 40, 19};
    UCHAR State, Clock;
    ULONG Rom, Build, PatchSize = 0, ConfigSize = 0;
    PUCHAR Patch = NULL, Config = NULL;
    WCHAR Name[96];
    NTSTATUS Status;

    Status = Ar3012Transfer(Dev, AR3012_GET_STATE, Buffer, 1);
    if (!NT_SUCCESS(Status))
        goto NoDownload;
    State = Buffer[0];
    if (State == (AR3012_PATCHED | AR3012_CONFIGURED | AR3012_NORMAL))
        return STATUS_SUCCESS;

    Status = Ar3012Transfer(Dev, AR3012_GET_VERSION, Buffer, AR3012_VERSION_SIZE);
    if (!NT_SUCCESS(Status))
        goto NoDownload;
    Rom = Ar3012Read32(Buffer);
    Build = Ar3012Read32(Buffer + 4);
    Clock = Buffer[12];
    DPRINT1("BTHUSB: AR3012 ROM 0x%08lx build %lu clock index %u state 0x%02x\n",
            Rom, Build, Clock, State);
    if (Clock >= RTL_NUMBER_OF(Clocks))
    {
        Status = STATUS_NOT_SUPPORTED;
        goto NoDownload;
    }

    /* Acquire and check the whole set before the first write. The ROM can
     * already run HCI on machines with no optional firmware on the CD. */
    if (!(State & AR3012_PATCHED))
    {
        Status = RtlStringCbPrintfW(Name, sizeof(Name), AR3012_DIRECTORY L"AthrBT_0x%08lx.dfu", Rom);
        if (!NT_SUCCESS(Status))
            goto NoDownload;
        Status = BthUsbReadFirmware(Name, AR3012_MAX_FILE, &Patch, &PatchSize);
        if (!NT_SUCCESS(Status))
            goto NoDownload;
        if (!Ar3012ValidImage(Patch, PatchSize, AR3012_PATCH, Rom, Build))
        {
            Status = STATUS_INVALID_IMAGE_FORMAT;
            goto NoDownload;
        }
    }

    Status = RtlStringCbPrintfW(Name, sizeof(Name), AR3012_DIRECTORY L"ramps_0x%08lx_%lu.dfu",
                               Rom, Clocks[Clock]);
    if (!NT_SUCCESS(Status))
        goto NoDownload;
    Status = BthUsbReadFirmware(Name, AR3012_MAX_FILE, &Config, &ConfigSize);
    if (!NT_SUCCESS(Status))
        goto NoDownload;
    if (!Ar3012ValidImage(Config, ConfigSize, AR3012_CONFIG, Rom, Build))
    {
        Status = STATUS_INVALID_IMAGE_FORMAT;
        goto NoDownload;
    }

    /* Once a download starts, never send HCI to a partially programmed ROM. */
    if (Patch)
    {
        Status = Ar3012Download(Dev, Buffer, Patch, PatchSize);
        if (!NT_SUCCESS(Status))
            goto Done;
        Status = Ar3012Transfer(Dev, AR3012_GET_STATE, Buffer, 1);
        if (!NT_SUCCESS(Status))
            goto Done;
        if (!(Buffer[0] & AR3012_PATCHED))
        {
            Status = STATUS_DEVICE_DATA_ERROR;
            goto Done;
        }
    }

    Status = Ar3012Download(Dev, Buffer, Config, ConfigSize);
    if (!NT_SUCCESS(Status))
        goto Done;
    Status = Ar3012Transfer(Dev, AR3012_GET_STATE, Buffer, 1);
    if (!NT_SUCCESS(Status))
        goto Done;
    if ((Buffer[0] & AR3012_MODE_MASK) != AR3012_NORMAL)
    {
        Status = Ar3012Transfer(Dev, AR3012_NORMAL_MODE, NULL, 0);
        if (!NT_SUCCESS(Status))
            goto Done;
    }

    Status = Ar3012Transfer(Dev, AR3012_SWITCH_PID, NULL, 0);
    /* The old PDO can disappear before the status stage completes. */
    if (NT_SUCCESS(Status) || Status == STATUS_DEVICE_NOT_CONNECTED || Status == STATUS_NO_SUCH_DEVICE)
    {
        Dev->Ar3012Reenumerating = TRUE;
        DPRINT1("BTHUSB: AR3012 firmware loaded, waiting for USB re-enumeration\n");
        Status = STATUS_SUCCESS;
    }
    goto Done;

NoDownload:
    if (Status != STATUS_DEVICE_NOT_CONNECTED && Status != STATUS_NO_SUCH_DEVICE &&
        Status != STATUS_CANCELLED && Status != STATUS_IO_TIMEOUT)
    {
        DPRINT1("BTHUSB: AR3012 firmware unavailable (0x%08lx), trying existing HCI\n", Status);
        Status = STATUS_SUCCESS;
    }
Done:
    if (Config)
        ExFreePoolWithTag(Config, BTHUSB_TAG);
    if (Patch)
        ExFreePoolWithTag(Patch, BTHUSB_TAG);
    if (!NT_SUCCESS(Status))
        DPRINT1("BTHUSB: AR3012 initialization failed 0x%08lx\n", Status);
    return Status;
}

NTSTATUS
BthUsbAr3012Initialize(PBTHUSB_DEVICE Dev)
{
    PUCHAR Buffer;
    NTSTATUS Status;

    PAGED_CODE();
    if (Dev->Ar3012Reenumerating)
        return STATUS_SUCCESS;

    Buffer = ExAllocatePoolWithTag(NonPagedPool, BTHUSB_AR3012_BLOCK_SIZE, BTHUSB_TAG);
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = Ar3012Initialize(Dev, Buffer);
    ExFreePoolWithTag(Buffer, BTHUSB_TAG);
    return Status;
}
