/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS TCP/IP protocol driver
 * FILE:        transport/rawip/rawip.c
 * PURPOSE:     User Datagram Protocol routines
 * PROGRAMMERS: Casper S. Hornstrup (chorns@users.sourceforge.net)
 * REVISIONS:
 *   CSH 01/08-2000 Created
 */

#include "precomp.h"

/* Silence the TCPIP-* trace prints below by default; comment out the
 * "#define NDEBUG" to re-enable. */
#define NDEBUG
#undef UNIMPLEMENTED
#include <reactos/debug.h>

static volatile LONG IPv4NextId;

NTSTATUS AddGenericHeaderIPv4(
    PADDRESS_FILE AddrFile,
    PIP_ADDRESS RemoteAddress,
    USHORT RemotePort,
    PIP_ADDRESS LocalAddress,
    USHORT LocalPort,
    PIP_PACKET IPPacket,
    UINT DataLength,
    UINT Protocol,
    UINT ExtraLength,
    PVOID *NextHeader )
/*
 * FUNCTION: Adds an IPv4 and RawIp header to an IP packet
 * ARGUMENTS:
 *     SendRequest  = Pointer to send request
 *     LocalAddress = Pointer to our local address
 *     LocalPort    = The port we send this datagram from
 *     IPPacket     = Pointer to IP packet
 * RETURNS:
 *     Status of operation
 */
{
    PIPv4_HEADER IPHeader;
    ULONG BufferSize;

    TI_DbgPrint(MID_TRACE, ("Packet: %x NdisPacket %x\n",
			    IPPacket, IPPacket->NdisPacket));

    BufferSize = sizeof(IPv4_HEADER) + ExtraLength;

    GetDataPtr( IPPacket->NdisPacket,
		0,
		(PCHAR *)&IPPacket->Header,
		&IPPacket->TotalSize );
    IPPacket->MappedHeader = TRUE;

    IPPacket->HeaderSize = sizeof(IPv4_HEADER);

    TI_DbgPrint(MAX_TRACE, ("Allocated %d bytes for headers at 0x%X.\n",
			    BufferSize, IPPacket->Header));
    TI_DbgPrint(MAX_TRACE, ("Packet total length %d\n", IPPacket->TotalSize));

    /* Build IPv4 header */
    IPHeader = (PIPv4_HEADER)IPPacket->Header;
    /* Version = 4, Length = 5 DWORDs */
    IPHeader->VerIHL = 0x45;
    /* Normal Type-of-Service */
    IPHeader->Tos = 0;
    /* Length of header and data */
    IPHeader->TotalLength = WH2N((USHORT)IPPacket->TotalSize);
    /* Identification: unique among the datagrams in flight to a host, or
     * the receiver reassembles fragments of different datagrams into one
     * (RFC 791). Random() only alternates between two values */
    IPHeader->Id = WH2N((USHORT)InterlockedIncrement(&IPv4NextId));
    /* One fragment at offset 0, which may not be fragmented if the address
     * object says so (IP_DONTFRAGMENT) */
    IPHeader->FlagsFragOfs = AddrFile->Options.DF ? WH2N(IPv4_DF_MASK) : 0;
    /* Time-to-Live: a multicast datagram has the multicast one
     * (IP_MULTICAST_TTL) */
    if ((DN2H(RemoteAddress->Address.IPv4Address) & 0xF0000000) == 0xE0000000)
        IPHeader->Ttl = AddrFile->Options.MulticastTTL;
    else
        IPHeader->Ttl = AddrFile->Options.TTL;
    /* Protocol */
    IPHeader->Protocol = Protocol;
    /* Checksum is 0 (for later calculation of this) */
    IPHeader->Checksum = 0;
    /* Source address */
    IPHeader->SrcAddr = LocalAddress->Address.IPv4Address;
    /* Destination address. FIXME: IPv4 only */
    IPHeader->DstAddr = RemoteAddress->Address.IPv4Address;

    /* Build RawIp header */
    *NextHeader = (((PCHAR)IPHeader) + sizeof(IPv4_HEADER));
    IPPacket->Data = ((PCHAR)*NextHeader) + ExtraLength;

    return STATUS_SUCCESS;
}


