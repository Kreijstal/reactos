/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     CDC-ECM and CDC-NCM class devices
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Written from the USB CDC 1.2 ECM and NCM 1.0 specifications, following
 * what Linux's cdc_ether and cdc_ncm do with them:
 *
 *   - the communication interface carries the functional descriptors
 *     (Union: which interface is the data interface; Ethernet Networking:
 *     the MAC address string and the maximum segment size; NCM: the
 *     network capabilities) and the notification endpoint;
 *   - the data interface has no endpoints in alternate setting 0 and its
 *     bulk pair in alternate setting 1, which is selected once the
 *     function is set up;
 *   - SET_ETHERNET_PACKET_FILTER carries directed + broadcast always,
 *     all-multicast if any multicast is wanted, promiscuous if asked
 *     (usbnet_cdc_update_filter);
 *   - NETWORK_CONNECTION and CONNECTION_SPEED_CHANGE notifications give
 *     the link (usbnet_cdc_status).
 *
 * ECM moves one Ethernet frame per bulk transfer.  NCM wraps frames in
 * NTBs; this driver puts one datagram in each NTB it sends and accepts
 * any number in each one it receives, 16-bit format only (NTB32 is never
 * selected, as Linux does not by default).
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

#define USB_CDC_CS_INTERFACE                0x24
#define USB_CDC_HEADER_TYPE                 0x00
#define USB_CDC_UNION_TYPE                  0x06
#define USB_CDC_ETHERNET_TYPE               0x0f
#define USB_CDC_NCM_TYPE                    0x1a

#define USB_CDC_SET_ETHERNET_PACKET_FILTER  0x43
#define USB_CDC_GET_NTB_PARAMETERS          0x80
#define USB_CDC_SET_NTB_FORMAT              0x84
#define USB_CDC_SET_NTB_INPUT_SIZE          0x86
#define USB_CDC_SET_CRC_MODE                0x8a

#define USB_CDC_PACKET_TYPE_PROMISCUOUS     0x01
#define USB_CDC_PACKET_TYPE_ALL_MULTICAST   0x02
#define USB_CDC_PACKET_TYPE_DIRECTED        0x04
#define USB_CDC_PACKET_TYPE_BROADCAST       0x08

#define USB_CDC_NOTIFY_NETWORK_CONNECTION   0x00
#define USB_CDC_NOTIFY_SPEED_CHANGE         0x2a

#define USB_CDC_NCM_NCAP_CRC_MODE           0x10
#define USB_CDC_NCM_NTB32_SUPPORTED         0x02
#define USB_CDC_NCM_NTB16_FORMAT            0x00
#define USB_CDC_NCM_CRC_NOT_APPENDED        0x00
#define USB_CDC_NCM_NTB_MIN_IN_SIZE         2048
#define USB_CDC_NCM_NTB_MIN_OUT_SIZE        2048

#define USB_CDC_NCM_NTH16_SIGN              0x484D434E  /* "NCMH" */
#define USB_CDC_NCM_NDP16_NOCRC_SIGN        0x304D434E  /* "NCM0" */
#define USB_CDC_NCM_NDP16_CRC_SIGN          0x314D434E  /* "NCM1" */
#define USB_CDC_NCM_NTH16_LEN               12
#define USB_CDC_NCM_NDP16_LEN               8           /* without entries */

/* Most datagrams taken from one received NTB (CDC_NCM_DPT_DATAGRAMS_MAX
 * is 40 in Linux; a received NTB is not limited by it, this just stops
 * a malformed one from looping). */
#define CDC_NCM_RX_DATAGRAMS_MAX            256

typedef struct _CDC_PRIVATE
{
    UCHAR   DataInterface;
    UCHAR   MacStringIndex;
    USHORT  MaxSegmentSize;
    UCHAR   NcmCapabilities;
    BOOLEAN IsNcm;
    USHORT  LastFilter;
    BOOLEAN FilterValid;

    /* NCM, from GET_NTB_PARAMETERS */
    ULONG   NtbInMaxSize;
    ULONG   NtbOutMaxSize;
    USHORT  NdpOutDivisor;
    USHORT  NdpOutRemainder;
    USHORT  NdpOutAlignment;
    USHORT  TxSequence;
    ULONG   RxBadNtbLogged;
} CDC_PRIVATE, *PCDC_PRIVATE;

