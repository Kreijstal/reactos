/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     DriverEntry, miniport registration and the vendor ID table
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * netusbnet.inf binds this miniport to the vendor-mode chips by VID/PID
 * and to CDC-ECM and CDC-NCM by class.  Which minidriver serves a device
 * is decided again here, from its descriptors (usb.c): the INF only says
 * that one of them will.
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

NDIS_HANDLE g_UsbNetDriverHandle = NULL;

/*
 * Vendor-mode chips.  The ASIX entries are the products[] table of Linux
 * ax88179_178a.c; the Realtek ones are the RTL8153-family entries of Linux
 * r8152's rtl8152_table (the chip revision is read at bind time, and an
 * RTL8152 or RTL8156 behind one of these IDs is refused there).
 */
static const USBNET_DEVICE_ID UsbNetVendorIds[] =
{
    /* ASIX */
    { 0x0b95, 0x1790, &UsbNetAx88179Info },     /* AX88179 */
    { 0x0b95, 0x178a, &UsbNetAx88178aInfo },    /* AX88178A */
    { 0x04b4, 0x3610, &UsbNetAx88179Info },     /* Cypress GX3 */
    { 0x2001, 0x4a00, &UsbNetAx88179Info },     /* D-Link DUB-1312 */
    { 0x0df6, 0x0072, &UsbNetAx88179Info },     /* Sitecom */
    { 0x04e8, 0xa100, &UsbNetAx88179Info },     /* Samsung */
    { 0x17ef, 0x304b, &UsbNetAx88179Info },     /* Lenovo OneLinkDock */
    { 0x050d, 0x0128, &UsbNetAx88179Info },     /* Belkin B2B128 */
    { 0x0930, 0x0a13, &UsbNetAx88179Info },     /* Toshiba */
    { 0x0711, 0x0179, &UsbNetAx88179Info },     /* MCT U3-A9003 */
    { 0x07c9, 0x000e, &UsbNetAx88179Info },     /* Allied Telesis AT-UMC2000 */
    { 0x07c9, 0x000f, &UsbNetAx88179Info },     /* Allied Telesis AT-UMC200 */
    { 0x07c9, 0x0010, &UsbNetAx88179Info },     /* Allied Telesis AT-UMC2000/SP */

#ifdef USBNET_WITH_R8152
    /* Realtek RTL8153 and the OEM adapters r8152 lists.  0bda:8152 and
     * 0bda:8156 (RTL8152, RTL8156) are left out: their chips are not
     * ported. */
    { 0x0bda, 0x8050, &UsbNetRtl8153Info },
    { 0x0bda, 0x8053, &UsbNetRtl8153Info },
    { 0x0bda, 0x8153, &UsbNetRtl8153Info },     /* Realtek RTL8153 */
    { 0x045e, 0x07ab, &UsbNetRtl8153Info },     /* Microsoft */
    { 0x045e, 0x07c6, &UsbNetRtl8153Info },
    { 0x045e, 0x0927, &UsbNetRtl8153Info },
    { 0x045e, 0x0c5e, &UsbNetRtl8153Info },
    { 0x04e8, 0xa101, &UsbNetRtl8153Info },     /* Samsung */
    { 0x17ef, 0x304f, &UsbNetRtl8153Info },     /* Lenovo */
    { 0x17ef, 0x3054, &UsbNetRtl8153Info },
    { 0x17ef, 0x3062, &UsbNetRtl8153Info },
    { 0x17ef, 0x3069, &UsbNetRtl8153Info },
    { 0x17ef, 0x3082, &UsbNetRtl8153Info },
    { 0x17ef, 0x3098, &UsbNetRtl8153Info },
    { 0x17ef, 0x7205, &UsbNetRtl8153Info },
    { 0x17ef, 0x720c, &UsbNetRtl8153Info },
    { 0x17ef, 0x7214, &UsbNetRtl8153Info },
    { 0x17ef, 0x721e, &UsbNetRtl8153Info },
    { 0x17ef, 0xa387, &UsbNetRtl8153Info },
    { 0x13b1, 0x0041, &UsbNetRtl8153Info },     /* Linksys */
    { 0x0955, 0x09ff, &UsbNetRtl8153Info },     /* NVIDIA */
    { 0x2357, 0x0601, &UsbNetRtl8153Info },     /* TP-Link */
    { 0x2001, 0xb301, &UsbNetRtl8153Info },     /* D-Link */
    { 0x0b05, 0x1976, &UsbNetRtl8153Info },     /* ASUS */
#endif
    /* Without the RTL8153 code (an MSVC build: it is GNU C), those
     * adapters are driven through their CDC-ECM configuration. */
};

