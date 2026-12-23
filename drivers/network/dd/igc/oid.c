/*
 * PROJECT:     ReactOS Intel I225/I226 Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     OID requests
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "igc.h"

#define NDEBUG
#include <debug.h>

const NDIS_OID IgcSupportedOids[] =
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
    OID_GEN_TRANSMIT_BUFFER_SPACE,
    OID_GEN_RECEIVE_BUFFER_SPACE,
    OID_GEN_TRANSMIT_BLOCK_SIZE,
    OID_GEN_RECEIVE_BLOCK_SIZE,
    OID_GEN_LINK_SPEED,
    OID_GEN_MEDIA_CONNECT_STATUS,
    OID_GEN_VENDOR_ID,
    OID_GEN_VENDOR_DESCRIPTION,
    OID_GEN_VENDOR_DRIVER_VERSION,
    OID_GEN_DRIVER_VERSION,
    OID_GEN_CURRENT_PACKET_FILTER,
    OID_GEN_MAC_OPTIONS,
    OID_GEN_STATISTICS,
    OID_GEN_XMIT_OK,
    OID_GEN_RCV_OK,
    OID_GEN_XMIT_ERROR,
    OID_GEN_RCV_ERROR,
    OID_GEN_RCV_NO_BUFFER,
    OID_GEN_DIRECTED_BYTES_XMIT,
    OID_GEN_DIRECTED_FRAMES_XMIT,
    OID_GEN_MULTICAST_BYTES_XMIT,
    OID_GEN_MULTICAST_FRAMES_XMIT,
    OID_GEN_BROADCAST_BYTES_XMIT,
    OID_GEN_BROADCAST_FRAMES_XMIT,
    OID_GEN_DIRECTED_BYTES_RCV,
    OID_GEN_DIRECTED_FRAMES_RCV,
    OID_GEN_MULTICAST_BYTES_RCV,
    OID_GEN_MULTICAST_FRAMES_RCV,
    OID_GEN_BROADCAST_BYTES_RCV,
    OID_GEN_BROADCAST_FRAMES_RCV,
    OID_802_3_PERMANENT_ADDRESS,
    OID_802_3_CURRENT_ADDRESS,
    OID_802_3_MULTICAST_LIST,
    OID_802_3_MAXIMUM_LIST_SIZE,
};
const ULONG IgcSupportedOidsLength = sizeof(IgcSupportedOids);

static ULONG64
IgcSum(
    _In_reads_(3) const ULONG64 *Counters)
{
    return Counters[IGC_DIRECTED] + Counters[IGC_MULTICAST] + Counters[IGC_BROADCAST];
}

static VOID
IgcQueryStatistics(
    _In_ PIGC_ADAPTER Adapter,
    _Out_ PNDIS_STATISTICS_INFO Info)
{
    RtlZeroMemory(Info, sizeof(*Info));
    Info->Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Info->Header.Revision = NDIS_STATISTICS_INFO_REVISION_1;
    Info->Header.Size = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
    Info->SupportedStatistics = NDIS_STATISTICS_FLAGS_VALID_DIRECTED_FRAMES_RCV |
                                NDIS_STATISTICS_FLAGS_VALID_MULTICAST_FRAMES_RCV |
                                NDIS_STATISTICS_FLAGS_VALID_BROADCAST_FRAMES_RCV |
                                NDIS_STATISTICS_FLAGS_VALID_BYTES_RCV |
                                NDIS_STATISTICS_FLAGS_VALID_RCV_DISCARDS |
                                NDIS_STATISTICS_FLAGS_VALID_RCV_ERROR |
                                NDIS_STATISTICS_FLAGS_VALID_DIRECTED_FRAMES_XMIT |
                                NDIS_STATISTICS_FLAGS_VALID_MULTICAST_FRAMES_XMIT |
                                NDIS_STATISTICS_FLAGS_VALID_BROADCAST_FRAMES_XMIT |
                                NDIS_STATISTICS_FLAGS_VALID_BYTES_XMIT |
                                NDIS_STATISTICS_FLAGS_VALID_XMIT_ERROR |
                                NDIS_STATISTICS_FLAGS_VALID_XMIT_DISCARDS |
                                NDIS_STATISTICS_FLAGS_VALID_DIRECTED_BYTES_RCV |
                                NDIS_STATISTICS_FLAGS_VALID_MULTICAST_BYTES_RCV |
                                NDIS_STATISTICS_FLAGS_VALID_BROADCAST_BYTES_RCV |
                                NDIS_STATISTICS_FLAGS_VALID_DIRECTED_BYTES_XMIT |
                                NDIS_STATISTICS_FLAGS_VALID_MULTICAST_BYTES_XMIT |
                                NDIS_STATISTICS_FLAGS_VALID_BROADCAST_BYTES_XMIT;

    Info->ifInDiscards = Adapter->RxNoBuffer + Adapter->Hw.Statistics.ReceiveMissed;
    Info->ifInErrors = Adapter->RxErrors + Adapter->Hw.Statistics.ReceiveErrors;
    Info->ifHCInOctets = IgcSum(Adapter->RxBytes);
    Info->ifHCInUcastPkts = Adapter->RxFrames[IGC_DIRECTED];
    Info->ifHCInMulticastPkts = Adapter->RxFrames[IGC_MULTICAST];
    Info->ifHCInBroadcastPkts = Adapter->RxFrames[IGC_BROADCAST];
    Info->ifHCInUcastOctets = Adapter->RxBytes[IGC_DIRECTED];
    Info->ifHCInMulticastOctets = Adapter->RxBytes[IGC_MULTICAST];
    Info->ifHCInBroadcastOctets = Adapter->RxBytes[IGC_BROADCAST];
    Info->ifOutErrors = Adapter->TxErrors;
    Info->ifHCOutOctets = IgcSum(Adapter->TxBytes);
    Info->ifHCOutUcastPkts = Adapter->TxFrames[IGC_DIRECTED];
    Info->ifHCOutMulticastPkts = Adapter->TxFrames[IGC_MULTICAST];
    Info->ifHCOutBroadcastPkts = Adapter->TxFrames[IGC_BROADCAST];
    Info->ifHCOutUcastOctets = Adapter->TxBytes[IGC_DIRECTED];
    Info->ifHCOutMulticastOctets = Adapter->TxBytes[IGC_MULTICAST];
    Info->ifHCOutBroadcastOctets = Adapter->TxBytes[IGC_BROADCAST];
}

static NDIS_STATUS
IgcQueryInformation(
    _In_ PIGC_ADAPTER Adapter,
    _Inout_ PNDIS_OID_REQUEST Request)
{
    static const CHAR Description[] = "Intel(R) Ethernet Controller I225/I226";
    PVOID Buffer = Request->DATA.QUERY_INFORMATION.InformationBuffer;
    ULONG BufferLength = Request->DATA.QUERY_INFORMATION.InformationBufferLength;
    NDIS_STATISTICS_INFO Statistics;
    ULONG64 Counter = 0;
    ULONG Value = 0;
    USHORT Version;
    const VOID *Source = &Value;
    ULONG Length = sizeof(Value);

    Request->DATA.QUERY_INFORMATION.BytesWritten = 0;
    Request->DATA.QUERY_INFORMATION.BytesNeeded = 0;

    switch (Request->DATA.QUERY_INFORMATION.Oid)
    {
        case OID_GEN_SUPPORTED_LIST:
            Source = IgcSupportedOids;
            Length = IgcSupportedOidsLength;
            break;

        case OID_GEN_HARDWARE_STATUS:
            Value = NdisHardwareStatusReady;
            break;

        case OID_GEN_MEDIA_SUPPORTED:
        case OID_GEN_MEDIA_IN_USE:
            Value = NdisMedium802_3;
            break;

        case OID_GEN_PHYSICAL_MEDIUM:
            Value = NdisPhysicalMedium802_3;
            break;

        case OID_GEN_MAXIMUM_LOOKAHEAD:
        case OID_GEN_MAXIMUM_FRAME_SIZE:
            Value = IGC_MTU;
            break;

        case OID_GEN_CURRENT_LOOKAHEAD:
            Value = Adapter->Lookahead;
            break;

        case OID_GEN_MAXIMUM_TOTAL_SIZE:
        case OID_GEN_TRANSMIT_BLOCK_SIZE:
        case OID_GEN_RECEIVE_BLOCK_SIZE:
            Value = IGC_MTU + IGC_HEADER_SIZE;
            break;

        case OID_GEN_TRANSMIT_BUFFER_SPACE:
            Value = IGC_TX_COUNT * IGC_BUFFER_SIZE;
            break;

        case OID_GEN_RECEIVE_BUFFER_SPACE:
            Value = IGC_RX_COUNT * IGC_BUFFER_SIZE;
            break;

        case OID_GEN_LINK_SPEED:
            /* In units of 100 bit/s */
            Value = (Adapter->Hw.LinkUp ? Adapter->Hw.Speed : 0) * 10000;
            break;

        case OID_GEN_MEDIA_CONNECT_STATUS:
            Value = Adapter->Hw.LinkUp ? NdisMediaStateConnected : NdisMediaStateDisconnected;
            break;

        case OID_GEN_VENDOR_ID:
            Value = Adapter->PermanentAddress[0] | (Adapter->PermanentAddress[1] << 8) |
                    (Adapter->PermanentAddress[2] << 16);
            break;

        case OID_GEN_VENDOR_DESCRIPTION:
            Source = Description;
            Length = sizeof(Description);
            break;

        case OID_GEN_VENDOR_DRIVER_VERSION:
            Value = 0x00010000;
            break;

        case OID_GEN_DRIVER_VERSION:
            Version = (6 << 8) | 20;
            Source = &Version;
            Length = sizeof(Version);
            break;

        case OID_GEN_CURRENT_PACKET_FILTER:
            Value = Adapter->PacketFilter;
            break;

        case OID_GEN_MAC_OPTIONS:
            Value = IGC_MAC_OPTIONS;
            break;

        case OID_802_3_PERMANENT_ADDRESS:
            Source = Adapter->PermanentAddress;
            Length = IGC_MAC_LENGTH;
            break;

        case OID_802_3_CURRENT_ADDRESS:
            Source = Adapter->Hw.MacAddress;
            Length = IGC_MAC_LENGTH;
            break;

        case OID_802_3_MULTICAST_LIST:
            Source = Adapter->MulticastList;
            Length = Adapter->MulticastCount * IGC_MAC_LENGTH;
            break;

        case OID_802_3_MAXIMUM_LIST_SIZE:
            Value = IGC_MAX_MULTICAST;
            break;

        case OID_GEN_STATISTICS:
            IgcQueryStatistics(Adapter, &Statistics);
            Source = &Statistics;
            Length = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
            break;

        case OID_GEN_XMIT_OK:
            Counter = IgcSum(Adapter->TxFrames);
            Source = &Counter;
            break;

        case OID_GEN_RCV_OK:
            Counter = IgcSum(Adapter->RxFrames);
            Source = &Counter;
            break;

        case OID_GEN_XMIT_ERROR:
            Counter = Adapter->TxErrors;
            Source = &Counter;
            break;

        case OID_GEN_RCV_ERROR:
            Counter = Adapter->RxErrors + Adapter->Hw.Statistics.ReceiveErrors;
            Source = &Counter;
            break;

        case OID_GEN_RCV_NO_BUFFER:
            Counter = Adapter->RxNoBuffer + Adapter->Hw.Statistics.ReceiveMissed;
            Source = &Counter;
            break;

