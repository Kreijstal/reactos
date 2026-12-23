/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     OID requests
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Every OID completes synchronously.  A change of packet filter or
 * multicast list is recorded here and programmed into the device by the
 * worker (SetRxMode), since that takes control transfers; Linux defers
 * ndo_set_rx_mode the same way.
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

#define USBNET_SUPPORTED_FILTERS (NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_MULTICAST | \
                                  NDIS_PACKET_TYPE_ALL_MULTICAST | NDIS_PACKET_TYPE_BROADCAST | \
                                  NDIS_PACKET_TYPE_PROMISCUOUS)

const NDIS_OID UsbNetSupportedOids[] =
{
    OID_GEN_SUPPORTED_LIST,
    OID_GEN_HARDWARE_STATUS,
    OID_GEN_MEDIA_SUPPORTED,
    OID_GEN_MEDIA_IN_USE,
    OID_GEN_PHYSICAL_MEDIUM,
    OID_GEN_MAXIMUM_LOOKAHEAD,
    OID_GEN_CURRENT_LOOKAHEAD,
    OID_GEN_MAXIMUM_FRAME_SIZE,
    OID_GEN_MAXIMUM_TOTAL_SIZE,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_TRANSMIT_BUFFER_SPACE,
    OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_LINK_SPEED,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_DRIVER_VERSION,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_MAXIMUM_SEND_PACKETS,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
    OID_GEN_STATISTICS,
    OID_GEN_INTERRUPT_MODERATION,
    OID_802_3_PERMANENT_ADDRESS,
    OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE,
    OID_802_3_RCV_ERROR_ALIGNMENT,
    OID_802_3_XMIT_ONE_COLLISION,
    OID_802_3_XMIT_MORE_COLLISIONS,
};
const ULONG UsbNetSupportedOidsSize = sizeof(UsbNetSupportedOids);