/* A datagram whose IPv4 header the caller gives (IP_HDRINCL): it is sent as
 * it is, but for what the stack always fills in (its total length and
 * checksum, and the flags and offset of each fragment) and what it fills in
 * when the caller left it zero (identification and source address) */
static
NTSTATUS BuildHeaderIncludedPacket(
    PIP_PACKET Packet,
    PIP_ADDRESS LocalAddress,
    PCHAR DataBuffer,
    UINT DataLen)
{
    PIPv4_HEADER IPHeader = (PIPv4_HEADER)DataBuffer;
    UINT HeaderSize;
    NTSTATUS Status;

    if (DataLen < sizeof(IPv4_HEADER) || (IPHeader->VerIHL >> 4) != 4)
        return STATUS_INVALID_PARAMETER;

    HeaderSize = (IPHeader->VerIHL & 0x0F) * 4;
    if (HeaderSize < sizeof(IPv4_HEADER) || HeaderSize > DataLen)
        return STATUS_INVALID_PARAMETER;

    IPInitializePacket(Packet, IP_ADDRESS_V4);
    Packet->TotalSize = DataLen;

    Status = AllocatePacketWithBuffer(&Packet->NdisPacket, NULL, Packet->TotalSize);
    if (!NT_SUCCESS(Status))
        return Status;

    GetDataPtr(Packet->NdisPacket, 0, (PCHAR *)&Packet->Header, &Packet->TotalSize);
    Packet->MappedHeader = TRUE;
    Packet->HeaderSize = HeaderSize;
    Packet->Data = (PCHAR)Packet->Header + HeaderSize;

    RtlCopyMemory(Packet->Header, DataBuffer, DataLen);

    IPHeader = Packet->Header;
    IPHeader->TotalLength = WH2N((USHORT)DataLen);
    if (IPHeader->Id == 0)
        IPHeader->Id = WH2N((USHORT)InterlockedIncrement(&IPv4NextId));
    if (IPHeader->SrcAddr == 0)
        IPHeader->SrcAddr = LocalAddress->Address.IPv4Address;

    Packet->Flags |= IP_PACKET_FLAG_RAW;

    return STATUS_SUCCESS;
}

NTSTATUS BuildRawIpPacket(
    PADDRESS_FILE AddrFile,
    PIP_PACKET Packet,
    PIP_ADDRESS RemoteAddress,
    USHORT RemotePort,
    PIP_ADDRESS LocalAddress,
    USHORT LocalPort,
    PCHAR DataBuffer,
    UINT DataLen )