#define IGC_COUNTER(Oid, Field, Kind) \
        case Oid: \
            Counter = Adapter->Field[Kind]; \
            Source = &Counter; \
            break;
        IGC_COUNTER(OID_GEN_DIRECTED_BYTES_XMIT, TxBytes, IGC_DIRECTED)
        IGC_COUNTER(OID_GEN_DIRECTED_FRAMES_XMIT, TxFrames, IGC_DIRECTED)
        IGC_COUNTER(OID_GEN_MULTICAST_BYTES_XMIT, TxBytes, IGC_MULTICAST)
        IGC_COUNTER(OID_GEN_MULTICAST_FRAMES_XMIT, TxFrames, IGC_MULTICAST)
        IGC_COUNTER(OID_GEN_BROADCAST_BYTES_XMIT, TxBytes, IGC_BROADCAST)
        IGC_COUNTER(OID_GEN_BROADCAST_FRAMES_XMIT, TxFrames, IGC_BROADCAST)
        IGC_COUNTER(OID_GEN_DIRECTED_BYTES_RCV, RxBytes, IGC_DIRECTED)
        IGC_COUNTER(OID_GEN_DIRECTED_FRAMES_RCV, RxFrames, IGC_DIRECTED)
        IGC_COUNTER(OID_GEN_MULTICAST_BYTES_RCV, RxBytes, IGC_MULTICAST)
        IGC_COUNTER(OID_GEN_MULTICAST_FRAMES_RCV, RxFrames, IGC_MULTICAST)
        IGC_COUNTER(OID_GEN_BROADCAST_BYTES_RCV, RxBytes, IGC_BROADCAST)
        IGC_COUNTER(OID_GEN_BROADCAST_FRAMES_RCV, RxFrames, IGC_BROADCAST)
