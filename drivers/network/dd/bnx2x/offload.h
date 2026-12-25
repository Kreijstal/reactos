/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     NDIS 6.0 task offload declarations that ndis.h lacks
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * The layouts are those of the NDIS 6.0 DDK (revision 1 of NDIS_OFFLOAD and
 * NDIS_OFFLOAD_PARAMETERS). The per-packet unions match the NDIS 5 ones that
 * the NDIS 6 thunk copies through.
 */

#pragma once

#define NDIS_OFFLOAD_NOT_SUPPORTED                      0
#define NDIS_OFFLOAD_SUPPORTED                          1

#define NDIS_ENCAPSULATION_NOT_SUPPORTED                0x00000000
#define NDIS_ENCAPSULATION_NULL                         0x00000001
#define NDIS_ENCAPSULATION_IEEE_802_3                   0x00000002
#define NDIS_ENCAPSULATION_IEEE_802_3_P_AND_Q           0x00000004
#define NDIS_ENCAPSULATION_IEEE_802_3_P_AND_Q_IN_OOB    0x00000008
#define NDIS_ENCAPSULATION_IEEE_LLC_SNAP_ROUTED         0x00000010

typedef struct _NDIS_TCP_IP_CHECKSUM_OFFLOAD
{
    struct
    {
        ULONG Encapsulation;
        ULONG IpOptionsSupported:2;
        ULONG TcpOptionsSupported:2;
        ULONG TcpChecksum:2;
        ULONG UdpChecksum:2;
        ULONG IpChecksum:2;
    } IPv4Transmit;
    struct
    {
        ULONG Encapsulation;
        ULONG IpOptionsSupported:2;
        ULONG TcpOptionsSupported:2;
        ULONG TcpChecksum:2;
        ULONG UdpChecksum:2;
        ULONG IpChecksum:2;
    } IPv4Receive;
    struct
    {
        ULONG Encapsulation;
        ULONG IpExtensionHeadersSupported:2;
        ULONG TcpOptionsSupported:2;
        ULONG TcpChecksum:2;
        ULONG UdpChecksum:2;
    } IPv6Transmit;
    struct
    {
        ULONG Encapsulation;
        ULONG IpExtensionHeadersSupported:2;
        ULONG TcpOptionsSupported:2;
        ULONG TcpChecksum:2;
        ULONG UdpChecksum:2;
    } IPv6Receive;
} NDIS_TCP_IP_CHECKSUM_OFFLOAD, *PNDIS_TCP_IP_CHECKSUM_OFFLOAD;

typedef struct _NDIS_TCP_LARGE_SEND_OFFLOAD_V1
{
    struct
    {
        ULONG Encapsulation;
        ULONG MaxOffLoadSize;
        ULONG MinSegmentCount;
        ULONG TcpOptions:2;
        ULONG IpOptions:2;
    } IPv4;
} NDIS_TCP_LARGE_SEND_OFFLOAD_V1, *PNDIS_TCP_LARGE_SEND_OFFLOAD_V1;

typedef struct _NDIS_IPSEC_OFFLOAD_V1
{
    struct
    {
        ULONG Encapsulation;
        ULONG AhEspCombined;
        ULONG TransportTunnelCombined;
        ULONG IPv4Options;
        ULONG Flags;
    } Supported;
    struct
    {
        ULONG Md5:2;
        ULONG Sha_1:2;
        ULONG Transport:2;
        ULONG Tunnel:2;
        ULONG Send:2;
        ULONG Receive:2;
    } IPv4AH;
    struct
    {
        ULONG Des:2;
        ULONG Reserved:2;
        ULONG TripleDes:2;
        ULONG NullEsp:2;
        ULONG Transport:2;
        ULONG Tunnel:2;
        ULONG Send:2;
        ULONG Receive:2;
    } IPv4ESP;
} NDIS_IPSEC_OFFLOAD_V1, *PNDIS_IPSEC_OFFLOAD_V1;

typedef struct _NDIS_TCP_LARGE_SEND_OFFLOAD_V2
{
    struct
    {
        ULONG Encapsulation;
        ULONG MaxOffLoadSize;
        ULONG MinSegmentCount;
    } IPv4;
    struct
    {
        ULONG Encapsulation;
        ULONG MaxOffLoadSize;
        ULONG MinSegmentCount;
        ULONG IpExtensionHeadersSupported:2;
        ULONG TcpOptionsSupported:2;
    } IPv6;
} NDIS_TCP_LARGE_SEND_OFFLOAD_V2, *PNDIS_TCP_LARGE_SEND_OFFLOAD_V2;

/* ndis.h declares the typedef NDIS_OFFLOAD already */
struct _NDIS_OFFLOAD
{
    NDIS_OBJECT_HEADER Header;
    NDIS_TCP_IP_CHECKSUM_OFFLOAD Checksum;
    NDIS_TCP_LARGE_SEND_OFFLOAD_V1 LsoV1;
    NDIS_IPSEC_OFFLOAD_V1 IPsecV1;
    NDIS_TCP_LARGE_SEND_OFFLOAD_V2 LsoV2;
    ULONG Flags;
};

#ifndef NDIS_OFFLOAD_REVISION_1
#define NDIS_OFFLOAD_REVISION_1                         1
#endif
#define NDIS_SIZEOF_NDIS_OFFLOAD_REVISION_1             RTL_SIZEOF_THROUGH_FIELD(NDIS_OFFLOAD, Flags)