/*
 * FUNCTION: Builds an RawIp packet
 * ARGUMENTS:
 *     Context      = Pointer to context information (DATAGRAM_SEND_REQUEST)
 *     LocalAddress = Pointer to our local address
 *     LocalPort    = The port we send this datagram from
 *     IPPacket     = Address of pointer to IP packet
 * RETURNS:
 *     Status of operation
 */
{
    NTSTATUS Status;
    PCHAR Payload;

    TI_DbgPrint(MAX_TRACE, ("Called.\n"));

    /* The caller gives the IP header (IP_HDRINCL) */
    if (AddrFile->Options.HeaderIncl && RemoteAddress->Type == IP_ADDRESS_V4)
        return BuildHeaderIncludedPacket(Packet, LocalAddress, DataBuffer, DataLen);

    /* FIXME: Assumes IPv4 */
    IPInitializePacket(Packet, IP_ADDRESS_V4);

    Packet->TotalSize = sizeof(IPv4_HEADER) + DataLen;

    /* Prepare packet */
    Status = AllocatePacketWithBuffer( &Packet->NdisPacket,
				       NULL,
				       Packet->TotalSize );

    if( !NT_SUCCESS(Status) ) return Status;

    TI_DbgPrint(MID_TRACE, ("Allocated packet: %x\n", Packet->NdisPacket));
    TI_DbgPrint(MID_TRACE, ("Local Addr : %s\n", A2S(LocalAddress)));
    TI_DbgPrint(MID_TRACE, ("Remote Addr: %s\n", A2S(RemoteAddress)));

    switch (RemoteAddress->Type) {
    case IP_ADDRESS_V4:
	Status = AddGenericHeaderIPv4
            (AddrFile, RemoteAddress, RemotePort,
             LocalAddress, LocalPort, Packet, DataLen,
             AddrFile->Protocol,
             0, (PVOID *)&Payload );
	break;
    case IP_ADDRESS_V6:
	/* FIXME: Support IPv6 */
        Status = STATUS_UNSUCCESSFUL;
	TI_DbgPrint(MIN_TRACE, ("IPv6 RawIp datagrams are not supported.\n"));
        break;

    default:
	Status = STATUS_UNSUCCESSFUL;
        TI_DbgPrint(MIN_TRACE, ("Bad Address Type %d\n", RemoteAddress->Type));
	break;
    }

    if( !NT_SUCCESS(Status) ) {
        TI_DbgPrint(MIN_TRACE, ("Cannot add header. Status = (0x%X)\n",
                                Status));
        Packet->Free(Packet);
        return Status;
    }

    TI_DbgPrint(MID_TRACE, ("Copying data (hdr %x data %x (%d))\n",
			    Packet->Header, Packet->Data,
			    (PCHAR)Packet->Data - (PCHAR)Packet->Header));

    RtlCopyMemory( Packet->Data, DataBuffer, DataLen );

    Packet->Flags |= IP_PACKET_FLAG_RAW;

    TI_DbgPrint(MID_TRACE, ("Displaying packet\n"));

    DISPLAY_IP_PACKET(Packet);

    TI_DbgPrint(MID_TRACE, ("Leaving\n"));

    return STATUS_SUCCESS;
}

NTSTATUS RawIPSendDatagram(
    PADDRESS_FILE AddrFile,
    PTDI_CONNECTION_INFORMATION ConnInfo,
    PCHAR BufferData,
    ULONG DataSize,
    PULONG DataUsed )
