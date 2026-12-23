/*
 * PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Adapter initialisation and teardown
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The bring-up order is rtw_usb_probe() followed by mac80211's start:
 *
 *   USB:   descriptors, configuration, pipes                 (usb.c)
 *   chip:  by USB ID, the rtw8821cu.c and rtw8814au.c tables (below)
 *   image: rtw8821c_fw.bin or rtw8814a_fw.bin from
 *          \SystemRoot\System32\drivers                     (firmware.c)
 *   probe: chip version, efuse (MAC, RFE, board), firmware   (Rtw88HwProbe)
 *   start: power-on, firmware, MAC/BB/RF, security engine    (Rtw88HwStart)
 *
 * Every step logs one line, prefixed "rtw88:", so that a boot log of a
 * real adapter says exactly how far it got and with what values.
 */

#include "rtw88.h"

#define NDEBUG
#include <debug.h>

static NDIS_STATUS RTW88SetRegistrationAttributes(_In_ PRTW88_ADAPTER Adapter);
static NDIS_STATUS RTW88SetGeneralAttributes(_In_ PRTW88_ADAPTER Adapter);

#define RTW88_FW_DIR    L"\\SystemRoot\\System32\\drivers\\"

static const RTW88_CHIP RTW88Chip8821C =
{
    RTW88_CHIP_8821C, "RTL8821C", RTW88_FW_DIR L"rtw8821c_fw.bin"
};

static const RTW88_CHIP RTW88Chip8814A =
{
    RTW88_CHIP_8814A, "RTL8814A", RTW88_FW_DIR L"rtw8814a_fw.bin"
};

/* Linux rtw88's rtw8821cu.c and rtw8814au.c device tables; netrtw88.inf
 * and hivesys.inf bind the same IDs. */
static const struct
{
    USHORT VendorId;
    USHORT ProductId;
    const RTW88_CHIP *Chip;
} RTW88UsbIds[] =
{
    { 0x0bda, 0x2006, &RTW88Chip8821C },
    { 0x0bda, 0x8731, &RTW88Chip8821C },
    { 0x0bda, 0x8811, &RTW88Chip8821C },
    { 0x0bda, 0xb820, &RTW88Chip8821C },
    { 0x0bda, 0xb82b, &RTW88Chip8821C },
    { 0x0bda, 0xc80c, &RTW88Chip8821C },
    { 0x0bda, 0xc811, &RTW88Chip8821C },
    { 0x0bda, 0xc820, &RTW88Chip8821C },
    { 0x0bda, 0xc821, &RTW88Chip8821C },
    { 0x0bda, 0xc82a, &RTW88Chip8821C },
    { 0x0bda, 0xc82b, &RTW88Chip8821C },
    { 0x2001, 0x331d, &RTW88Chip8821C },
    { 0x7392, 0xc811, &RTW88Chip8821C },
    { 0x7392, 0xd811, &RTW88Chip8821C },
    { 0x2c4e, 0x0105, &RTW88Chip8821C },

    { 0x0bda, 0x8813, &RTW88Chip8814A },
    { 0x056e, 0x400b, &RTW88Chip8814A },
    { 0x056e, 0x400d, &RTW88Chip8814A },
    { 0x0846, 0x9054, &RTW88Chip8814A },
    { 0x0b05, 0x1817, &RTW88Chip8814A },
    { 0x0b05, 0x1852, &RTW88Chip8814A },
    { 0x0b05, 0x1853, &RTW88Chip8814A },
    { 0x0e66, 0x0026, &RTW88Chip8814A },
    { 0x2001, 0x331a, &RTW88Chip8814A },
    { 0x20f4, 0x809a, &RTW88Chip8814A },
    { 0x20f4, 0x809b, &RTW88Chip8814A },
    { 0x2357, 0x0106, &RTW88Chip8814A },
    { 0x7392, 0xa834, &RTW88Chip8814A },
    { 0x7392, 0xa833, &RTW88Chip8814A },
};

static const RTW88_CHIP *
RTW88FindChip(_In_ USHORT VendorId, _In_ USHORT ProductId)
{
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(RTW88UsbIds); ++i)
    {
        if (RTW88UsbIds[i].VendorId == VendorId && RTW88UsbIds[i].ProductId == ProductId)
            return RTW88UsbIds[i].Chip;
    }
    return NULL;
}

static const char *
RTW88CutName(_In_ UCHAR Cut)
{
    static const char *Names[] = { "A", "B", "C", "D", "E", "F", "G" };

    return Cut < RTL_NUMBER_OF(Names) ? Names[Cut] : "?";
}

