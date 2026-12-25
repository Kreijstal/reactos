/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     OID requests
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "nic.h"

#define NDEBUG
#include <debug.h>

const NDIS_OID Bnx2xSupportedOids[] =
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
    OID_GEN_VLAN_ID,
    OID_TCP_OFFLOAD_PARAMETERS,
    OID_TCP_OFFLOAD_CURRENT_CONFIG,
    OID_TCP_OFFLOAD_HARDWARE_CAPABILITIES,
};
const ULONG Bnx2xSupportedOidsLength = sizeof(Bnx2xSupportedOids);

ULONG
Bnx2xMacOptions(
    _In_ PBNX2X_ADAPTER Adapter)
{
    ULONG Options = BNX2X_MAC_OPTIONS;

    if (Adapter->PriorityVlan & BNX2X_PRIORITY)
        Options |= NDIS_MAC_OPTION_8021P_PRIORITY;
    if (Adapter->PriorityVlan & BNX2X_VLAN)
        Options |= NDIS_MAC_OPTION_8021Q_VLAN;
    return Options;
}

/* The offloads of Offloads (BNX2X_TX_IP4 and so on) as NDIS describes them */
VOID
Bnx2xFillOffload(
    _In_ PBNX2X_ADAPTER Adapter,
    _Out_ PNDIS_OFFLOAD Offload,
    _In_ ULONG Offloads)
{
#define BNX2X_ON(Bits) ((Offloads & (Bits)) ? NDIS_OFFLOAD_SUPPORTED : NDIS_OFFLOAD_NOT_SUPPORTED)
#define BNX2X_ENCAPSULATION(Bits) \
    ((Offloads & (Bits)) ? NDIS_ENCAPSULATION_IEEE_802_3 : NDIS_ENCAPSULATION_NOT_SUPPORTED)
    UNREFERENCED_PARAMETER(Adapter);

    RtlZeroMemory(Offload, sizeof(*Offload));
    Offload->Header.Type = NDIS_OBJECT_TYPE_OFFLOAD;
    Offload->Header.Revision = NDIS_OFFLOAD_REVISION_1;
    Offload->Header.Size = NDIS_SIZEOF_NDIS_OFFLOAD_REVISION_1;

    Offload->Checksum.IPv4Transmit.Encapsulation = BNX2X_ENCAPSULATION(BNX2X_TX_IP4 | BNX2X_TX_TCP4 | BNX2X_TX_UDP4);
    Offload->Checksum.IPv4Transmit.IpOptionsSupported = BNX2X_ON(BNX2X_TX_IP4 | BNX2X_TX_TCP4 | BNX2X_TX_UDP4);
    Offload->Checksum.IPv4Transmit.TcpOptionsSupported = BNX2X_ON(BNX2X_TX_TCP4);
    Offload->Checksum.IPv4Transmit.TcpChecksum = BNX2X_ON(BNX2X_TX_TCP4);
    Offload->Checksum.IPv4Transmit.UdpChecksum = BNX2X_ON(BNX2X_TX_UDP4);
    Offload->Checksum.IPv4Transmit.IpChecksum = BNX2X_ON(BNX2X_TX_IP4);

    Offload->Checksum.IPv4Receive.Encapsulation = BNX2X_ENCAPSULATION(BNX2X_RX_IP4 | BNX2X_RX_TCP4 | BNX2X_RX_UDP4);
    Offload->Checksum.IPv4Receive.IpOptionsSupported = BNX2X_ON(BNX2X_RX_IP4 | BNX2X_RX_TCP4 | BNX2X_RX_UDP4);
    Offload->Checksum.IPv4Receive.TcpOptionsSupported = BNX2X_ON(BNX2X_RX_TCP4);
    Offload->Checksum.IPv4Receive.TcpChecksum = BNX2X_ON(BNX2X_RX_TCP4);
    Offload->Checksum.IPv4Receive.UdpChecksum = BNX2X_ON(BNX2X_RX_UDP4);
    Offload->Checksum.IPv4Receive.IpChecksum = BNX2X_ON(BNX2X_RX_IP4);

    /* Extension headers are not offloaded */
    Offload->Checksum.IPv6Transmit.Encapsulation = BNX2X_ENCAPSULATION(BNX2X_TX_TCP6 | BNX2X_TX_UDP6);
    Offload->Checksum.IPv6Transmit.TcpOptionsSupported = BNX2X_ON(BNX2X_TX_TCP6);
    Offload->Checksum.IPv6Transmit.TcpChecksum = BNX2X_ON(BNX2X_TX_TCP6);
    Offload->Checksum.IPv6Transmit.UdpChecksum = BNX2X_ON(BNX2X_TX_UDP6);

    Offload->Checksum.IPv6Receive.Encapsulation = BNX2X_ENCAPSULATION(BNX2X_RX_TCP6 | BNX2X_RX_UDP6);
    Offload->Checksum.IPv6Receive.TcpOptionsSupported = BNX2X_ON(BNX2X_RX_TCP6);
    Offload->Checksum.IPv6Receive.TcpChecksum = BNX2X_ON(BNX2X_RX_TCP6);
    Offload->Checksum.IPv6Receive.UdpChecksum = BNX2X_ON(BNX2X_RX_UDP6);

    if (Offloads & BNX2X_LSO1)
    {
        Offload->LsoV1.IPv4.Encapsulation = NDIS_ENCAPSULATION_IEEE_802_3;
        Offload->LsoV1.IPv4.MaxOffLoadSize = BNX2X_LSO_MAX_OFFLOAD;
        Offload->LsoV1.IPv4.MinSegmentCount = BNX2X_LSO_MIN_SEGMENTS;
        Offload->LsoV1.IPv4.TcpOptions = NDIS_OFFLOAD_SUPPORTED;
        Offload->LsoV1.IPv4.IpOptions = NDIS_OFFLOAD_SUPPORTED;
    }
    if (Offloads & BNX2X_LSO2_4)
    {
        Offload->LsoV2.IPv4.Encapsulation = NDIS_ENCAPSULATION_IEEE_802_3;
        Offload->LsoV2.IPv4.MaxOffLoadSize = BNX2X_LSO_MAX_OFFLOAD;
        Offload->LsoV2.IPv4.MinSegmentCount = BNX2X_LSO_MIN_SEGMENTS;
    }
    if (Offloads & BNX2X_LSO2_6)
    {
        Offload->LsoV2.IPv6.Encapsulation = NDIS_ENCAPSULATION_IEEE_802_3;
        Offload->LsoV2.IPv6.MaxOffLoadSize = BNX2X_LSO_MAX_OFFLOAD;
        Offload->LsoV2.IPv6.MinSegmentCount = BNX2X_LSO_MIN_SEGMENTS;
        Offload->LsoV2.IPv6.TcpOptionsSupported = NDIS_OFFLOAD_SUPPORTED;
    }
#undef BNX2X_ON
#undef BNX2X_ENCAPSULATION
}