static NDIS_STATUS
UsbNetQuery(_In_ PUSBNET_ADAPTER Adapter, _Inout_ PNDIS_OID_REQUEST Request)
{
    NDIS_OID Oid = Request->DATA.QUERY_INFORMATION.Oid;
    ULONG BufferLength = Request->DATA.QUERY_INFORMATION.InformationBufferLength;
    PVOID Buffer = Request->DATA.QUERY_INFORMATION.InformationBuffer;
    const VOID *Source = NULL;
    ULONG Length = sizeof(ULONG);
    union
    {
        ULONG Ulong;
        ULONG64 Ulong64;
        USHORT Ushort;
        NDIS_STATISTICS_INFO Stats;
        NDIS_INTERRUPT_MODERATION_PARAMETERS Moderation;
    } u;
    static const char Vendor[] = "ReactOS USB Ethernet";

    NdisZeroMemory(&u, sizeof(u));
    Source = &u;

    switch (Oid)
    {
        case OID_GEN_SUPPORTED_LIST:
            Source = UsbNetSupportedOids;
            Length = UsbNetSupportedOidsSize;
            break;
        case OID_GEN_HARDWARE_STATUS:
            u.Ulong = NdisHardwareStatusReady;
            break;
        case OID_GEN_MEDIA_SUPPORTED:
        case OID_GEN_MEDIA_IN_USE:
            u.Ulong = NdisMedium802_3;
            break;
        case OID_GEN_PHYSICAL_MEDIUM:
            u.Ulong = NdisPhysicalMedium802_3;
            break;
        case OID_GEN_MAXIMUM_LOOKAHEAD:
        case OID_GEN_CURRENT_LOOKAHEAD:
        case OID_GEN_MAXIMUM_FRAME_SIZE:
            u.Ulong = USBNET_MTU;
            break;
        case OID_GEN_MAXIMUM_TOTAL_SIZE:
        case OID_GEN_TRANSMIT_BLOCK_SIZE:
        case OID_GEN_RECEIVE_BLOCK_SIZE:
            u.Ulong = USBNET_MTU + USBNET_ETH_HLEN;
            break;
        case OID_GEN_TRANSMIT_BUFFER_SPACE:
            u.Ulong = USBNET_TX_CONTEXT_COUNT * (USBNET_MTU + USBNET_ETH_HLEN);
            break;
        case OID_GEN_RECEIVE_BUFFER_SPACE:
            u.Ulong = USBNET_RX_PACKET_COUNT * (USBNET_MTU + USBNET_ETH_HLEN);
            break;
        case OID_GEN_LINK_SPEED:
            u.Ulong = (ULONG)((Adapter->LinkUp ? Adapter->LinkSpeed : 0) / 100);
            break;
        case OID_GEN_MEDIA_CONNECT_STATUS:
            u.Ulong = Adapter->LinkReported ? NdisMediaStateConnected
                                            : NdisMediaStateDisconnected;
            break;
        case OID_GEN_VENDOR_ID:
            u.Ulong = ((ULONG)Adapter->PermanentMacAddress[0] << 16) |
                      ((ULONG)Adapter->PermanentMacAddress[1] << 8) |
                      Adapter->PermanentMacAddress[2];
            break;
        case OID_GEN_VENDOR_DESCRIPTION:
            Source = Vendor;
            Length = sizeof(Vendor);
            break;
        case OID_GEN_VENDOR_DRIVER_VERSION:
            u.Ulong = 0x00010000;
            break;
        case OID_GEN_DRIVER_VERSION:
            u.Ushort = (NDIS_MINIPORT_MAJOR_VERSION << 8) | NDIS_MINIPORT_MINOR_VERSION;
            Length = sizeof(USHORT);
            break;
        case OID_GEN_CURRENT_PACKET_FILTER:
            u.Ulong = Adapter->PacketFilter;
            break;
        case OID_GEN_MAC_OPTIONS:
            u.Ulong = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA |
                      NDIS_MAC_OPTION_TRANSFERS_NOT_PEND |
                      NDIS_MAC_OPTION_NO_LOOPBACK;
            break;
        case OID_GEN_MAXIMUM_SEND_PACKETS:
            u.Ulong = USBNET_TX_CONTEXT_COUNT;
            break;
        case OID_GEN_XMIT_OK:
            u.Ulong64 = Adapter->TxFrames;
            Length = sizeof(ULONG64);
            break;
        case OID_GEN_RCV_OK:
            u.Ulong64 = Adapter->RxFrames;
            Length = sizeof(ULONG64);
            break;
        case OID_GEN_XMIT_ERROR:
            u.Ulong64 = Adapter->TxErrors;
            Length = sizeof(ULONG64);
            break;
        case OID_GEN_RCV_ERROR:
            u.Ulong64 = Adapter->RxErrors;
            Length = sizeof(ULONG64);
            break;
        case OID_GEN_RCV_NO_BUFFER:
            u.Ulong64 = Adapter->RxNoBuffer;
            Length = sizeof(ULONG64);
            break;
        case OID_802_3_RCV_ERROR_ALIGNMENT:
        case OID_802_3_XMIT_ONE_COLLISION:
        case OID_802_3_XMIT_MORE_COLLISIONS:
            u.Ulong = 0;
            break;
        case OID_GEN_STATISTICS:
            u.Stats.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
            u.Stats.Header.Revision = NDIS_STATISTICS_INFO_REVISION_1;
            u.Stats.Header.Size = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
            u.Stats.SupportedStatistics = NDIS_STATISTICS_FLAGS_VALID_DIRECTED_FRAMES_RCV |
                                          NDIS_STATISTICS_FLAGS_VALID_MULTICAST_FRAMES_RCV |
                                          NDIS_STATISTICS_FLAGS_VALID_BROADCAST_FRAMES_RCV |
                                          NDIS_STATISTICS_FLAGS_VALID_BYTES_RCV |
                                          NDIS_STATISTICS_FLAGS_VALID_RCV_DISCARDS |
                                          NDIS_STATISTICS_FLAGS_VALID_RCV_ERROR |
                                          NDIS_STATISTICS_FLAGS_VALID_XMIT_ERROR |
                                          NDIS_STATISTICS_FLAGS_VALID_XMIT_DISCARDS |
                                          NDIS_STATISTICS_FLAGS_VALID_BYTES_XMIT;
            u.Stats.ifInDiscards = Adapter->RxNoBuffer;
            u.Stats.ifInErrors = Adapter->RxErrors;
            u.Stats.ifHCInOctets = Adapter->RxBytes;
            u.Stats.ifHCInUcastPkts = Adapter->RxDirected;
            u.Stats.ifHCInMulticastPkts = Adapter->RxMulticast;
            u.Stats.ifHCInBroadcastPkts = Adapter->RxBroadcast;
            u.Stats.ifHCOutOctets = Adapter->TxBytes;
            u.Stats.ifOutErrors = Adapter->TxErrors;
            u.Stats.ifOutDiscards = Adapter->TxDropped;
            Length = sizeof(NDIS_STATISTICS_INFO);
            break;
        case OID_GEN_INTERRUPT_MODERATION:
            u.Moderation.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
            u.Moderation.Header.Revision = NDIS_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
            u.Moderation.Header.Size = NDIS_SIZEOF_INTERRUPT_MODERATION_PARAMETERS_REVISION_1;
            u.Moderation.InterruptModeration = NdisInterruptModerationNotSupported;
            Length = sizeof(NDIS_INTERRUPT_MODERATION_PARAMETERS);
            break;
        case OID_802_3_PERMANENT_ADDRESS:
            Source = Adapter->PermanentMacAddress;
            Length = USBNET_ETH_ALEN;
            break;
        case OID_802_3_CURRENT_ADDRESS:
            Source = Adapter->CurrentMacAddress;
            Length = USBNET_ETH_ALEN;
            break;
        case OID_802_3_MULTICAST_LIST:
            Source = Adapter->MulticastList;
            Length = Adapter->MulticastCount * USBNET_ETH_ALEN;
            break;
        case OID_802_3_MAXIMUM_LIST_SIZE:
            u.Ulong = USBNET_MAX_MULTICAST;
            break;
        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }

    if (BufferLength < Length)
    {
        Request->DATA.QUERY_INFORMATION.BytesNeeded = Length;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }
    if (Length)
        NdisMoveMemory(Buffer, Source, Length);
    Request->DATA.QUERY_INFORMATION.BytesWritten = Length;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
UsbNetSet(_In_ PUSBNET_ADAPTER Adapter, _Inout_ PNDIS_OID_REQUEST Request)
{
    NDIS_OID Oid = Request->DATA.SET_INFORMATION.Oid;
    ULONG BufferLength = Request->DATA.SET_INFORMATION.InformationBufferLength;
    PVOID Buffer = Request->DATA.SET_INFORMATION.InformationBuffer;
    KIRQL OldIrql;

    switch (Oid)
    {
        case OID_GEN_CURRENT_PACKET_FILTER:
        {
            ULONG Filter;

            if (BufferLength < sizeof(ULONG))
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = sizeof(ULONG);
                return NDIS_STATUS_INVALID_LENGTH;
            }
            Filter = *(PULONG)Buffer;
            if (Filter & ~USBNET_SUPPORTED_FILTERS)
                return NDIS_STATUS_NOT_SUPPORTED;

            if (Filter != Adapter->PacketFilter)
                DPRINT1("usbnet: packet filter 0x%lx\n", Filter);
            Adapter->PacketFilter = Filter;
            UsbNetDeferEvent(Adapter, USBNET_EVENT_SET_RX_MODE);
            Request->DATA.SET_INFORMATION.BytesRead = sizeof(ULONG);
            return NDIS_STATUS_SUCCESS;
        }

        case OID_GEN_CURRENT_LOOKAHEAD:
            if (BufferLength < sizeof(ULONG))
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = sizeof(ULONG);
                return NDIS_STATUS_INVALID_LENGTH;
            }
            Request->DATA.SET_INFORMATION.BytesRead = sizeof(ULONG);
            return NDIS_STATUS_SUCCESS;

        case OID_802_3_MULTICAST_LIST:
            if (BufferLength % USBNET_ETH_ALEN)
                return NDIS_STATUS_INVALID_LENGTH;
            if (BufferLength > sizeof(Adapter->MulticastList))
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = sizeof(Adapter->MulticastList);
                return NDIS_STATUS_MULTICAST_FULL;
            }
            KeAcquireSpinLock(&Adapter->FilterLock, &OldIrql);
            NdisMoveMemory(Adapter->MulticastList, Buffer, BufferLength);
            Adapter->MulticastCount = BufferLength / USBNET_ETH_ALEN;
            KeReleaseSpinLock(&Adapter->FilterLock, OldIrql);
            UsbNetDeferEvent(Adapter, USBNET_EVENT_SET_RX_MODE);
            Request->DATA.SET_INFORMATION.BytesRead = BufferLength;
            return NDIS_STATUS_SUCCESS;

        case OID_GEN_INTERRUPT_MODERATION:
            return NDIS_STATUS_INVALID_DATA;

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

NDIS_STATUS
NTAPI
UsbNetOidRequest(_In_ NDIS_HANDLE MiniportAdapterContext, _In_ PNDIS_OID_REQUEST OidRequest)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;

    switch (OidRequest->RequestType)
    {
        case NdisRequestQueryInformation:
        case NdisRequestQueryStatistics:
            return UsbNetQuery(Adapter, OidRequest);
        case NdisRequestSetInformation:
            return UsbNetSet(Adapter, OidRequest);
        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

VOID
NTAPI
UsbNetCancelOidRequest(_In_ NDIS_HANDLE MiniportAdapterContext, _In_ PVOID RequestId)
{
    /* Nothing pends. */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(RequestId);
}