PCUSBNET_DRIVER_INFO
UsbNetMatchVendor(_In_ USHORT VendorId, _In_ USHORT ProductId)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(UsbNetVendorIds); ++i)
    {
        if (UsbNetVendorIds[i].VendorId == VendorId &&
            UsbNetVendorIds[i].ProductId == ProductId)
            return UsbNetVendorIds[i].Info;
    }
    return NULL;
}

/* Linux ether_crc(): the big-endian CRC-32 of the address, bit by bit. */
ULONG
UsbNetEtherCrc(_In_reads_bytes_(Length) const UCHAR *Data, _In_ ULONG Length)
{
    ULONG Crc = 0xffffffff;
    ULONG i, Bit;

    for (i = 0; i < Length; ++i)
    {
        UCHAR Octet = Data[i];

        for (Bit = 0; Bit < 8; ++Bit, Octet >>= 1)
        {
            ULONG Feedback = ((Crc >> 31) ^ (Octet & 1)) & 1;

            Crc <<= 1;
            if (Feedback)
                Crc ^= 0x04c11db7;
        }
    }
    return Crc;
}

NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS Chars;
    NDIS_STATUS Status;

    DPRINT1("usbnet: DriverEntry, NDIS 6.%u USB Ethernet miniport "
            "(CDC-ECM, CDC-NCM, AX88179, RTL8153)\n", NDIS_MINIPORT_MINOR_VERSION);

    NdisZeroMemory(&Chars, sizeof(Chars));
    Chars.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    Chars.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    Chars.Header.Size = sizeof(Chars);

    Chars.MajorNdisVersion = NDIS_MINIPORT_MAJOR_VERSION;
    Chars.MinorNdisVersion = NDIS_MINIPORT_MINOR_VERSION;
    Chars.MajorDriverVersion = 1;
    Chars.MinorDriverVersion = 0;

    Chars.InitializeHandlerEx = UsbNetInitializeEx;
    Chars.HaltHandlerEx = UsbNetHaltEx;
    Chars.UnloadHandler = UsbNetUnload;
    Chars.PauseHandler = UsbNetPause;
    Chars.RestartHandler = UsbNetRestart;
    Chars.OidRequestHandler = UsbNetOidRequest;
    Chars.SendNetBufferListsHandler = UsbNetSendNetBufferLists;
    Chars.ReturnNetBufferListsHandler = UsbNetReturnNetBufferLists;
    Chars.CancelSendHandler = UsbNetCancelSend;
    Chars.DevicePnPEventNotifyHandler = UsbNetDevicePnPEventNotify;
    Chars.ShutdownHandlerEx = UsbNetShutdownEx;
    Chars.CancelOidRequestHandler = UsbNetCancelOidRequest;

    Status = NdisMRegisterMiniportDriver(DriverObject, RegistryPath, NULL,
                                         &Chars, &g_UsbNetDriverHandle);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("usbnet: NdisMRegisterMiniportDriver failed 0x%08lx\n", Status);
        return Status;
    }
    return STATUS_SUCCESS;
}

VOID
NTAPI
UsbNetUnload(_In_ PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);

    if (g_UsbNetDriverHandle != NULL)
    {
        NdisMDeregisterMiniportDriver(g_UsbNetDriverHandle);
        g_UsbNetDriverHandle = NULL;
    }
}