#undef IGC_COUNTER

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }

    if (Source == &Counter)
    {
        /* A counter fits into 4 bytes too. BytesNeeded tells of the 8 then. */
        Length = BufferLength < sizeof(ULONG64) ? sizeof(ULONG) : sizeof(ULONG64);
        Request->DATA.QUERY_INFORMATION.BytesNeeded = sizeof(ULONG64);
    }

    if (BufferLength < Length)
    {
        Request->DATA.QUERY_INFORMATION.BytesNeeded = Length;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }

    RtlCopyMemory(Buffer, Source, Length);
    Request->DATA.QUERY_INFORMATION.BytesWritten = Length;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS
IgcSetInformation(
    _In_ PIGC_ADAPTER Adapter,
    _Inout_ PNDIS_OID_REQUEST Request)
{
    PVOID Buffer = Request->DATA.SET_INFORMATION.InformationBuffer;
    ULONG Length = Request->DATA.SET_INFORMATION.InformationBufferLength;
    KIRQL OldIrql;
    ULONG Value;

    Request->DATA.SET_INFORMATION.BytesRead = 0;
    Request->DATA.SET_INFORMATION.BytesNeeded = 0;

    switch (Request->DATA.SET_INFORMATION.Oid)
    {
        case OID_GEN_CURRENT_PACKET_FILTER:
        case OID_GEN_CURRENT_LOOKAHEAD:
            if (Length < sizeof(ULONG))
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = sizeof(ULONG);
                return NDIS_STATUS_INVALID_LENGTH;
            }
            RtlCopyMemory(&Value, Buffer, sizeof(Value));
            Length = sizeof(Value);

            if (Request->DATA.SET_INFORMATION.Oid == OID_GEN_CURRENT_LOOKAHEAD)
            {
                /* The whole frame is always there */
                if (Value > IGC_MTU)
                    return NDIS_STATUS_INVALID_DATA;
                Adapter->Lookahead = Value;
                break;
            }

            if (Value & ~IGC_SUPPORTED_FILTERS)
                return NDIS_STATUS_NOT_SUPPORTED;
            KeAcquireSpinLock(&Adapter->RxLock, &OldIrql);
            Adapter->PacketFilter = Value;
            if (Adapter->Ready)
                IgcSetFilter(Adapter);
            KeReleaseSpinLock(&Adapter->RxLock, OldIrql);
            break;

        case OID_802_3_MULTICAST_LIST:
            if (Length % IGC_MAC_LENGTH != 0)
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = Length - Length % IGC_MAC_LENGTH;
                return NDIS_STATUS_INVALID_LENGTH;
            }
            if (Length > sizeof(Adapter->MulticastList))
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = sizeof(Adapter->MulticastList);
                return NDIS_STATUS_MULTICAST_FULL;
            }
            KeAcquireSpinLock(&Adapter->RxLock, &OldIrql);
            RtlCopyMemory(Adapter->MulticastList, Buffer, Length);
            Adapter->MulticastCount = Length / IGC_MAC_LENGTH;
            if (Adapter->Ready)
                IgcSetFilter(Adapter);
            KeReleaseSpinLock(&Adapter->RxLock, OldIrql);
            break;

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }

    Request->DATA.SET_INFORMATION.BytesRead = Length;
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS NTAPI
IgcOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _Inout_ PNDIS_OID_REQUEST OidRequest)
{
    switch (OidRequest->RequestType)
    {
        case NdisRequestQueryInformation:
        case NdisRequestQueryStatistics:
            return IgcQueryInformation(MiniportAdapterContext, OidRequest);

        case NdisRequestSetInformation:
            return IgcSetInformation(MiniportAdapterContext, OidRequest);

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

VOID NTAPI
IgcCancelOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID RequestId)
{
    /* No request is ever left pending */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(RequestId);
}