#define CDC_PRIV(Adapter) ((PCDC_PRIVATE)(Adapter)->DriverPrivate)

/* ------------------------------------------------------------------ */
/*  Descriptors                                                        */
/* ------------------------------------------------------------------ */

/* The class-specific descriptors after the communication interface. */
static VOID
CdcParseFunctional(_In_ PUSBNET_ADAPTER Adapter, _Inout_ PCDC_PRIVATE Cdc)
{
    PUSB_CONFIGURATION_DESCRIPTOR Config = Adapter->ConfigDescriptor;
    PUCHAR End = (PUCHAR)Config + Config->wTotalLength;
    PUCHAR p = (PUCHAR)Adapter->CdcCommDescriptor;
    BOOLEAN HaveUnion = FALSE;

    p += p[0];
    while (p + 2 <= End && p[0] >= 2 && p + p[0] <= End &&
           p[1] != USB_INTERFACE_DESCRIPTOR_TYPE)
    {
        if (p[1] == USB_CDC_CS_INTERFACE && p[0] >= 3)
        {
            switch (p[2])
            {
                case USB_CDC_UNION_TYPE:
                    /* bMasterInterface0, bSlaveInterface0 */
                    if (p[0] >= 5 && !HaveUnion)
                    {
                        Cdc->DataInterface = p[4];
                        HaveUnion = TRUE;
                    }
                    break;
                case USB_CDC_ETHERNET_TYPE:
                    /* iMACAddress, bmEthernetStatistics, wMaxSegmentSize,
                     * wNumberMCFilters, bNumberPowerFilters */
                    if (p[0] >= 13)
                    {
                        Cdc->MacStringIndex = p[3];
                        Cdc->MaxSegmentSize = UsbNetGetLe16(p + 8);
                    }
                    break;
                case USB_CDC_NCM_TYPE:
                    /* bcdNcmVersion, bmNetworkCapabilities */
                    if (p[0] >= 6)
                        Cdc->NcmCapabilities = p[5];
                    break;
            }
        }
        p += p[0];
    }

    if (!HaveUnion)
    {
        /* Without a union descriptor the data interface is, by every
         * device seen in practice, the next one. */
        Cdc->DataInterface = Adapter->ControlInterface + 1;
        DPRINT1("usbnet: cdc: no union descriptor; data interface taken as %u\n",
                Cdc->DataInterface);
    }
}