static VOID
RTW88Teardown(_In_ PRTW88_ADAPTER Adapter)
{
    RTW88StopChipWorker(Adapter);

    if (Adapter->Hw != NULL && Adapter->HwStarted)
    {
        Rtw88HwStop(Adapter->Hw);
        Adapter->HwStarted = FALSE;
    }

    /* Bulk-in stops before the hardware state it parses into goes away. */
    RTW88UsbShutdown(Adapter);

    if (Adapter->Hw != NULL)
    {
        Rtw88HwDestroy(Adapter->Hw);
        Adapter->Hw = NULL;
    }

    RTW88ShutdownReceiver(Adapter);
    RTW88FreeFirmware(Adapter);
}

NDIS_STATUS NTAPI
RTW88MiniportInitializeEx(
    _In_ NDIS_HANDLE NdisMiniportHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters)
{
    PRTW88_ADAPTER Adapter;
    RTW88_BUS Bus;
    NDIS_STATUS Status;
    PRTW88_HW_INFO Info;
    int Ret;

    UNREFERENCED_PARAMETER(MiniportDriverContext);
    UNREFERENCED_PARAMETER(MiniportInitParameters);

    DPRINT1("rtw88: MiniportInitializeEx\n");

    Adapter = NdisAllocateMemoryWithTagPriority(NdisMiniportHandle, sizeof(*Adapter),
                                                RTW88_TAG, NormalPoolPriority);
    if (Adapter == NULL)
        return NDIS_STATUS_RESOURCES;
    NdisZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->MiniportAdapterHandle = NdisMiniportHandle;
    Adapter->PairwiseCam = -1;
    Adapter->CurrentOperationMode = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
    Adapter->PacketFilter = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST |
                            NDIS_PACKET_TYPE_MULTICAST;
    KeInitializeEvent(&Adapter->ChipWake, SynchronizationEvent, FALSE);

    Status = RTW88SetRegistrationAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("rtw88: registration attributes failed 0x%08lx\n", Status);
        goto Fail;
    }

    Status = RTW88UsbInitialize(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("rtw88: USB setup failed 0x%08lx\n", Status);
        goto Fail;
    }

    Adapter->Chip = RTW88FindChip(Adapter->VendorId, Adapter->ProductId);
    if (Adapter->Chip == NULL)
    {
        DPRINT1("rtw88: USB %04x:%04x is not an adapter this driver knows\n",
                Adapter->VendorId, Adapter->ProductId);
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }
    DPRINT1("rtw88: USB %04x:%04x is an %s, firmware %ws\n", Adapter->VendorId,
            Adapter->ProductId, Adapter->Chip->Name, Adapter->Chip->FirmwarePath);

    Status = RTW88LoadFirmware(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    Bus = RTW88UsbBus;
    Bus.Context = Adapter;
    Adapter->Hw = Rtw88HwCreate(&Bus, Adapter->Chip->Chip, Adapter->BulkOutCount,
                                Adapter->UsbSpeed, Adapter->Firmware,
                                Adapter->FirmwareLength);
    if (Adapter->Hw == NULL)
    {
        DPRINT1("rtw88: hardware layer refused the firmware image or pipes\n");
        Status = NDIS_STATUS_RESOURCES;
        goto Fail;
    }
    Adapter->TxDescSize = Rtw88HwTxDescSize(Adapter->Hw);

    /* rtw_chip_info_setup(): this powers the MAC, downloads the firmware
     * once (the 8821C and the 8814A read their efuse with the CPU running),
     * decodes the efuse, and powers down again. */
    Info = &Adapter->HwInfo;
    Ret = Rtw88HwProbe(Adapter->Hw, Info);
    DPRINT1("rtw88: chip %s cut %s (SYS_CFG1 0x%08x), %u RF path(s), "
            "RFE %u, package %u, crystal 0x%02x\n", Adapter->Chip->Name,
            RTW88CutName(Info->CutVersion), Info->ChipVersion, Info->RfPathNum,
            Info->RfeOption, Info->PackageType, Info->CrystalCap);
    DPRINT1("rtw88: efuse MAC %02x:%02x:%02x:%02x:%02x:%02x%s, channel plan 0x%02x, "
            "regd %u, btcoex %u, hw cap nss %u bw 0x%x ptcl %u\n",
            Info->MacAddress[0], Info->MacAddress[1], Info->MacAddress[2],
            Info->MacAddress[3], Info->MacAddress[4], Info->MacAddress[5],
            Info->MacValid ? "" : " (INVALID)", Info->ChannelPlan, Info->Regd,
            Info->BtCoex, Info->HwCapNss, Info->HwCapBw, Info->HwCapPtcl);
    DPRINT1("rtw88: firmware %u.%u.%u (H2C %u, features 0x%08x)\n",
            Info->FwVersion, Info->FwSubVersion, Info->FwSubIndex,
            Info->FwH2cVersion, Info->FwFeature);
    if (Ret != 0)
    {
        DPRINT1("rtw88: chip probe FAILED (%d); register errors %u\n", Ret,
                Rtw88HwRegisterErrors(Adapter->Hw));
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }
    if (!Info->MacValid)
    {
        DPRINT1("rtw88: the efuse holds no usable MAC address; refusing the adapter\n");
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }

    NdisMoveMemory(Adapter->PermanentMacAddress, Info->MacAddress, 6);
    NdisMoveMemory(Adapter->CurrentMacAddress, Info->MacAddress, 6);

    Status = RTW88SetGeneralAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("rtw88: general attributes failed 0x%08lx\n", Status);
        goto Fail;
    }

    Status = RTW88InitializeReceiver(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    Rtw88HwSetTxReportCallback(Adapter->Hw, RTW88OnTxReport, Adapter);

    /* rtw_usb_setup_rx() runs before mac80211's start, too. */
    RTW88UsbStartReceive(Adapter);

    Ret = Rtw88HwStart(Adapter->Hw, Adapter->CurrentMacAddress);
    if (Ret && Rtw88HwFailedStartupPipe(Adapter->Hw) >= 0 &&
        !(Adapter->Flags & RTW88_FLAG_SURPRISE_REMOVED))
    {
        /* Start powered down the MAC. Drop old receive requests before
         * resetting the blocked pipe. Replay the complete firmware startup
         * once, with RX deferred until the configuration has succeeded. */
        ULONG Pipe = Rtw88HwFailedStartupPipe(Adapter->Hw);
        NTSTATUS ResetStatus;

        RTW88UsbStopReceive(Adapter);
        ResetStatus = RTW88UsbResetTxPipe(Adapter, Pipe);
        DPRINT1("rtw88: startup pipe %lu reset status 0x%08lx\n", Pipe, ResetStatus);
        if (NT_SUCCESS(ResetStatus))
        {
            Ret = Rtw88HwStart(Adapter->Hw, Adapter->CurrentMacAddress);
            if (!Ret)
                RTW88UsbStartReceive(Adapter);
        }
    }
    if (Ret != 0)
    {
        DPRINT1("rtw88: power-on FAILED (%d); register errors %u\n", Ret,
                Rtw88HwRegisterErrors(Adapter->Hw));
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }
    Adapter->HwStarted = TRUE;
    Adapter->CurrentChannelMHz = RTW88_DEFAULT_CHANNEL_MHZ;
    DPRINT1("rtw88: MAC/BB/RF up, firmware running, parked on %u MHz\n",
            Adapter->CurrentChannelMHz);

    /* Until an upper layer asks for something else, the station is an open
     * one: nwifi replaces all three before it issues a connect request. */
    Adapter->AuthAlgorithm = DOT11_AUTH_ALGO_80211_OPEN;
    Adapter->UnicastCipher = DOT11_CIPHER_ALGO_NONE;
    Adapter->MulticastCipher = DOT11_CIPHER_ALGO_NONE;

    Status = RTW88StartChipWorker(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("rtw88: chip worker failed to start 0x%08lx\n", Status);
        goto Fail;
    }

    DPRINT1("rtw88: adapter ready: %04x:%04x, MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
            Adapter->VendorId, Adapter->ProductId,
            Adapter->PermanentMacAddress[0], Adapter->PermanentMacAddress[1],
            Adapter->PermanentMacAddress[2], Adapter->PermanentMacAddress[3],
            Adapter->PermanentMacAddress[4], Adapter->PermanentMacAddress[5]);
    return NDIS_STATUS_SUCCESS;

Fail:
    InterlockedOr(&Adapter->Flags, RTW88_FLAG_HALTING);
    RTW88Teardown(Adapter);
    NdisFreeMemory(Adapter, sizeof(*Adapter), 0);
    return Status;
}

