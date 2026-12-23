/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Adapter lifetime: initialise, pause, restart, halt
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * usbnet_probe() and usbnet_open() in one: the device is configured, the
 * minidriver binds and opens it, and the bulk-in and status readers run
 * from MiniportInitializeEx to MiniportHaltEx.  While NDIS has the adapter
 * paused, received frames are dropped and sends are refused, which is
 * what pause asks for; the device itself keeps running, so its link
 * notifications keep coming.
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

static NDIS_STATUS
UsbNetSetRegistrationAttributes(_In_ PUSBNET_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES RegAttrs;

    NdisZeroMemory(&RegAttrs, sizeof(RegAttrs));
    RegAttrs.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    RegAttrs.Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_1;
    RegAttrs.Header.Size = sizeof(RegAttrs);
    RegAttrs.MiniportAdapterContext = Adapter;
    /* No bus mastering: the host controller moves the data. */
    RegAttrs.AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_HARDWARE_DEVICE |
                              NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK;
    RegAttrs.CheckForHangTimeInSeconds = 0;
    RegAttrs.InterfaceType = NdisInterfacePNPBus;

    return NdisMSetMiniportAttributes(Adapter->MiniportAdapterHandle,
                                      (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&RegAttrs);
}

static NDIS_STATUS
UsbNetSetGeneralAttributes(_In_ PUSBNET_ADAPTER Adapter)
{
    NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES GenAttrs;
    ULONG64 MaxSpeed = Adapter->SuperSpeed ? 5000000000ULL :
                       Adapter->HighSpeedOrBetter ? 1000000000ULL : 100000000ULL;

    NdisZeroMemory(&GenAttrs, sizeof(GenAttrs));
    GenAttrs.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES;
    GenAttrs.Header.Revision = NDIS_MINIPORT_ADAPTER_GENERAL_ATTRIBUTES_REVISION_2;
    GenAttrs.Header.Size = sizeof(GenAttrs);

    GenAttrs.MediaType = NdisMedium802_3;
    GenAttrs.PhysicalMediumType = NdisPhysicalMedium802_3;
    GenAttrs.MtuSize = USBNET_MTU;
    GenAttrs.MaxXmitLinkSpeed = MaxSpeed;
    GenAttrs.MaxRcvLinkSpeed = MaxSpeed;
    GenAttrs.XmitLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    GenAttrs.RcvLinkSpeed = NDIS_LINK_SPEED_UNKNOWN;
    GenAttrs.MediaConnectState = MediaConnectStateDisconnected;
    GenAttrs.MediaDuplexState = MediaDuplexStateUnknown;
    GenAttrs.LookaheadSize = USBNET_MTU;
    GenAttrs.PowerManagementCapabilities = NULL;
    GenAttrs.MacOptions = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
                          NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                          NDIS_MAC_OPTION_NO_LOOPBACK;
    GenAttrs.SupportedPacketFilters = NDIS_PACKET_TYPE_DIRECTED |
                                      NDIS_PACKET_TYPE_MULTICAST |
                                      NDIS_PACKET_TYPE_ALL_MULTICAST |
                                      NDIS_PACKET_TYPE_BROADCAST |
                                      NDIS_PACKET_TYPE_PROMISCUOUS;
    GenAttrs.MaxMulticastListSize = USBNET_MAX_MULTICAST;
    GenAttrs.MacAddressLength = USBNET_ETH_ALEN;
    NdisMoveMemory(GenAttrs.PermanentMacAddress, Adapter->PermanentMacAddress,
                   USBNET_ETH_ALEN);
    NdisMoveMemory(GenAttrs.CurrentMacAddress, Adapter->CurrentMacAddress,
                   USBNET_ETH_ALEN);
    GenAttrs.RecvScaleCapabilities = NULL;
    GenAttrs.AccessType = NET_IF_ACCESS_BROADCAST;
    GenAttrs.DirectionType = NET_IF_DIRECTION_SENDRECEIVE;
    GenAttrs.ConnectionType = NET_IF_CONNECTION_DEDICATED;
    GenAttrs.IfType = IF_TYPE_ETHERNET_CSMACD;
    GenAttrs.IfConnectorPresent = TRUE;
    GenAttrs.SupportedStatistics = NDIS_STATISTICS_DIRECTED_FRAMES_RCV_SUPPORTED |
                                   NDIS_STATISTICS_MULTICAST_FRAMES_RCV_SUPPORTED |
                                   NDIS_STATISTICS_BROADCAST_FRAMES_RCV_SUPPORTED |
                                   NDIS_STATISTICS_BYTES_RCV_SUPPORTED |
                                   NDIS_STATISTICS_RCV_DISCARDS_SUPPORTED |
                                   NDIS_STATISTICS_RCV_ERROR_SUPPORTED |
                                   NDIS_STATISTICS_XMIT_ERROR_SUPPORTED |
                                   NDIS_STATISTICS_XMIT_DISCARDS_SUPPORTED |
                                   NDIS_STATISTICS_BYTES_XMIT_SUPPORTED;
    GenAttrs.SupportedPauseFunctions = NdisPauseFunctionsUnsupported;
    GenAttrs.DataBackFillSize = 0;
    GenAttrs.ContextBackFillSize = 0;
    GenAttrs.SupportedOidList = (PNDIS_OID)UsbNetSupportedOids;
    GenAttrs.SupportedOidListLength = UsbNetSupportedOidsSize;

    return NdisMSetMiniportAttributes(Adapter->MiniportAdapterHandle,
                                      (PNDIS_MINIPORT_ADAPTER_ATTRIBUTES)&GenAttrs);
}

static BOOLEAN
UsbNetMacValid(_In_reads_bytes_(6) const UCHAR *Mac)
{
    /* is_valid_ether_addr(): not multicast, not all zeroes. */
    return !(Mac[0] & 1) && (Mac[0] | Mac[1] | Mac[2] | Mac[3] | Mac[4] | Mac[5]) != 0;
}

/* Stop all USB traffic; the adapter structure and its buffers stay. */
static VOID
UsbNetQuiesce(_In_ PUSBNET_ADAPTER Adapter)
{
    UsbNetStopWorker(Adapter);

    if ((Adapter->Flags & USBNET_STATE_RUNNING_IO) && Adapter->Info->Stop &&
        !(Adapter->Flags & USBNET_STATE_REMOVED))
        Adapter->Info->Stop(Adapter);

    UsbNetStopReaders(Adapter);
    UsbNetDrainTxQueue(Adapter, NDIS_STATUS_FAILURE);
    UsbNetWaitTxIdle(Adapter);
    InterlockedAnd(&Adapter->Flags, ~USBNET_STATE_RUNNING_IO);
}

static VOID
UsbNetTeardown(_In_ PUSBNET_ADAPTER Adapter, _In_ BOOLEAN Bound)
{
    UsbNetQuiesce(Adapter);

    if (Bound && Adapter->Info && Adapter->Info->Unbind)
        Adapter->Info->Unbind(Adapter);

    UsbNetFreeReceive(Adapter);
    UsbNetUsbFree(Adapter);
}

NDIS_STATUS
NTAPI
UsbNetInitializeEx(
    _In_ NDIS_HANDLE NdisMiniportHandle,
    _In_ NDIS_HANDLE MiniportDriverContext,
    _In_ PNDIS_MINIPORT_INIT_PARAMETERS MiniportInitParameters)
{
    PUSBNET_ADAPTER Adapter;
    NDIS_STATUS Status;
    BOOLEAN Bound = FALSE;

    UNREFERENCED_PARAMETER(MiniportDriverContext);
    UNREFERENCED_PARAMETER(MiniportInitParameters);

    DPRINT1("usbnet: MiniportInitializeEx\n");

    Adapter = NdisAllocateMemoryWithTagPriority(NdisMiniportHandle, sizeof(*Adapter),
                                                USBNET_TAG, NormalPoolPriority);
    if (Adapter == NULL)
        return NDIS_STATUS_RESOURCES;
    NdisZeroMemory(Adapter, sizeof(*Adapter));
    Adapter->MiniportAdapterHandle = NdisMiniportHandle;
    Adapter->Flags = USBNET_STATE_PAUSED;
    KeInitializeSpinLock(&Adapter->TxQueueLock);
    KeInitializeSpinLock(&Adapter->FilterLock);

    /* The events the teardown waits on come first. */
    Status = UsbNetUsbEarlyInit(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    Status = UsbNetSetRegistrationAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    NdisMGetDeviceProperty(NdisMiniportHandle,
                           &Adapter->PhysicalDeviceObject,
                           &Adapter->FunctionalDeviceObject,
                           &Adapter->NextDeviceObject,
                           NULL, NULL);
    if (Adapter->NextDeviceObject == NULL)
    {
        DPRINT1("usbnet: no lower device object\n");
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }

    Status = UsbNetUsbProbe(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    /* Unbind frees what a half-done Bind left, so it runs either way. */
    Bound = TRUE;
    Status = Adapter->Info->Bind(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("usbnet: %s bind failed: 0x%08lx\n", Adapter->Info->Name, Status);
        goto Fail;
    }

    if (Adapter->BulkInPipe == NULL || Adapter->BulkOutPipe == NULL)
    {
        DPRINT1("usbnet: %s: no bulk-in/bulk-out pair\n", Adapter->Info->Name);
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }

    if (!UsbNetMacValid(Adapter->PermanentMacAddress))
    {
        DPRINT1("usbnet: the device gave no valid MAC address (" USBNET_MAC_FMT ")\n",
                USBNET_MAC_ARG(Adapter->PermanentMacAddress));
        Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
        goto Fail;
    }
    NdisMoveMemory(Adapter->CurrentMacAddress, Adapter->PermanentMacAddress,
                   USBNET_ETH_ALEN);

    DPRINT1("usbnet: %s, MAC " USBNET_MAC_FMT ", bulk in 0x%02x/%u out 0x%02x/%u, "
            "status 0x%02x/%u, %s speed\n", Adapter->Info->Name,
            USBNET_MAC_ARG(Adapter->PermanentMacAddress),
            Adapter->BulkInAddress, Adapter->BulkInMaxPacket,
            Adapter->BulkOutAddress, Adapter->BulkOutMaxPacket,
            Adapter->InterruptAddress, Adapter->InterruptMaxPacket,
            Adapter->SuperSpeed ? "super" : Adapter->HighSpeedOrBetter ? "high" : "full");

    Status = UsbNetUsbAllocate(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    Status = UsbNetInitializeReceive(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    Status = UsbNetSetGeneralAttributes(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("usbnet: general attributes failed 0x%08lx\n", Status);
        goto Fail;
    }

    Status = UsbNetStartWorker(Adapter);
    if (Status != NDIS_STATUS_SUCCESS)
        goto Fail;

    if (Adapter->Info->Open)
    {
        Status = Adapter->Info->Open(Adapter);
        if (Status != NDIS_STATUS_SUCCESS)
        {
            DPRINT1("usbnet: %s open failed: 0x%08lx\n", Adapter->Info->Name, Status);
            goto Fail;
        }
    }
    InterlockedOr(&Adapter->Flags, USBNET_STATE_RUNNING_IO);
    KeQuerySystemTime(&Adapter->OpenTime);
    UsbNetStartReaders(Adapter);

    /* usbnet_open(): devices that report their link get a link reset
     * once their status says so; the rest are programmed now. */
    UsbNetDeferEvent(Adapter, USBNET_EVENT_SET_RX_MODE);

    DPRINT1("usbnet: adapter ready (%s)\n", Adapter->Info->Name);
    return NDIS_STATUS_SUCCESS;

Fail:
    DPRINT1("usbnet: initialisation failed: 0x%08lx\n", Status);
    InterlockedOr(&Adapter->Flags, USBNET_STATE_HALTING);
    UsbNetTeardown(Adapter, Bound);
    NdisFreeMemory(Adapter, sizeof(*Adapter), 0);
    return Status;
}

VOID
NTAPI
UsbNetHaltEx(_In_ NDIS_HANDLE MiniportAdapterContext, _In_ NDIS_HALT_ACTION HaltAction)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;

    DPRINT1("usbnet: MiniportHaltEx (action %d)\n", HaltAction);
    InterlockedOr(&Adapter->Flags, USBNET_STATE_HALTING);
    UsbNetTeardown(Adapter, TRUE);
    NdisFreeMemory(Adapter, sizeof(*Adapter), 0);
}

NDIS_STATUS
NTAPI
UsbNetPause(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_PAUSE_PARAMETERS PauseParameters)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;

    UNREFERENCED_PARAMETER(PauseParameters);

    InterlockedOr(&Adapter->Flags, USBNET_STATE_PAUSED);
    UsbNetDrainTxQueue(Adapter, NDIS_STATUS_PAUSED);
    UsbNetWaitTxIdle(Adapter);
    DPRINT1("usbnet: paused\n");
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
NTAPI
UsbNetRestart(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNDIS_MINIPORT_RESTART_PARAMETERS RestartParameters)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;

    UNREFERENCED_PARAMETER(RestartParameters);

    InterlockedAnd(&Adapter->Flags, ~USBNET_STATE_PAUSED);
    /* Tell NDIS the link again: it may have been paused through the
     * last change. */
    if (Adapter->LinkKnown)
    {
        Adapter->LinkReported = !Adapter->LinkUp;
        UsbNetDeferEvent(Adapter, USBNET_EVENT_LINK_INDICATE);
    }
    DPRINT1("usbnet: restarted\n");
    return NDIS_STATUS_SUCCESS;
}

VOID
NTAPI
UsbNetDevicePnPEventNotify(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_DEVICE_PNP_EVENT NetDevicePnPEvent)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;

    if (NetDevicePnPEvent->DevicePnPEvent == NdisDevicePnPEventSurpriseRemoved)
    {
        DPRINT1("usbnet: surprise removal\n");
        InterlockedOr(&Adapter->Flags, USBNET_STATE_REMOVED);
    }
}

VOID
NTAPI
UsbNetShutdownEx(_In_ NDIS_HANDLE MiniportAdapterContext, _In_ NDIS_SHUTDOWN_ACTION ShutdownAction)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;

    /* At bugcheck time nothing may block; leave the device alone. */
    if (ShutdownAction == NdisShutdownBugCheck)
        return;

    InterlockedOr(&Adapter->Flags, USBNET_STATE_HALTING);
    UsbNetStopReaders(Adapter);
}