static int
CdcHexDigit(WCHAR c)
{
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

/* usbnet_get_ethernet_addr(): twelve hex digits in a string descriptor. */
static NDIS_STATUS
CdcReadMac(_In_ PUSBNET_ADAPTER Adapter, _In_ UCHAR StringIndex)
{
    UCHAR Buffer[64];
    USHORT LanguageId = 0x0409;
    ULONG Returned, i;
    NTSTATUS Status;

    if (StringIndex == 0)
    {
        DPRINT1("usbnet: cdc: no iMACAddress\n");
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    /* The first language the device offers, as usb_string() uses. */
    Status = UsbNetGetDescriptor(Adapter, USB_STRING_DESCRIPTOR_TYPE, 0, 0,
                                 Buffer, sizeof(Buffer), &Returned);
    if (NT_SUCCESS(Status) && Returned >= 4)
        LanguageId = UsbNetGetLe16(Buffer + 2);

    Status = UsbNetGetDescriptor(Adapter, USB_STRING_DESCRIPTOR_TYPE, StringIndex,
                                 LanguageId, Buffer, sizeof(Buffer), &Returned);
    if (!NT_SUCCESS(Status) || Returned < 2 + 12 * 2 || Buffer[0] < 2 + 12 * 2)
    {
        DPRINT1("usbnet: cdc: MAC string %u unreadable: 0x%08lx, %lu bytes\n",
                StringIndex, Status, Returned);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    for (i = 0; i < USBNET_ETH_ALEN; ++i)
    {
        int Hi = CdcHexDigit(UsbNetGetLe16(Buffer + 2 + i * 4));
        int Lo = CdcHexDigit(UsbNetGetLe16(Buffer + 4 + i * 4));

        if (Hi < 0 || Lo < 0)
        {
            DPRINT1("usbnet: cdc: MAC string %u is not hex\n", StringIndex);
            return NDIS_STATUS_ADAPTER_NOT_FOUND;
        }
        Adapter->PermanentMacAddress[i] = (UCHAR)((Hi << 4) | Lo);
    }
    return NDIS_STATUS_SUCCESS;
}

/* The data interface's alternate setting with a bulk pair (setting 1 on
 * every conforming device). */
static LONG
CdcFindDataAlternate(_In_ PUSBNET_ADAPTER Adapter, _In_ UCHAR Interface)
{
    PUSB_CONFIGURATION_DESCRIPTOR Config = Adapter->ConfigDescriptor;
    LONG Alt;

    for (Alt = 0; Alt < 16; ++Alt)
    {
        PUSB_INTERFACE_DESCRIPTOR Desc;
        PUCHAR p, End = (PUCHAR)Config + Config->wTotalLength;
        ULONG BulkIn = 0, BulkOut = 0;

        Desc = USBD_ParseConfigurationDescriptorEx(Config, Config, Interface, Alt,
                                                   -1, -1, -1);
        if (Desc == NULL)
            continue;

        for (p = (PUCHAR)Desc + Desc->bLength;
             p + 2 <= End && p[0] >= 2 && p[1] != USB_INTERFACE_DESCRIPTOR_TYPE;
             p += p[0])
        {
            if (p[1] == USB_ENDPOINT_DESCRIPTOR_TYPE && p[0] >= 7 && (p[3] & 3) == 2)
            {
                if (p[2] & 0x80)
                    BulkIn++;
                else
                    BulkOut++;
            }
        }
        if (BulkIn && BulkOut)
            return Alt;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/*  Common                                                             */
/* ------------------------------------------------------------------ */

static NDIS_STATUS
CdcBindCommon(_In_ PUSBNET_ADAPTER Adapter, _In_ BOOLEAN Ncm)
{
    PCDC_PRIVATE Cdc;
    NDIS_STATUS Status;

    Cdc = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Cdc), USBNET_TAG);
    if (Cdc == NULL)
        return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(Cdc, sizeof(*Cdc));
    Cdc->IsNcm = Ncm;
    Adapter->DriverPrivate = Cdc;

    CdcParseFunctional(Adapter, Cdc);
    Adapter->DataInterface = Cdc->DataInterface;

    DPRINT1("usbnet: cdc-%s: control interface %u, data interface %u, "
            "max segment %u, NCM capabilities 0x%02x\n", Ncm ? "ncm" : "ecm",
            Adapter->ControlInterface, Cdc->DataInterface, Cdc->MaxSegmentSize,
            Cdc->NcmCapabilities);

    Status = CdcReadMac(Adapter, Cdc->MacStringIndex);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    if (Adapter->InterruptPipe == NULL)
        DPRINT1("usbnet: cdc: no notification endpoint; the link will be assumed up\n");

    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
CdcSelectData(_In_ PUSBNET_ADAPTER Adapter)
{
    LONG Alt = CdcFindDataAlternate(Adapter, Adapter->DataInterface);
    NTSTATUS Status;

    if (Alt < 0)
    {
        DPRINT1("usbnet: cdc: data interface %u has no bulk pair\n", Adapter->DataInterface);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Status = UsbNetSelectAlternate(Adapter, Adapter->DataInterface, (UCHAR)Alt);
    if (!NT_SUCCESS(Status))
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    return NDIS_STATUS_SUCCESS;
}

static VOID
CdcUnbind(_In_ PUSBNET_ADAPTER Adapter)
{
    if (Adapter->DriverPrivate)
        ExFreePoolWithTag(Adapter->DriverPrivate, USBNET_TAG);
    Adapter->DriverPrivate = NULL;
}

/* usbnet_cdc_update_filter() */
static VOID
CdcSetRxMode(_In_ PUSBNET_ADAPTER Adapter)
{
    PCDC_PRIVATE Cdc = CDC_PRIV(Adapter);
    ULONG Filter = Adapter->PacketFilter;
    USHORT CdcFilter = USB_CDC_PACKET_TYPE_DIRECTED | USB_CDC_PACKET_TYPE_BROADCAST;

    if (Filter & NDIS_PACKET_TYPE_PROMISCUOUS)
        CdcFilter |= USB_CDC_PACKET_TYPE_PROMISCUOUS;
    if ((Filter & NDIS_PACKET_TYPE_ALL_MULTICAST) ||
        ((Filter & NDIS_PACKET_TYPE_MULTICAST) && Adapter->MulticastCount))
        CdcFilter |= USB_CDC_PACKET_TYPE_ALL_MULTICAST;

    if (Cdc->FilterValid && Cdc->LastFilter == CdcFilter)
        return;

    if (NT_SUCCESS(UsbNetControl(Adapter, USBNET_REQ_CLASS_IF_OUT,
                                 USB_CDC_SET_ETHERNET_PACKET_FILTER, CdcFilter,
                                 Adapter->ControlInterface, NULL, 0, NULL)))
    {
        DPRINT1("usbnet: cdc: device packet filter 0x%02x\n", CdcFilter);
    }
    /* A device may refuse it (filtering is optional); the core filters
     * as well, so either way this is not retried. */
    Cdc->LastFilter = CdcFilter;
    Cdc->FilterValid = TRUE;
}

/* usbnet_cdc_status() */
static VOID
CdcStatus(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
          _In_ ULONG Length)
{
    ULONG64 Speed;

    if (Length < 8)
        return;

    switch (Data[1])
    {
        case USB_CDC_NOTIFY_NETWORK_CONNECTION:
            Speed = Adapter->LinkSpeed;
            if (Speed == 0)
                Speed = Adapter->SuperSpeed ? 5000000000ULL :
                        Adapter->HighSpeedOrBetter ? 480000000ULL : 12000000ULL;
            UsbNetLinkChange(Adapter, UsbNetGetLe16(Data + 2) != 0, Speed, TRUE);
            break;

        case USB_CDC_NOTIFY_SPEED_CHANGE:
            /* DLBitRate, ULBitRate */
            if (Length >= 16)
            {
                Speed = UsbNetGetLe32(Data + 8);
                if (Speed != 0)
                {
                    Adapter->LinkSpeed = Speed;
                    if (Adapter->LinkKnown && Adapter->LinkUp)
                        UsbNetLinkChange(Adapter, TRUE, Speed, TRUE);
                }
            }
            break;

        default:
            break;
    }
}

/* ------------------------------------------------------------------ */
/*  ECM                                                                */
/* ------------------------------------------------------------------ */

static NDIS_STATUS
EcmBind(_In_ PUSBNET_ADAPTER Adapter)
{
    NDIS_STATUS Status = CdcBindCommon(Adapter, FALSE);

    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    Status = CdcSelectData(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    /* One frame per transfer; a power of two that is a whole number of
     * packets at every speed, so a frame always ends on a short packet or
     * the device's zero-length one. */
    Adapter->RxUrbSize = 2048;
    Adapter->TxHeadroom = 0;
    return NDIS_STATUS_SUCCESS;
}

const USBNET_DRIVER_INFO UsbNetCdcEcmInfo =
{
    "CDC Ethernet (ECM)",
    USBNET_FLAG_LINK_INTR,
    EcmBind,
    CdcUnbind,
    NULL,
    NULL,
    CdcStatus,
    NULL,
    CdcSetRxMode,
    NULL,
    NULL,
};

/* ------------------------------------------------------------------ */
/*  NCM                                                                */
/* ------------------------------------------------------------------ */

/* cdc_ncm_init() and cdc_ncm_update_rxtx_max(), data interface at alt 0. */
static NDIS_STATUS
NcmSetup(_In_ PUSBNET_ADAPTER Adapter)
{
    PCDC_PRIVATE Cdc = CDC_PRIV(Adapter);
    UCHAR Params[28];
    ULONG Returned;
    USHORT Formats;
    NTSTATUS Status;
    ULONG RxMax;

    Status = UsbNetControl(Adapter, USBNET_REQ_CLASS_IF_IN, USB_CDC_GET_NTB_PARAMETERS,
                           0, Adapter->ControlInterface, Params, sizeof(Params),
                           &Returned);
    if (!NT_SUCCESS(Status) || Returned < sizeof(Params))
    {
        DPRINT1("usbnet: cdc-ncm: GET_NTB_PARAMETERS failed\n");
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    Formats = UsbNetGetLe16(Params + 2);
    Cdc->NtbInMaxSize = UsbNetGetLe32(Params + 4);
    Cdc->NtbOutMaxSize = UsbNetGetLe32(Params + 16);
    Cdc->NdpOutDivisor = UsbNetGetLe16(Params + 20);
    Cdc->NdpOutRemainder = UsbNetGetLe16(Params + 22);
    Cdc->NdpOutAlignment = UsbNetGetLe16(Params + 24);

    DPRINT1("usbnet: cdc-ncm: formats 0x%x, in max %lu, out max %lu, out divisor %u "
            "remainder %u alignment %u\n", Formats, Cdc->NtbInMaxSize,
            Cdc->NtbOutMaxSize, Cdc->NdpOutDivisor, Cdc->NdpOutRemainder,
            Cdc->NdpOutAlignment);

    if (Cdc->NcmCapabilities & USB_CDC_NCM_NCAP_CRC_MODE)
        UsbNetControl(Adapter, USBNET_REQ_CLASS_IF_OUT, USB_CDC_SET_CRC_MODE,
                      USB_CDC_NCM_CRC_NOT_APPENDED, Adapter->ControlInterface,
                      NULL, 0, NULL);

    if (Formats & USB_CDC_NCM_NTB32_SUPPORTED)
        UsbNetControl(Adapter, USBNET_REQ_CLASS_IF_OUT, USB_CDC_SET_NTB_FORMAT,
                      USB_CDC_NCM_NTB16_FORMAT, Adapter->ControlInterface,
                      NULL, 0, NULL);

    /* cdc_ncm_fix_modulus() and friends: sane values for bad devices. */
    if (Cdc->NdpOutDivisor == 0 || (Cdc->NdpOutDivisor & (Cdc->NdpOutDivisor - 1)) ||
        Cdc->NdpOutDivisor > 512)
        Cdc->NdpOutDivisor = 4;
    if (Cdc->NdpOutRemainder >= Cdc->NdpOutDivisor)
        Cdc->NdpOutRemainder = 0;
    if (Cdc->NdpOutAlignment < 4 || (Cdc->NdpOutAlignment & (Cdc->NdpOutAlignment - 1)) ||
        Cdc->NdpOutAlignment > 512)
        Cdc->NdpOutAlignment = 4;

    if (Cdc->NtbOutMaxSize < USB_CDC_NCM_NTB_MIN_OUT_SIZE)
    {
        DPRINT1("usbnet: cdc-ncm: NTB out max %lu is below the minimum\n",
                Cdc->NtbOutMaxSize);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }

    /* cdc_ncm_check_rx_max(): what fits our bulk-in buffers. */
    RxMax = min(Cdc->NtbInMaxSize, (ULONG)USBNET_RX_URB_MAX_SIZE);
    if (RxMax < USB_CDC_NCM_NTB_MIN_IN_SIZE)
        RxMax = USB_CDC_NCM_NTB_MIN_IN_SIZE;
    if (RxMax != Cdc->NtbInMaxSize)
    {
        UCHAR Size[4];

        UsbNetPutLe32(Size, RxMax);
        if (NT_SUCCESS(UsbNetControl(Adapter, USBNET_REQ_CLASS_IF_OUT,
                                     USB_CDC_SET_NTB_INPUT_SIZE, 0,
                                     Adapter->ControlInterface, Size, sizeof(Size), NULL)))
        {
            DPRINT1("usbnet: cdc-ncm: NTB input size set to %lu\n", RxMax);
        }
        else if (Cdc->NtbInMaxSize > USBNET_RX_URB_MAX_SIZE)
        {
            DPRINT1("usbnet: cdc-ncm: the device refused a %lu-byte NTB input size\n",
                    RxMax);
            return NDIS_STATUS_ADAPTER_NOT_FOUND;
        }
    }
    Adapter->RxUrbSize = RxMax;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
NcmBind(_In_ PUSBNET_ADAPTER Adapter)
{
    NDIS_STATUS Status = CdcBindCommon(Adapter, TRUE);

    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    /* "The host shall only send this command while the NCM Data
     * Interface is in alternate setting 0": it still is. */
    Status = NcmSetup(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    Status = CdcSelectData(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        return Status;

    /* NTH16, then the NDP16 aligned behind it with one entry and the
     * terminator, then the datagram at its divisor and remainder; at
     * most this much in front of the frame. */
    Adapter->TxHeadroom = 64;
    return NDIS_STATUS_SUCCESS;
}

static ULONG
NcmAlign(_In_ ULONG Offset, _In_ ULONG Divisor, _In_ ULONG Remainder)
{
    ULONG Modulus = Offset % Divisor;

    if (Modulus != Remainder)
        Offset += (Remainder - Modulus + Divisor) % Divisor;
    return Offset;
}

/* cdc_ncm_fill_tx_frame() for one datagram. */
static ULONG
NcmTxFixup(_In_ PUSBNET_ADAPTER Adapter, _Inout_ PUCHAR Buffer, _In_ ULONG FrameLength)
{
    PCDC_PRIVATE Cdc = CDC_PRIV(Adapter);
    ULONG NdpOffset, DatagramOffset, Total;

    NdpOffset = NcmAlign(USB_CDC_NCM_NTH16_LEN, Cdc->NdpOutAlignment, 0);
    DatagramOffset = NcmAlign(NdpOffset + USB_CDC_NCM_NDP16_LEN + 2 * 4,
                              Cdc->NdpOutDivisor, Cdc->NdpOutRemainder);
    if (DatagramOffset > Adapter->TxHeadroom)
        return 0;

    if (DatagramOffset != Adapter->TxHeadroom)
        RtlMoveMemory(Buffer + DatagramOffset, Buffer + Adapter->TxHeadroom, FrameLength);
    RtlZeroMemory(Buffer, DatagramOffset);

    Total = DatagramOffset + FrameLength;
    /* Linux adds the byte that forces a short packet itself and counts
     * it in wBlockLength. */
    if (Adapter->BulkOutMaxPacket && (Total % Adapter->BulkOutMaxPacket) == 0 &&
        Total < Cdc->NtbOutMaxSize)
        Buffer[Total++] = 0;
    if (Total > Cdc->NtbOutMaxSize)
        return 0;

    /* NTH16 */
    UsbNetPutLe32(Buffer + 0, USB_CDC_NCM_NTH16_SIGN);
    UsbNetPutLe16(Buffer + 4, USB_CDC_NCM_NTH16_LEN);
    UsbNetPutLe16(Buffer + 6, Cdc->TxSequence++);
    UsbNetPutLe16(Buffer + 8, (USHORT)Total);
    UsbNetPutLe16(Buffer + 10, (USHORT)NdpOffset);

    /* NDP16: one datagram, then the zero entry */
    UsbNetPutLe32(Buffer + NdpOffset, USB_CDC_NCM_NDP16_NOCRC_SIGN);
    UsbNetPutLe16(Buffer + NdpOffset + 4, USB_CDC_NCM_NDP16_LEN + 2 * 4);
    UsbNetPutLe16(Buffer + NdpOffset + 6, 0);
    UsbNetPutLe16(Buffer + NdpOffset + 8, (USHORT)DatagramOffset);
    UsbNetPutLe16(Buffer + NdpOffset + 10, (USHORT)FrameLength);

    return Total;
}

/* cdc_ncm_rx_fixup(): every datagram of every NDP16 in the NTB. */
static VOID
NcmRxFixup(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
           _In_ ULONG Length)
{
    PCDC_PRIVATE Cdc = CDC_PRIV(Adapter);
    ULONG BlockLength, NdpIndex, Frames = 0;

    if (Length < USB_CDC_NCM_NTH16_LEN ||
        UsbNetGetLe32(Data) != USB_CDC_NCM_NTH16_SIGN ||
        UsbNetGetLe16(Data + 4) != USB_CDC_NCM_NTH16_LEN)
        goto Bad;

    BlockLength = UsbNetGetLe16(Data + 8);
    if (BlockLength > Length)
        goto Bad;
    if (BlockLength == 0)
        BlockLength = Length;   /* 0: the transfer ends the NTB */
    NdpIndex = UsbNetGetLe16(Data + 10);

    while (NdpIndex != 0)
    {
        ULONG Signature, NdpLength, Entry, Entries;

        if ((NdpIndex & 3) || NdpIndex < USB_CDC_NCM_NTH16_LEN ||
            NdpIndex + USB_CDC_NCM_NDP16_LEN > BlockLength)
            goto Bad;

        Signature = UsbNetGetLe32(Data + NdpIndex);
        NdpLength = UsbNetGetLe16(Data + NdpIndex + 4);
        if ((Signature != USB_CDC_NCM_NDP16_NOCRC_SIGN &&
             Signature != USB_CDC_NCM_NDP16_CRC_SIGN) ||
            NdpLength < USB_CDC_NCM_NDP16_LEN + 2 * 4 || NdpIndex + NdpLength > BlockLength)
            goto Bad;

        Entries = (NdpLength - USB_CDC_NCM_NDP16_LEN) / 4;
        for (Entry = 0; Entry < Entries; ++Entry)
        {
            PUCHAR Dpe = Data + NdpIndex + USB_CDC_NCM_NDP16_LEN + Entry * 4;
            ULONG Offset = UsbNetGetLe16(Dpe);
            ULONG DatagramLength = UsbNetGetLe16(Dpe + 2);

            if (Offset == 0 || DatagramLength == 0)
                break;
            if (Offset + DatagramLength > BlockLength || ++Frames > CDC_NCM_RX_DATAGRAMS_MAX)
            {
                UsbNetRxError(Adapter);
                continue;
            }
            /* An NCM1 NDP's datagrams end in their CRC-32; we asked for
             * none, so a device sending it anyway has it stripped. */
            if (Signature == USB_CDC_NCM_NDP16_CRC_SIGN && DatagramLength > 4)
                DatagramLength -= 4;
            UsbNetRxFrame(Adapter, Data + Offset, DatagramLength);
        }

        NdpIndex = UsbNetGetLe16(Data + NdpIndex + 6);
        if (Frames > CDC_NCM_RX_DATAGRAMS_MAX)
            break;
    }
    return;

Bad:
    UsbNetRxError(Adapter);
    if (Cdc->RxBadNtbLogged++ < 8)
        DPRINT1("usbnet: cdc-ncm: malformed NTB (%lu bytes)\n", Length);
}

const USBNET_DRIVER_INFO UsbNetCdcNcmInfo =
{
    "CDC NCM",
    USBNET_FLAG_LINK_INTR | USBNET_FLAG_NO_TX_PAD,
    NcmBind,
    CdcUnbind,
    NULL,
    NULL,
    CdcStatus,
    NULL,
    CdcSetRxMode,
    NcmRxFixup,
    NcmTxFixup,
};