typedef struct _NDIS_OFFLOAD_PARAMETERS
{
    NDIS_OBJECT_HEADER Header;
    UCHAR IPv4Checksum;
    UCHAR TCPIPv4Checksum;
    UCHAR UDPIPv4Checksum;
    UCHAR TCPIPv6Checksum;
    UCHAR UDPIPv6Checksum;
    UCHAR LsoV1;
    UCHAR IPsecV1;
    UCHAR LsoV2IPv4;
    UCHAR LsoV2IPv6;
    UCHAR TcpConnectionIPv4;
    UCHAR TcpConnectionIPv6;
    ULONG Flags;
} NDIS_OFFLOAD_PARAMETERS, *PNDIS_OFFLOAD_PARAMETERS;

#define NDIS_OFFLOAD_PARAMETERS_REVISION_1              1
#define NDIS_SIZEOF_OFFLOAD_PARAMETERS_REVISION_1       RTL_SIZEOF_THROUGH_FIELD(NDIS_OFFLOAD_PARAMETERS, Flags)

#define NDIS_OFFLOAD_PARAMETERS_NO_CHANGE               0
#define NDIS_OFFLOAD_PARAMETERS_TX_RX_DISABLED          1
#define NDIS_OFFLOAD_PARAMETERS_TX_ENABLED_RX_DISABLED  2
#define NDIS_OFFLOAD_PARAMETERS_RX_ENABLED_TX_DISABLED  3
#define NDIS_OFFLOAD_PARAMETERS_TX_RX_ENABLED           4

#define NDIS_OFFLOAD_PARAMETERS_LSOV1_DISABLED          1
#define NDIS_OFFLOAD_PARAMETERS_LSOV1_ENABLED           2
#define NDIS_OFFLOAD_PARAMETERS_LSOV2_DISABLED          1
#define NDIS_OFFLOAD_PARAMETERS_LSOV2_ENABLED           2

typedef struct _NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES
{
    NDIS_OBJECT_HEADER Header;
    PNDIS_OFFLOAD DefaultOffloadConfiguration;
    PNDIS_OFFLOAD HardwareOffloadCapabilities;
    PVOID DefaultTcpConnectionOffloadConfiguration;
    PVOID TcpConnectionOffloadHardwareCapabilities;
} NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES, *PNDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES;

#define NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES_REVISION_1 1
#define NDIS_SIZEOF_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES_REVISION_1 \
    RTL_SIZEOF_THROUGH_FIELD(NDIS_MINIPORT_ADAPTER_OFFLOAD_ATTRIBUTES, TcpConnectionOffloadHardwareCapabilities)

/* NET_BUFFER_LIST information */
typedef struct _NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO
{
    union
    {
        struct
        {
            ULONG IsIPv4:1;
            ULONG IsIPv6:1;
            ULONG TcpChecksum:1;
            ULONG UdpChecksum:1;
            ULONG IpHeaderChecksum:1;
            ULONG Reserved:11;
            ULONG TcpHeaderOffset:10;
        } Transmit;
        struct
        {
            ULONG TcpChecksumFailed:1;
            ULONG UdpChecksumFailed:1;
            ULONG IpChecksumFailed:1;
            ULONG TcpChecksumSucceeded:1;
            ULONG UdpChecksumSucceeded:1;
            ULONG IpChecksumSucceeded:1;
            ULONG Loopback:1;
            ULONG TcpChecksumValueInvalid:1;
            ULONG IpChecksumValueInvalid:1;
        } Receive;
        PVOID Value;
    };
} NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO, *PNDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO;

#define NDIS_TCP_LARGE_SEND_OFFLOAD_V1_TYPE             0
#define NDIS_TCP_LARGE_SEND_OFFLOAD_V2_TYPE             1
#define NDIS_TCP_LARGE_SEND_OFFLOAD_IPv4                0
#define NDIS_TCP_LARGE_SEND_OFFLOAD_IPv6                1

typedef struct _NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO
{
    union
    {
        struct
        {
            ULONG Unused:30;
            ULONG Type:1;
            ULONG Reserved2:1;
        } Transmit;
        struct
        {
            ULONG MSS:20;
            ULONG TcpHeaderOffset:10;
            ULONG Type:1;
            ULONG Reserved2:1;
        } LsoV1Transmit;
        struct
        {
            ULONG TcpPayload:30;
            ULONG Type:1;
            ULONG Reserved2:1;
        } LsoV1TransmitComplete;
        struct
        {
            ULONG MSS:20;
            ULONG TcpHeaderOffset:10;
            ULONG Type:1;
            ULONG IPVersion:1;
        } LsoV2Transmit;
        struct
        {
            ULONG Reserved:30;
            ULONG Type:1;
            ULONG Reserved2:1;
        } LsoV2TransmitComplete;
        PVOID Value;
    };
} NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO, *PNDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO;

typedef struct _NDIS_NET_BUFFER_LIST_8021Q_INFO
{
    union
    {
        struct
        {
            UINT32 UserPriority:3;
            UINT32 CanonicalFormatId:1;
            UINT32 VlanId:12;
            UINT32 Reserved:16;
        } TagHeader;
        PVOID Value;
    };
} NDIS_NET_BUFFER_LIST_8021Q_INFO, *PNDIS_NET_BUFFER_LIST_8021Q_INFO;

#ifndef OID_GEN_VLAN_ID
#define OID_GEN_VLAN_ID                                 0x0001021C
#endif