VOID NTAPI
RTW88MiniportHaltEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_HALT_ACTION HaltAction)
{
    PRTW88_ADAPTER Adapter = (PRTW88_ADAPTER)MiniportAdapterContext;

    if (Adapter == NULL)
        return;

    DPRINT1("rtw88: MiniportHaltEx (action %d)\n", HaltAction);
    InterlockedOr(&Adapter->Flags, RTW88_FLAG_HALTING);
    RTW88Teardown(Adapter);
    NdisFreeMemory(Adapter, sizeof(*Adapter), 0);
}

NDIS_STATUS NTAPI
RTW88MiniportPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    PRTW88_ADAPTER Adapter = (PRTW88_ADAPTER)MiniportAdapterContext;

    UNREFERENCED_PARAMETER(PauseParameters);
    /* Pause must not return while sends are outstanding. */
    RTW88UsbWaitTxIdle(Adapter);
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS NTAPI
RTW88MiniportRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(RestartParameters);
    return NDIS_STATUS_SUCCESS;
}

VOID NTAPI
RTW88MiniportDevicePnPEventNotify(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
    PRTW88_ADAPTER Adapter = (PRTW88_ADAPTER)MiniportAdapterContext;

    /* Unplugged: every USB request fails from here on; say so before
     * anything waits on one. */
    if (NetDevicePnPEvent->DevicePnPEvent == NdisDevicePnPEventSurpriseRemoved &&
        Adapter != NULL)
        InterlockedOr(&Adapter->Flags, RTW88_FLAG_HALTING | RTW88_FLAG_SURPRISE_REMOVED);

    DPRINT1("rtw88: PnP event %d\n", NetDevicePnPEvent->DevicePnPEvent);
}