/*
 * FUNCTION: Sends an RawIp datagram to a remote address
 * ARGUMENTS:
 *     Request   = Pointer to TDI request
 *     ConnInfo  = Pointer to connection information
 *     Buffer    = Pointer to NDIS buffer with data
 *     DataSize  = Size in bytes of data to be sent
 * RETURNS:
 *     Status of operation
 */
{
    IP_PACKET Packet;
    PTA_IP_ADDRESS RemoteAddressTa = (PTA_IP_ADDRESS)ConnInfo->RemoteAddress;
    IP_ADDRESS RemoteAddress,  LocalAddress;
    USHORT RemotePort;
    NTSTATUS Status;
    PNEIGHBOR_CACHE_ENTRY NCE;

    LockObject(AddrFile);

    TI_DbgPrint(MID_TRACE,("Sending Datagram(%x %x %x %d)\n",
			   AddrFile, ConnInfo, BufferData, DataSize));
    TI_DbgPrint(MID_TRACE,("RemoteAddressTa: %x\n", RemoteAddressTa));
    DPRINT("TCPIP-RAWIP: SendDatagram AddrFile=%p DataSize=%u Protocol=%d\n",
             AddrFile, DataSize, AddrFile->Protocol);

    switch( RemoteAddressTa->Address[0].AddressType ) {
        case TDI_ADDRESS_TYPE_IP:
            RemoteAddress.Type = IP_ADDRESS_V4;
            RemoteAddress.Address.IPv4Address =
            RemoteAddressTa->Address[0].Address[0].in_addr;
            RemotePort = RemoteAddressTa->Address[0].Address[0].sin_port;
            break;

        default:
            UnlockObject(AddrFile);
            DPRINT("TCPIP-RAWIP: bad AddressType %d; returning STATUS_UNSUCCESSFUL\n",
                     RemoteAddressTa->Address[0].AddressType);
            return STATUS_UNSUCCESSFUL;
    }

    DPRINT("TCPIP-RAWIP: RemoteAddr=0x%08x LocalAddr=0x%08x\n",
             RemoteAddress.Address.IPv4Address,
             AddrFile->Address.Address.IPv4Address);
    TI_DbgPrint(MID_TRACE,("About to get route to destination\n"));

    LocalAddress = AddrFile->Address;
    if (AddrFile->Options.UnicastIfIndex != 0)
    {
        /* IP_UNICAST_IF pins this address file to one outgoing interface */
        PIP_INTERFACE Interface = GetInterfaceByIndex(AddrFile->Options.UnicastIfIndex);
        if (!Interface) {
            UnlockObject(AddrFile);
            return STATUS_INVALID_PARAMETER;
        }

        NCE = RouteGetRouteToDestinationOnInterface( &RemoteAddress, Interface );
        ReleaseInterface(Interface);
        if (!NCE) {
            UnlockObject(AddrFile);
            return STATUS_NETWORK_UNREACHABLE;
        }

        if (AddrIsUnspecified(&LocalAddress))
        {
            /* Use the address of the interface we were told to send from */
            LocalAddress = NCE->Interface->Unicast;
        }
    }
    else if (AddrIsUnspecified(&LocalAddress))
    {
        /* If the local address is unspecified (0),
         * then use the unicast address of the
         * interface we're sending over
         */
        NCE = RouteGetRouteToDestination( &RemoteAddress );
        DPRINT("TCPIP-RAWIP: RouteGetRouteToDestination(0x%08x) -> NCE=%p\n",
                 RemoteAddress.Address.IPv4Address, NCE);
        if(!NCE) {
            UnlockObject(AddrFile);
            DPRINT("TCPIP-RAWIP: NETWORK_UNREACHABLE - no route\n");
            return STATUS_NETWORK_UNREACHABLE;
        }

        LocalAddress = NCE->Interface->Unicast;
        DPRINT("TCPIP-RAWIP: Using Interface unicast as LocalAddr=0x%08x state=0x%x\n",
                 LocalAddress.Address.IPv4Address, NCE->State);
    }
    else
    {
        /* Bound to a local address: the packet leaves through the interface
         * that owns it, towards the next hop to the destination on that
         * interface (not to a neighbor named after our own address) */
        PIP_INTERFACE Interface = AddrLocateInterface( &LocalAddress );
        if (!Interface) {
            UnlockObject(AddrFile);
            return STATUS_INVALID_ADDRESS;
        }

        NCE = RouteGetRouteToDestinationOnInterface( &RemoteAddress, Interface );
        ReleaseInterface(Interface);
        if (!NCE) {
            UnlockObject(AddrFile);
            return STATUS_NETWORK_UNREACHABLE;
        }
    }

    Status = BuildRawIpPacket( AddrFile,
                               &Packet,
                               &RemoteAddress,
                               RemotePort,
                               &LocalAddress,
                               AddrFile->Port,
                               BufferData,
                               DataSize );
    DPRINT("TCPIP-RAWIP: BuildRawIpPacket -> 0x%08x\n", Status);

    UnlockObject(AddrFile);

    if( !NT_SUCCESS(Status) )
    {
        NBReleaseNeighbor(NCE);
        return Status;
    }

    TI_DbgPrint(MID_TRACE,("About to send datagram\n"));

    Status = IPSendDatagram(&Packet, NCE);
    NBReleaseNeighbor(NCE);
    DPRINT("TCPIP-RAWIP: IPSendDatagram -> 0x%08x\n", Status);
    if (!NT_SUCCESS(Status))
        return Status;

    *DataUsed = DataSize;

    TI_DbgPrint(MID_TRACE,("Leaving\n"));

    return STATUS_SUCCESS;
}