/* Tells the protocols of the offloads now enabled */
static VOID
Bnx2xIndicateOffloads(
    _In_ PBNX2X_ADAPTER Adapter)
{
    NDIS_STATUS_INDICATION Indication;
    NDIS_OFFLOAD Offload;

    Bnx2xFillOffload(Adapter, &Offload, Adapter->Offloads);
    RtlZeroMemory(&Indication, sizeof(Indication));
    Indication.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    Indication.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    Indication.Header.Size = sizeof(Indication);
    Indication.SourceHandle = Adapter->MiniportHandle;
    Indication.StatusCode = NDIS_STATUS_TASK_OFFLOAD_CURRENT_CONFIG;
    Indication.StatusBuffer = &Offload;
    Indication.StatusBufferSize = sizeof(Offload);
    NdisMIndicateStatusEx(Adapter->MiniportHandle, &Indication);
}

/* One setting of NDIS_OFFLOAD_PARAMETERS for a checksum */
static ULONG
Bnx2xChecksumParameter(
    _In_ ULONG Offloads,
    _In_ UCHAR Parameter,
    _In_ ULONG Transmit,
    _In_ ULONG Receive)
{
    switch (Parameter)
    {
        case NDIS_OFFLOAD_PARAMETERS_TX_RX_DISABLED:
            return Offloads & ~(Transmit | Receive);
        case NDIS_OFFLOAD_PARAMETERS_TX_ENABLED_RX_DISABLED:
            return (Offloads & ~Receive) | Transmit;
        case NDIS_OFFLOAD_PARAMETERS_RX_ENABLED_TX_DISABLED:
            return (Offloads & ~Transmit) | Receive;
        case NDIS_OFFLOAD_PARAMETERS_TX_RX_ENABLED:
            return Offloads | Transmit | Receive;
        default:
            return Offloads;
    }
}

