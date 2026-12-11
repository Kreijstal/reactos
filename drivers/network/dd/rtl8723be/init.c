/*
 * PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Adapter initialisation and teardown
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * The bring-up order is rtl_pci_probe() followed by mac80211's start:
 *
 *   PCI:   IDs, BAR 2, interrupt                              (pci.c)
 *   image: rtl8723befw_36.bin / rtl8723befw.bin from
 *          \SystemRoot\System32\drivers                       (firmware.c)
 *   probe: chip version, efuse (MAC, calibration, BT coexistence),
 *          firmware request, DMA rings                       (Rtl8723HwProbe)
 *   start: power-on, firmware download, MAC/BB/RF, coex,
 *          interrupts, station interface, channel 1          (Rtl8723HwStart)
 *
 * Every step logs one line, prefixed "RTL8723BE:", so that a boot log of a
 * real adapter says exactly how far it got and with what values.
 */

#include "rtl8723be.h"

#define NDEBUG
#include <debug.h>

static NDIS_STATUS RTL8723BESetRegistrationAttributes(_In_ PRTL8723BE_ADAPTER Adapter);
static NDIS_STATUS RTL8723BESetGeneralAttributes(_In_ PRTL8723BE_ADAPTER Adapter);

static const char *
RTL8723BECutName(_In_ UCHAR Cut)
{
    static const char *Names[] = { "A", "B", "C", "D", "E", "F", "G" };

    return Cut < RTL_NUMBER_OF(Names) ? Names[Cut] : "?";
}

static VOID
RTL8723BETeardown(_In_ PRTL8723BE_ADAPTER Adapter)
{
    RTL8723BEStopChipWorker(Adapter);

    if (Adapter->Hw != NULL && Adapter->HwStarted)
    {
        /* Power-off gives every queued frame back (RTL8723BEOnTxDone). */
        Rtl8723HwStop(Adapter->Hw);
        Adapter->HwStarted = FALSE;
    }

    /* The chip is quiet now; the ISR may still run for a shared line and
     * must find the hardware layer it asks. */
    RTL8723BEUnregisterInterrupt(Adapter);

    if (Adapter->Hw != NULL)
    {
        Rtl8723HwDestroy(Adapter->Hw);
        Adapter->Hw = NULL;
    }

    RTL8723BEShutdownReceiver(Adapter);
    RTL8723BEFreeFirmware(Adapter);
    RTL8723BEPciShutdown(Adapter);
}