BOOLEAN RawIpDeliver(PIP_INTERFACE Interface, PIP_PACKET IPPacket)
/*
 * FUNCTION: Delivers a received datagram to the raw sockets of its protocol
 * ARGUMENTS:
 *     Interface = Pointer to the interface the packet was received on
 *     IPPacket  = Pointer to an IP packet that was received
 * RETURNS:
 *     TRUE if a raw socket of the datagram's protocol took it
 * NOTES:
 *     Every raw socket opened for the protocol in the IP header gets a copy,
 *     IP header included
 */
{
  BOOLEAN Delivered = FALSE;
  AF_SEARCH SearchContext;
  PIPv4_HEADER IPv4Header;
  PADDRESS_FILE AddrFile;
  PIP_ADDRESS DstAddress, SrcAddress;
  UINT DataSize;

  TI_DbgPrint(MAX_TRACE, ("Called.\n"));

  switch (IPPacket->Type) {
  /* IPv4 packet */
  case IP_ADDRESS_V4:
    IPv4Header = IPPacket->Header;
    DstAddress = &IPPacket->DstAddr;
    SrcAddress = &IPPacket->SrcAddr;
    DataSize = IPPacket->TotalSize;
    break;

  /* IPv6 packet */
  case IP_ADDRESS_V6:
    TI_DbgPrint(MIN_TRACE, ("Discarded IPv6 datagram (%i bytes).\n", IPPacket->TotalSize));

    /* FIXME: IPv6 is not supported */
    return FALSE;

  default:
    return FALSE;
  }

  /* Locate a receive request on destination address file object
     and deliver the packet if one is found. If there is no receive
     request on the address file object, call the associated receive
     handler. If no receive handler is registered, drop the packet */

  AddrFile = AddrSearchFirst(DstAddress,
                             0,
                             IPv4Header->Protocol,
                             &SearchContext);
  if (AddrFile) {
    Delivered = TRUE;
    do {
      DGDeliverData(AddrFile,
		    SrcAddress,
                    DstAddress,
                    0,
                    0,
                    IPPacket,
                    DataSize);
      DereferenceObject(AddrFile);
    } while ((AddrFile = AddrSearchNext(&SearchContext)) != NULL);
  } else {
    /* There are no open address files that will take this datagram */
    /* FIXME: IPv4 only */
    TI_DbgPrint(MID_TRACE, ("Cannot deliver IPv4 raw datagram to address (0x%X).\n",
                            DN2H(DstAddress->Address.IPv4Address)));

    /* FIXME: Send ICMP reply */
  }
  TI_DbgPrint(MAX_TRACE, ("Leaving.\n"));

  return Delivered;
}


VOID RawIpReceive(PIP_INTERFACE Interface, PIP_PACKET IPPacket)
/*
 * FUNCTION: Gives a datagram of a protocol with a handler of its own (ICMP)
 *           to the raw sockets of that protocol too
 * ARGUMENTS:
 *     Interface = Pointer to the interface the packet was received on
 *     IPPacket  = Pointer to an IP packet that was received
 */
{
  RawIpDeliver(Interface, IPPacket);
}


NTSTATUS RawIPStartup(VOID)
/*
 * FUNCTION: Initializes the UDP subsystem
 * RETURNS:
 *     Status of operation
 */
{
  RtlZeroMemory(&UDPStats, sizeof(UDP_STATISTICS));

  /* A protocol without a handler of its own, IPPROTO_RAW among them, goes
   * to the raw sockets from the IP layer's default handler */

  return STATUS_SUCCESS;
}


NTSTATUS RawIPShutdown(VOID)
/*
 * FUNCTION: Shuts down the UDP subsystem
 * RETURNS:
 *     Status of operation
 */
{
  return STATUS_SUCCESS;
}

/* EOF */