VOID NTAPI
RTW88MiniportShutdownEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_SHUTDOWN_ACTION ShutdownAction)
{
    PRTW88_ADAPTER Adapter = MiniportAdapterContext;

    if (!Adapter || ShutdownAction != NdisShutdownPowerOff)
        return;

    /* S5 runs at PASSIVE_LEVEL. Stop the submitter before cancelling its
     * bulk requests. HaltEx retains ownership of the adapter and buffers. */
    InterlockedOr(&Adapter->Flags, RTW88_FLAG_HALTING);
    RTW88StopChipWorker(Adapter);
    RTW88UsbStopReceive(Adapter);
    RTW88UsbWaitTxIdle(Adapter);
    DPRINT1("rtw88: shutdown USB transfers drained\n");
}

static NDIS_STATUS
RTW88SetRegistrationAttributes(_In_ PRTW88_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES RegAttrs;

    NdisZeroMemory(&RegAttrs, sizeof(RegAttrs));
    RegAttrs.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    RegAttrs.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    RegAttrs.Header.Size     = sizeof(RegAttrs);
    RegAttrs.MiniportAdapterContext = Adapter;
    /* No bus mastering: the device moves data through the USB host
     * controller, never into our memory directly. */
    RegAttrs.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE |
                              NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK;
    RegAttrs.CheckForHangTimeInSeconds = 4;
    RegAttrs.InterfaceType = NdisInterfacePNPBus;

    return NdisMSetMiniportAttributes(Adapter->MiniportAdapterHandle,
        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&RegAttrs);
}