NDIS_STATUS NTAPI
RTL8723BEMiniportInitializeEx(
    _In_ NDIS_HANDLE NdisMiniportHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters)
{
    PRTL8723BE_ADAPTER Adapter;
    RTL8723BE_BUS Bus;
    RTL8723BE_PCI_ID Id;
    RTL8723BE_PARAMS Params;
    NDIS_STATUS Status;
    PRTL8723BE_HW_INFO Info;
    unsigned int Isr, IsrRx, IsrTx;
    int Ret, Radio;

    UNREFERENCED_PARAMETER(MiniportDriverContext);

    DPRINT1("RTL8723BE: MiniportInitializeEx\n");

    Adapter = NdisAllocateMemoryWithTagPriority(NdisMiniportHandle, sizeof(*Adapter),
                                                RTL8723BE_TAG, NormalPoolPriority);
    if (Adapter == NULL)
        return NDIS_STATUS_RESOURCES;
    NdisZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->MiniportAdapterHandle = NdisMiniportHandle;
    Adapter->PairwiseCam = -1;
    Adapter->CurrentOperationMode = DOT11_OPERATION_MODE_EXTENSIBLE_STATION;
    Adapter->PacketFilter = NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_BROADCAST |
                            NDIS_PACKET_TYPE_MULTICAST;
    KeInitializeEvent(&Adapter->ChipWake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Adapter->TxIdleEvent, NotificationEvent, TRUE);
    KeInitializeMutex(&Adapter->ChipLock, 0);

    Status = RTL8723BESetRegistrationAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("RTL8723BE: registration attributes failed 0x%08lx\n", Status);
        goto Fail;
    }

    Status = RTL8723BEPciInitialize(Adapter, MiniportInitParameters);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("RTL8723BE: PCI setup failed 0x%08lx\n", Status);
        goto Fail;
    }

    Status = RTL8723BELoadFirmware(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    RTL8723BEReadParameters(Adapter, &Params);
    RTL8723BEGetBus(Adapter, &Bus);
    Id.VendorId = Adapter->VendorId;
    Id.DeviceId = Adapter->DeviceId;
    Id.SubsystemVendorId = Adapter->SubsystemVendorId;
    Id.SubsystemId = Adapter->SubsystemId;
    Id.RevisionId = Adapter->RevisionId;
    Adapter->Hw = Rtl8723HwCreate(&Bus, &Id, &Params,
                                  Adapter->Firmware, Adapter->FirmwareLength,
                                  Adapter->AltFirmware, Adapter->AltFirmwareLength);
    if (Adapter->Hw == NULL)
    {
        DPRINT1("RTL8723BE: hardware layer could not be created (memory, or "
                "a second adapter)\n");
        Status = NDIS_STATUS_RESOURCES;
        goto Fail;
    }
    Rtl8723HwSetCallbacks(Adapter->Hw, RTL8723BEOnTxDone, RTL8723BEOnTxReport,
                          Adapter);

    /* rtl_pci_probe(): efuse, firmware request, rings. */
    Info = &Adapter->HwInfo;
    Ret = Rtl8723HwProbe(Adapter->Hw, Info);
    DPRINT1("RTL8723BE: chip RTL8723B cut %s%s (version 0x%04x), efuse %s, "
            "ids %04x:%04x %04x:%04x, eeprom v%u\n",
            RTL8723BECutName(Info->CutVersion), Info->Smic ? " SMIC" : "",
            Info->ChipVersion, Info->AutoloadOk ? "ok" : "BLANK/UNREADABLE",
            Info->EepromVid, Info->EepromDid, Info->EepromSvid, Info->EepromSmid,
            Info->EepromVersion);
    DPRINT1("RTL8723BE: efuse MAC %02x:%02x:%02x:%02x:%02x:%02x%s, channel plan 0x%02x, "
            "crystal 0x%02x, board 0x%02x, thermal 0x%02x\n",
            Info->MacAddress[0], Info->MacAddress[1], Info->MacAddress[2],
            Info->MacAddress[3], Info->MacAddress[4], Info->MacAddress[5],
            Info->MacValid ? "" : " (INVALID)", Info->ChannelPlan,
            Info->CrystalCap, Info->BoardType, Info->ThermalMeter);
    DPRINT1("RTL8723BE: BT coexistence %s, %u antenna(s), single-antenna path %s, "
            "ant_sel %u%s\n",
            Info->BtCoexist ? "on (Wi-Fi/BT combo)" : "off",
            Info->BtAntNum, Info->BtSingleAntPath ? "aux" : "main",
            Info->AntSel, Info->AntSel ? " (forced by the AntSel registry value)" : "");
    DPRINT1("RTL8723BE: firmware %s, %lu bytes, v%u.%u\n",
            Info->FirmwareName ? Info->FirmwareName : "(none)",
            Info->FirmwareSize, Info->FwVersion, Info->FwSubVersion);
    if (Ret != 0)
    {
        DPRINT1("RTL8723BE: chip probe FAILED (%d)\n", Ret);
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }
    /* The images were copied into rtlwifi's own buffer. */
    RTL8723BEFreeFirmware(Adapter);
    if (!Info->MacValid)
    {
        DPRINT1("RTL8723BE: the efuse holds no usable MAC address; refusing the adapter\n");
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }
    Radio = Rtl8723HwRadioSwitch(Adapter->Hw);
    DPRINT1("RTL8723BE: hardware radio switch: %s\n",
            Radio < 0 ? "not reported" : Radio ? "on" : "OFF (the radio is disabled "
            "by the laptop's switch/hotkey; scans will find nothing)");

    NdisMoveMemory(Adapter->PermanentMacAddress, Info->MacAddress, 6);
    NdisMoveMemory(Adapter->CurrentMacAddress, Info->MacAddress, 6);

    Status = RTL8723BESetGeneralAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("RTL8723BE: general attributes failed 0x%08lx\n", Status);
        goto Fail;
    }

    Status = RTL8723BEInitializeReceiver(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    /* Without an interrupt the chip worker still polls the rings every few
     * milliseconds, so this is not fatal. */
    (VOID)RTL8723BERegisterInterrupt(Adapter);

    Ret = Rtl8723HwStart(Adapter->Hw, Adapter->CurrentMacAddress);
    if (Ret != 0)
    {
        DPRINT1("RTL8723BE: power-on FAILED (%d)\n", Ret);
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }
    Adapter->HwStarted = TRUE;
    Adapter->CurrentChannelMHz = RTL8723BE_DEFAULT_CHANNEL_MHZ;
    Rtl8723HwInterruptCounts(Adapter->Hw, &Isr, &IsrRx, &IsrTx);
    DPRINT1("RTL8723BE: firmware v%u.%u running, MAC/BB/RF up, parked on %u MHz "
            "(interrupts so far %u)\n", Info->FwVersion, Info->FwSubVersion,
            Adapter->CurrentChannelMHz, Isr);

    /* Until an upper layer asks for something else, the station is an open
     * one: nwifi replaces all three before it issues a connect request. */
    Adapter->AuthAlgorithm = DOT11_AUTH_ALGO_80211_OPEN;
    Adapter->UnicastCipher = DOT11_CIPHER_ALGO_NONE;
    Adapter->MulticastCipher = DOT11_CIPHER_ALGO_NONE;

    Status = RTL8723BEStartChipWorker(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("RTL8723BE: chip worker failed to start 0x%08lx\n", Status);
        goto Fail;
    }

    DPRINT1("RTL8723BE: adapter ready: %04x:%04x, MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
            Adapter->VendorId, Adapter->DeviceId,
            Adapter->PermanentMacAddress[0], Adapter->PermanentMacAddress[1],
            Adapter->PermanentMacAddress[2], Adapter->PermanentMacAddress[3],
            Adapter->PermanentMacAddress[4], Adapter->PermanentMacAddress[5]);
    return NDIS_STATUS_SUCCESS;

Fail:
    InterlockedOr(&Adapter->Flags, RTL8723BE_FLAG_HALTING);
    RTL8723BETeardown(Adapter);
    NdisFreeMemory(Adapter, sizeof(*Adapter), 0);
    return Status;
}