/* One setting of NDIS_OFFLOAD_PARAMETERS for a large send */
static ULONG
Bnx2xLargeSendParameter(
    _In_ ULONG Offloads,
    _In_ UCHAR Parameter,
    _In_ ULONG Offload)
{
    if (Parameter == NDIS_OFFLOAD_PARAMETERS_LSOV1_DISABLED)
        return Offloads & ~Offload;
    if (Parameter == NDIS_OFFLOAD_PARAMETERS_LSOV1_ENABLED)
        return Offloads | Offload;
    return Offloads;
}

static NDIS_STATUS
Bnx2xSetOffloadParameters(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ PNDIS_OFFLOAD_PARAMETERS Parameters)
{
    ULONG Offloads = Adapter->Offloads;

    if (Parameters->Header.Type != NDIS_OBJECT_TYPE_DEFAULT ||
        Parameters->Header.Revision < NDIS_OFFLOAD_PARAMETERS_REVISION_1 ||
        Parameters->Header.Size < NDIS_SIZEOF_OFFLOAD_PARAMETERS_REVISION_1)
    {
        return NDIS_STATUS_INVALID_DATA;
    }

    /* Neither IPsec nor TCP chimney */
    if ((Parameters->IPsecV1 != NDIS_OFFLOAD_PARAMETERS_NO_CHANGE &&
         Parameters->IPsecV1 != NDIS_OFFLOAD_PARAMETERS_TX_RX_DISABLED) ||
        (Parameters->TcpConnectionIPv4 != NDIS_OFFLOAD_PARAMETERS_NO_CHANGE &&
         Parameters->TcpConnectionIPv4 != NDIS_OFFLOAD_PARAMETERS_TX_RX_DISABLED) ||
        (Parameters->TcpConnectionIPv6 != NDIS_OFFLOAD_PARAMETERS_NO_CHANGE &&
         Parameters->TcpConnectionIPv6 != NDIS_OFFLOAD_PARAMETERS_TX_RX_DISABLED))
    {
        return NDIS_STATUS_NOT_SUPPORTED;
    }

    Offloads = Bnx2xChecksumParameter(Offloads, Parameters->IPv4Checksum, BNX2X_TX_IP4, BNX2X_RX_IP4);
    Offloads = Bnx2xChecksumParameter(Offloads, Parameters->TCPIPv4Checksum, BNX2X_TX_TCP4, BNX2X_RX_TCP4);
    Offloads = Bnx2xChecksumParameter(Offloads, Parameters->UDPIPv4Checksum, BNX2X_TX_UDP4, BNX2X_RX_UDP4);
    Offloads = Bnx2xChecksumParameter(Offloads, Parameters->TCPIPv6Checksum, BNX2X_TX_TCP6, BNX2X_RX_TCP6);
    Offloads = Bnx2xChecksumParameter(Offloads, Parameters->UDPIPv6Checksum, BNX2X_TX_UDP6, BNX2X_RX_UDP6);
    Offloads = Bnx2xLargeSendParameter(Offloads, Parameters->LsoV1, BNX2X_LSO1);
    Offloads = Bnx2xLargeSendParameter(Offloads, Parameters->LsoV2IPv4, BNX2X_LSO2_4);
    Offloads = Bnx2xLargeSendParameter(Offloads, Parameters->LsoV2IPv6, BNX2X_LSO2_6);

    DbgPrint("bnx2x: offloads 0x%04lx, were 0x%04lx\n", Offloads, Adapter->Offloads);
    InterlockedExchange((PLONG)&Adapter->Offloads, (LONG)Offloads);
    Bnx2xIndicateOffloads(Adapter);
    return NDIS_STATUS_SUCCESS;
}