static NDIS_STATUS
RTW88SetGeneralAttributes(_In_ PRTW88_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES GenAttrs;
    NDIS_OID SupportedOids[] = {
        OID_GEN_HARDWARE_STATUS,
        OID_GEN_MEDIA_SUPPORTED,
        OID_GEN_MEDIA_IN_USE,
        OID_GEN_MAXIMUM_FRAME_SIZE,
        OID_GEN_LINK_SPEED,
        OID_GEN_TRANSMIT_BUFFER_SPACE,
        OID_GEN_RECEIVE_BUFFER_SPACE,
        OID_GEN_TRANSMIT_BLOCK_SIZE,
        OID_GEN_RECEIVE_BLOCK_SIZE,
        OID_GEN_VENDOR_ID,
        OID_GEN_VENDOR_DESCRIPTION,
        OID_GEN_VENDOR_DRIVER_VERSION,
        OID_GEN_CURRENT_PACKET_FILTER,
        OID_GEN_CURRENT_LOOKAHEAD,
        OID_GEN_DRIVER_VERSION,
        OID_GEN_MAXIMUM_TOTAL_SIZE,
        OID_GEN_MAC_OPTIONS,
        OID_GEN_MEDIA_CONNECT_STATUS,
        OID_GEN_INTERRUPT_MODERATION,
        OID_GEN_PHYSICAL_MEDIUM,
        OID_GEN_STATISTICS,
        OID_DOT11_MAC_ADDRESS,
        OID_DOT11_PERMANENT_ADDRESS,
        OID_DOT11_CURRENT_ADDRESS,
        OID_DOT11_OPERATION_MODE_CAPABILITY,
        OID_DOT11_CURRENT_OPERATION_MODE,
        OID_DOT11_SCAN_REQUEST,
        OID_DOT11_ENUM_BSS_LIST,
        OID_DOT11_DESIRED_SSID_LIST,
        OID_DOT11_DESIRED_BSSID_LIST,
        OID_DOT11_DESIRED_BSS_TYPE,
        OID_DOT11_ENABLED_AUTHENTICATION_ALGORITHM,
        OID_DOT11_ENABLED_UNICAST_CIPHER_ALGORITHM,
        OID_DOT11_ENABLED_MULTICAST_CIPHER_ALGORITHM,
        OID_DOT11_CURRENT_PACKET_FILTER,
        OID_DOT11_CONNECT_REQUEST,
        OID_DOT11_DISCONNECT_REQUEST,
        OID_DOT11_CIPHER_DEFAULT_KEY,
        OID_DOT11_CIPHER_DEFAULT_KEY_ID,
        OID_DOT11_CIPHER_KEY_MAPPING_KEY,
    };

    NdisZeroMemory(&GenAttrs, sizeof(GenAttrs));
    GenAttrs.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    GenAttrs.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    GenAttrs.Header.Size     = sizeof(NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES);

    /* Native 802.11 medium; nwifi binds above it. */
    GenAttrs.MediaType                = NdisMediumNative802_11;
    GenAttrs.PhysicalMediumType       = NdisPhysicalMediumNative802_11;
    GenAttrs.MtuSize                  = 1500;
    /* Legacy (11a/g) association: 54 Mbit/s at most. */
    GenAttrs.MaxXmitLinkSpeed         = 54000000ULL;
    GenAttrs.MaxRcvLinkSpeed          = 54000000ULL;
    GenAttrs.XmitLinkSpeed            = NDIS_LINK_SPEED_UNKNOWN;
    GenAttrs.RcvLinkSpeed             = NDIS_LINK_SPEED_UNKNOWN;
    GenAttrs.MediaConnectState        = MediaConnectStateDisconnected;
    GenAttrs.MediaDuplexState         = MediaDuplexStateUnknown;
    GenAttrs.LookaheadSize            = 2304;
    GenAttrs.PowerManagementCapabilities = NULL;
    GenAttrs.MacOptions               = NDIS_MAC_OPTION_NO_LOOPBACK |
                                        NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                                        NDIS_MAC_OPTION_RECEIVE_SERIALIZED;
    GenAttrs.SupportedPacketFilters   = NDIS_PACKET_TYPE_DIRECTED |
                                        NDIS_PACKET_TYPE_BROADCAST |
                                        NDIS_PACKET_TYPE_MULTICAST;
    GenAttrs.MaxMulticastListSize     = 32;
    GenAttrs.MacAddressLength         = RTW88_MAC_ADDRESS_LENGTH;

    /* The permanent address is the efuse's.  MiniportInitializeEx fails
     * before it gets here if the efuse held no valid one: there is no path
     * on which an invented address is reported to NDIS. */
    NT_ASSERT(Adapter->HwInfo.MacValid);
    NdisMoveMemory(GenAttrs.PermanentMacAddress,
                   Adapter->PermanentMacAddress,
                   RTW88_MAC_ADDRESS_LENGTH);
    NdisMoveMemory(GenAttrs.CurrentMacAddress,
                   Adapter->CurrentMacAddress,
                   RTW88_MAC_ADDRESS_LENGTH);

    GenAttrs.RecvScaleCapabilities    = NULL;
    GenAttrs.AccessType               = NET_IF_ACCESS_BROADCAST;
    GenAttrs.DirectionType            = NET_IF_DIRECTION_SENDRECEIVE;
    GenAttrs.ConnectionType           = NET_IF_CONNECTION_DEDICATED;
    GenAttrs.IfType                   = IF_TYPE_IEEE80211;
    GenAttrs.IfConnectorPresent       = TRUE;
    GenAttrs.SupportedStatistics      = 0;
    GenAttrs.SupportedPauseFunctions  = NdisPauseFunctionsUnsupported;
    GenAttrs.DataBackFillSize         = 0;
    GenAttrs.ContextBackFillSize      = 0;

    GenAttrs.SupportedOidList         = SupportedOids;
    GenAttrs.SupportedOidListLength   = sizeof(SupportedOids);

    return NdisMSetMiniportAttributes(Adapter->MiniportAdapterHandle,
        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&GenAttrs);
}