VOID NTAPI
RTL8723BEMiniportHaltEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_HALT_ACTION HaltAction)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)MiniportAdapterContext;

    if (Adapter == NULL)
        return;

    DPRINT1("RTL8723BE: MiniportHaltEx (action %d)\n", HaltAction);
    InterlockedOr(&Adapter->Flags, RTL8723BE_FLAG_HALTING);
    RTL8723BETeardown(Adapter);
    NdisFreeMemory(Adapter, sizeof(*Adapter), 0);
}

NDIS_STATUS NTAPI
RTL8723BEMiniportPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)MiniportAdapterContext;

    UNREFERENCED_PARAMETER(PauseParameters);
    /* Pause must not return while sends are outstanding. */
    RTL8723BEWaitTxIdle(Adapter);
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS NTAPI
RTL8723BEMiniportRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(RestartParameters);
    return NDIS_STATUS_SUCCESS;
}

VOID NTAPI
RTL8723BEMiniportDevicePnPEventNotify(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
    PRTL8723BE_ADAPTER Adapter = (PRTL8723BE_ADAPTER)MiniportAdapterContext;

    /* Gone (an ExpressCard pulled, a hot-unplug): every register read
     * returns ones from here on; say so before anything waits on one. */
    if (NetDevicePnPEvent->DevicePnPEvent == NdisDevicePnPEventSurpriseRemoved &&
        Adapter != NULL)
        InterlockedOr(&Adapter->Flags, RTL8723BE_FLAG_HALTING | RTL8723BE_FLAG_SURPRISE_REMOVED);

    DPRINT1("RTL8723BE: PnP event %d\n", NetDevicePnPEvent->DevicePnPEvent);
}

VOID NTAPI
RTL8723BEMiniportShutdownEx(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ NDIS_SHUTDOWN_ACTION ShutdownAction)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(ShutdownAction);
    DPRINT1("RTL8723BE: MiniportShutdownEx\n");
}

static NDIS_STATUS
RTL8723BESetRegistrationAttributes(_In_ PRTL8723BE_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES RegAttrs;

    NdisZeroMemory(&RegAttrs, sizeof(RegAttrs));
    RegAttrs.Header.Type     = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    RegAttrs.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    RegAttrs.Header.Size     = sizeof(RegAttrs);
    RegAttrs.MiniportAdapterContext = Adapter;
    /* A bus master: the DMA engines read and write the rings. */
    RegAttrs.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE |
                              NDIS_MINIPORT_ATTRIBUTES_BUS_MASTER;
    RegAttrs.CheckForHangTimeInSeconds = 4;
    RegAttrs.InterfaceType = NdisInterfacePci;

    return NdisMSetMiniportAttributes(Adapter->MiniportAdapterHandle,
        (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&RegAttrs);
}

static NDIS_STATUS
RTL8723BESetGeneralAttributes(_In_ PRTL8723BE_ADAPTER Adapter)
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
    GenAttrs.MacAddressLength         = RTL8723BE_MAC_ADDRESS_LENGTH;

    /* The permanent address is the efuse's.  MiniportInitializeEx fails
     * before it gets here if the efuse held no valid one: there is no path
     * on which an invented address is reported to NDIS. */
    NT_ASSERT(Adapter->HwInfo.MacValid);
    NdisMoveMemory(GenAttrs.PermanentMacAddress,
                   Adapter->PermanentMacAddress,
                   RTL8723BE_MAC_ADDRESS_LENGTH);
    NdisMoveMemory(GenAttrs.CurrentMacAddress,
                   Adapter->CurrentMacAddress,
                   RTL8723BE_MAC_ADDRESS_LENGTH);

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