static ULONG64
Bnx2xSum(
    _In_reads_(3) const ULONG64 *Counters)
{
    return Counters[BNX2X_DIRECTED] + Counters[BNX2X_MULTICAST] + Counters[BNX2X_BROADCAST];
}

static VOID
Bnx2xQueryStatistics(
    _In_ PBNX2X_ADAPTER Adapter,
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

    Info->ifInDiscards = Adapter->RxNoBuffer;
    Info->ifInErrors = Adapter->RxErrors;
    Info->ifHCInOctets = Bnx2xSum(Adapter->RxBytes);
    Info->ifHCInUcastPkts = Adapter->RxFrames[BNX2X_DIRECTED];
    Info->ifHCInMulticastPkts = Adapter->RxFrames[BNX2X_MULTICAST];
    Info->ifHCInBroadcastPkts = Adapter->RxFrames[BNX2X_BROADCAST];
    Info->ifHCInUcastOctets = Adapter->RxBytes[BNX2X_DIRECTED];
    Info->ifHCInMulticastOctets = Adapter->RxBytes[BNX2X_MULTICAST];
    Info->ifHCInBroadcastOctets = Adapter->RxBytes[BNX2X_BROADCAST];
    Info->ifOutErrors = Adapter->TxErrors;
    Info->ifHCOutOctets = Bnx2xSum(Adapter->TxBytes);
    Info->ifHCOutUcastPkts = Adapter->TxFrames[BNX2X_DIRECTED];
    Info->ifHCOutMulticastPkts = Adapter->TxFrames[BNX2X_MULTICAST];
    Info->ifHCOutBroadcastPkts = Adapter->TxFrames[BNX2X_BROADCAST];
    Info->ifHCOutUcastOctets = Adapter->TxBytes[BNX2X_DIRECTED];
    Info->ifHCOutMulticastOctets = Adapter->TxBytes[BNX2X_MULTICAST];
    Info->ifHCOutBroadcastOctets = Adapter->TxBytes[BNX2X_BROADCAST];
}

static NDIS_STATUS
Bnx2xQueryInformation(
    _In_ PBNX2X_ADAPTER Adapter,
    _Inout_ PNDIS_OID_REQUEST Request)
{
    static const CHAR Description[] = "Broadcom NetXtreme II BCM578xx 10 Gigabit Ethernet";
    PVOID Buffer = Request->DATA.QUERY_INFORMATION.InformationBuffer;
    ULONG BufferLength = Request->DATA.QUERY_INFORMATION.InformationBufferLength;
    NDIS_STATISTICS_INFO Statistics;
    NDIS_OFFLOAD Offload;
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
            Source = Bnx2xSupportedOids;
            Length = Bnx2xSupportedOidsLength;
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
            Value = Adapter->Mtu;
            break;

        case OID_GEN_CURRENT_LOOKAHEAD:
            Value = Adapter->Lookahead;
            break;

        case OID_GEN_MAXIMUM_TOTAL_SIZE:
        case OID_GEN_TRANSMIT_BLOCK_SIZE:
        case OID_GEN_RECEIVE_BLOCK_SIZE:
            Value = Adapter->Mtu + BNX2X_HEADER_SIZE;
            break;

        case OID_GEN_TRANSMIT_BUFFER_SPACE:
            Value = BNX2X_TX_COUNT * Adapter->BufferSize;
            break;

        case OID_GEN_RECEIVE_BUFFER_SPACE:
            Value = Adapter->RxPosted * Adapter->BufferSize;
            break;

        case OID_GEN_VLAN_ID:
            if (!(Adapter->PriorityVlan & BNX2X_VLAN))
                return NDIS_STATUS_NOT_SUPPORTED;
            Value = Adapter->VlanId;
            break;

        case OID_TCP_OFFLOAD_CURRENT_CONFIG:
        case OID_TCP_OFFLOAD_HARDWARE_CAPABILITIES:
            Bnx2xFillOffload(Adapter, &Offload,
                             Request->DATA.QUERY_INFORMATION.Oid == OID_TCP_OFFLOAD_CURRENT_CONFIG ?
                                 Adapter->Offloads : BNX2X_ALL_OFFLOADS);
            Source = &Offload;
            Length = sizeof(Offload);
            break;

        case OID_GEN_LINK_SPEED:
            /* In units of 100 bit/s */
            Value = (Adapter->LinkUp ? Adapter->IndicatedSpeed : 0) * 10000;
            break;

        case OID_GEN_MEDIA_CONNECT_STATUS:
            Value = Adapter->LinkUp ? NdisMediaStateConnected : NdisMediaStateDisconnected;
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
            Value = Bnx2xMacOptions(Adapter);
            break;

        case OID_802_3_PERMANENT_ADDRESS:
            Source = Adapter->PermanentAddress;
            Length = ETH_ALEN;
            break;

        case OID_802_3_CURRENT_ADDRESS:
            Source = Adapter->CurrentAddress;
            Length = ETH_ALEN;
            break;

        case OID_802_3_MULTICAST_LIST:
            Source = Adapter->MulticastList;
            Length = Adapter->MulticastCount * ETH_ALEN;
            break;

        case OID_802_3_MAXIMUM_LIST_SIZE:
            Value = BNX2X_MAX_MULTICAST;
            break;

        case OID_GEN_STATISTICS:
            Bnx2xQueryStatistics(Adapter, &Statistics);
            Source = &Statistics;
            Length = NDIS_SIZEOF_STATISTICS_INFO_REVISION_1;
            break;

        case OID_GEN_XMIT_OK:
            Counter = Bnx2xSum(Adapter->TxFrames);
            Source = &Counter;
            break;

        case OID_GEN_RCV_OK:
            Counter = Bnx2xSum(Adapter->RxFrames);
            Source = &Counter;
            break;

        case OID_GEN_XMIT_ERROR:
            Counter = Adapter->TxErrors;
            Source = &Counter;
            break;

        case OID_GEN_RCV_ERROR:
            Counter = Adapter->RxErrors;
            Source = &Counter;
            break;

        case OID_GEN_RCV_NO_BUFFER:
            Counter = Adapter->RxNoBuffer;
            Source = &Counter;
            break;

#define BNX2X_COUNTER(Oid, Field, Kind) \
        case Oid: \
            Counter = Adapter->Field[Kind]; \
            Source = &Counter; \
            break;
        BNX2X_COUNTER(OID_GEN_DIRECTED_BYTES_XMIT, TxBytes, BNX2X_DIRECTED)
        BNX2X_COUNTER(OID_GEN_DIRECTED_FRAMES_XMIT, TxFrames, BNX2X_DIRECTED)
        BNX2X_COUNTER(OID_GEN_MULTICAST_BYTES_XMIT, TxBytes, BNX2X_MULTICAST)
        BNX2X_COUNTER(OID_GEN_MULTICAST_FRAMES_XMIT, TxFrames, BNX2X_MULTICAST)
        BNX2X_COUNTER(OID_GEN_BROADCAST_BYTES_XMIT, TxBytes, BNX2X_BROADCAST)
        BNX2X_COUNTER(OID_GEN_BROADCAST_FRAMES_XMIT, TxFrames, BNX2X_BROADCAST)
        BNX2X_COUNTER(OID_GEN_DIRECTED_BYTES_RCV, RxBytes, BNX2X_DIRECTED)
        BNX2X_COUNTER(OID_GEN_DIRECTED_FRAMES_RCV, RxFrames, BNX2X_DIRECTED)
        BNX2X_COUNTER(OID_GEN_MULTICAST_BYTES_RCV, RxBytes, BNX2X_MULTICAST)
        BNX2X_COUNTER(OID_GEN_MULTICAST_FRAMES_RCV, RxFrames, BNX2X_MULTICAST)
        BNX2X_COUNTER(OID_GEN_BROADCAST_BYTES_RCV, RxBytes, BNX2X_BROADCAST)
        BNX2X_COUNTER(OID_GEN_BROADCAST_FRAMES_RCV, RxFrames, BNX2X_BROADCAST)
#undef BNX2X_COUNTER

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
Bnx2xSetInformation(
    _In_ PBNX2X_ADAPTER Adapter,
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
                if (Value > Adapter->Mtu)
                    return NDIS_STATUS_INVALID_DATA;
                Adapter->Lookahead = Value;
                break;
            }

            if (Value & ~BNX2X_SUPPORTED_FILTERS)
                return NDIS_STATUS_NOT_SUPPORTED;
            /* The thread sends the ramrod */
            KeAcquireSpinLock(&Adapter->RxLock, &OldIrql);
            Adapter->PacketFilter = Value;
            KeReleaseSpinLock(&Adapter->RxLock, OldIrql);
            InterlockedExchange(&Adapter->FilterChanged, TRUE);
            Bnx2xWakeThread(Adapter);
            break;

        case OID_802_3_MULTICAST_LIST:
            if (Length % ETH_ALEN != 0)
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = Length - Length % ETH_ALEN;
                return NDIS_STATUS_INVALID_LENGTH;
            }
            if (Length > sizeof(Adapter->MulticastList))
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = sizeof(Adapter->MulticastList);
                return NDIS_STATUS_MULTICAST_FULL;
            }
            /* Remembered only: with multicast frames wanted, all are received */
            KeAcquireSpinLock(&Adapter->RxLock, &OldIrql);
            RtlCopyMemory(Adapter->MulticastList, Buffer, Length);
            Adapter->MulticastCount = Length / ETH_ALEN;
            KeReleaseSpinLock(&Adapter->RxLock, OldIrql);
            break;

        case OID_GEN_VLAN_ID:
            if (!(Adapter->PriorityVlan & BNX2X_VLAN))
                return NDIS_STATUS_NOT_SUPPORTED;
            if (Length < sizeof(ULONG))
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = sizeof(ULONG);
                return NDIS_STATUS_INVALID_LENGTH;
            }
            RtlCopyMemory(&Value, Buffer, sizeof(Value));
            Length = sizeof(Value);
            if (Value > 4094)
                return NDIS_STATUS_INVALID_DATA;
            /* Frames of other VLANs are dropped from now on */
            DbgPrint("bnx2x: VLAN ID %lu\n", Value);
            InterlockedExchange((PLONG)&Adapter->VlanId, (LONG)Value);
            break;

        case OID_TCP_OFFLOAD_PARAMETERS:
        {
            NDIS_STATUS Status;

            if (Length < NDIS_SIZEOF_OFFLOAD_PARAMETERS_REVISION_1)
            {
                Request->DATA.SET_INFORMATION.BytesNeeded = NDIS_SIZEOF_OFFLOAD_PARAMETERS_REVISION_1;
                return NDIS_STATUS_INVALID_LENGTH;
            }
            Status = Bnx2xSetOffloadParameters(Adapter, Buffer);
            if (Status != NDIS_STATUS_SUCCESS)
                return Status;
            break;
        }

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }

    Request->DATA.SET_INFORMATION.BytesRead = Length;
    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS NTAPI
Bnx2xOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _Inout_ PNDIS_OID_REQUEST OidRequest)
{
    switch (OidRequest->RequestType)
    {
        case NdisRequestQueryInformation:
        case NdisRequestQueryStatistics:
            return Bnx2xQueryInformation(MiniportAdapterContext, OidRequest);

        case NdisRequestSetInformation:
            return Bnx2xSetInformation(MiniportAdapterContext, OidRequest);

        default:
            return NDIS_STATUS_NOT_SUPPORTED;
    }
}

VOID NTAPI
Bnx2xCancelOidRequest(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID RequestId)
{
    /* No request is ever left pending */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(RequestId);
}
