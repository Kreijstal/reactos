/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS TCP/IP protocol driver
 * FILE:        network/transmit.c
 * PURPOSE:     Internet Protocol transmit routines
 * PROGRAMMERS: Casper S. Hornstrup (chorns@users.sourceforge.net)
 * REVISIONS:
 *   CSH 01/08-2000 Created
 */

#include "precomp.h"

#include <icmp.h>

BOOLEAN PrepareNextFragment(PIPFRAGMENT_CONTEXT IFC);
NTSTATUS IPSendFragment(PNDIS_PACKET NdisPacket,
			PNEIGHBOR_CACHE_ENTRY NCE,
			PIPFRAGMENT_CONTEXT IFC,
			PBOOLEAN Waiting);

static VOID IPReleaseFragment(PIPFRAGMENT_CONTEXT IFC)
{
    if (InterlockedDecrement(&IFC->RefCount) != 0)
        return;

    FreeNdisPacket(IFC->NdisPacket);
    NBReleaseNeighbor(IFC->NCE);
    ExFreePoolWithTag(IFC, IFC_TAG);
}

VOID IPSendComplete
(PVOID Context, PNDIS_PACKET NdisPacket, NDIS_STATUS NdisStatus)
/*
 * FUNCTION: IP datagram fragment send completion handler
 * ARGUMENTS:
 *     Context    = Pointer to context information (IP_INTERFACE)
 *     Packet     = Pointer to NDIS packet that was sent
 *     NdisStatus = NDIS status of operation
 * NOTES:
 *    This routine is called when an IP datagram fragment has been sent
 */
{
    PIPFRAGMENT_CONTEXT IFC = (PIPFRAGMENT_CONTEXT)Context;

    TI_DbgPrint
	(MAX_TRACE,
	 ("Called. Context (0x%X)  NdisPacket (0x%X)  NdisStatus (0x%X)\n",
	  Context, NdisPacket, NdisStatus));

	/* The neighbor did not answer: an echo request is told so */
	if (NdisStatus == NDIS_STATUS_HOST_UNREACHABLE || NdisStatus == NDIS_STATUS_NETWORK_UNREACHABLE)
	    IcmpEchoUnreachable(IFC->Header, IFC->Data, IFC->Position);

	IFC->Status = NdisStatus;
	KeSetEvent(&IFC->Event, 0, FALSE);
	IPReleaseFragment(IFC);
}

NTSTATUS IPSendFragment(
    PNDIS_PACKET NdisPacket,
    PNEIGHBOR_CACHE_ENTRY NCE,
    PIPFRAGMENT_CONTEXT IFC,
    PBOOLEAN Waiting)
/*
 * FUNCTION: Sends an IP datagram fragment to a neighbor
 * ARGUMENTS:
 *     NdisPacket = Pointer to an NDIS packet containing fragment
 *     NCE        = Pointer to NCE for first hop to destination
 *     Waiting    = Set if the fragment waits for the address of the neighbor
 * RETURNS:
 *     Status of operation
 * NOTES:
 *     Lowest level IP send routine
 */
{
    TI_DbgPrint(MAX_TRACE, ("Called. NdisPacket (0x%X)  NCE (0x%X).\n", NdisPacket, NCE));

    TI_DbgPrint(MAX_TRACE, ("NCE->State = %d.\n", NCE->State));

    /* NBQueuePacket returns a BOOLEAN, not a status: when it cannot queue
     * the fragment, IPSendComplete will never be called for it */
    InterlockedIncrement(&IFC->RefCount);
    if (!NBQueuePacket(NCE, NdisPacket, IPSendComplete, IFC, Waiting))
    {
        InterlockedDecrement(&IFC->RefCount);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    return STATUS_SUCCESS;
}

BOOLEAN PrepareNextFragment(
    PIPFRAGMENT_CONTEXT IFC)
/*
 * FUNCTION: Prepares the next fragment of an IP datagram for transmission
 * ARGUMENTS:
 *     IFC = Pointer to IP fragment context
 * RETURNS:
 *     TRUE if a fragment was prepared for transmission, FALSE if
 *     there are no more fragments to send
 */
{
    UINT MaxData;
    UINT DataSize;
    PIPv4_HEADER Header;
    BOOLEAN MoreFragments;
    USHORT FragOfs;

    TI_DbgPrint(MAX_TRACE, ("Called. IFC (0x%X)\n", IFC));

    if (IFC->BytesLeft > 0) {

        TI_DbgPrint(MAX_TRACE, ("Preparing 1 fragment.\n"));

        MaxData  = IFC->PathMTU - IFC->HeaderSize;
        /* Make fragment a multiplum of 64bit */
        MaxData -= MaxData % 8;
        if (IFC->BytesLeft > MaxData) {
            DataSize      = MaxData;
            MoreFragments = TRUE;
        } else {
            DataSize      = IFC->BytesLeft;
            MoreFragments = FALSE;
        }

	TI_DbgPrint(MID_TRACE,("Copying data from %x to %x (%d)\n",
			       IFC->DatagramData, IFC->Data, DataSize));

        RtlCopyMemory(IFC->Data, IFC->DatagramData, DataSize); // SAFE

        /* Fragment offset is in 8 byte blocks */
        FragOfs = (USHORT)(IFC->Position / 8);

        if (MoreFragments)
            FragOfs |= IPv4_MF_MASK;
        else
            FragOfs &= ~IPv4_MF_MASK;

        /* Every fragment has the datagram's Don't Fragment flag */
        Header = IFC->Header;
        FragOfs |= WN2H(Header->FlagsFragOfs) & IPv4_DF_MASK;
        Header->FlagsFragOfs = WH2N(FragOfs);
        Header->TotalLength = WH2N((USHORT)(DataSize + IFC->HeaderSize));

        /* FIXME: Handle options */

        /* Calculate checksum of IP header */
        Header->Checksum = 0;
        Header->Checksum = (USHORT)IPv4Checksum(Header, IFC->HeaderSize, 0);
	TI_DbgPrint(MID_TRACE,("IP Check: %x\n", Header->Checksum));

        /* Update pointers */
        IFC->DatagramData = (PVOID)((ULONG_PTR)IFC->DatagramData + DataSize);
        IFC->Position  += DataSize;
        IFC->BytesLeft -= DataSize;

        return TRUE;
    } else {
        TI_DbgPrint(MAX_TRACE, ("No more fragments.\n"));
        return FALSE;
    }
}

static NDIS_STATUS CreateFragment(
    PNEIGHBOR_CACHE_ENTRY NCE,
    PVOID Header,
    UINT HeaderSize,
    UINT BufferSize,
    PIPFRAGMENT_CONTEXT *Fragment)
/*
 * FUNCTION: Allocates a fragment context, and its buffer with the IP header
 */
{
    PIPFRAGMENT_CONTEXT IFC;
    NDIS_STATUS NdisStatus;
    UINT Size;

    IFC = ExAllocatePoolWithTag(NonPagedPool, sizeof(IPFRAGMENT_CONTEXT), IFC_TAG);
    if (IFC == NULL)
        return NDIS_STATUS_RESOURCES;

    /* Allocate NDIS packet */
    NdisStatus = AllocatePacketWithBuffer(&IFC->NdisPacket, NULL, BufferSize);
    if (!NT_SUCCESS(NdisStatus))
    {
        ExFreePoolWithTag(IFC, IFC_TAG);
        return NdisStatus;
    }

    /* The fragment can stay queued after the caller has released the NCE */
    if (!NBAcquireNeighbor(NCE))
    {
        FreeNdisPacket(IFC->NdisPacket);
        ExFreePoolWithTag(IFC, IFC_TAG);
        return NDIS_STATUS_REQUEST_ABORTED;
    }

    IFC->RefCount = 1;
    IFC->NCE = NCE;
    /* Signalled once per fragment: each wait below consumes it, so the
     * shared fragment buffer is never refilled while still queued */
    KeInitializeEvent(&IFC->Event, SynchronizationEvent, FALSE);

    GetDataPtr(IFC->NdisPacket, 0, (PCHAR *)&IFC->Header, &Size);
    IFC->HeaderSize = HeaderSize;
    IFC->Data = (PVOID)((ULONG_PTR)IFC->Header + HeaderSize);
    RtlCopyMemory(IFC->Header, Header, HeaderSize);

    *Fragment = IFC;
    return NDIS_STATUS_SUCCESS;
}

NTSTATUS SendFragments(
    PIP_PACKET IPPacket,
    PNEIGHBOR_CACHE_ENTRY NCE,
    UINT PathMTU)
/*
 * FUNCTION: Fragments and sends an IP datagram
 * ARGUMENTS:
 *     IPPacket  = Pointer to an IP packet
 *     NCE       = Pointer to NCE for first hop to destination
 *     PathMTU   = Size of Maximum Transmission Unit of path
 * RETURNS:
 *     Status of operation
 * NOTES:
 *     This waits until the adapter has sent the fragments, but not for the
 *     address of the neighbor: that can take seconds, and lwIP's only thread
 *     sends the segments of all connections. A datagram whose neighbor does
 *     not answer is lost, like one that is lost on its way
 */
{
    PIPFRAGMENT_CONTEXT IFC, NextIFC;
    NDIS_STATUS NdisStatus;
    UINT BufferSize = PathMTU, InSize;
    PCHAR InData;
    BOOLEAN Waiting;

    TI_DbgPrint(MAX_TRACE, ("Called. IPPacket (0x%X)  NCE (0x%X)  PathMTU (%d).\n",
        IPPacket, NCE, PathMTU));

    /* Make a smaller buffer if we will only send one fragment */
    GetDataPtr( IPPacket->NdisPacket, IPPacket->Position, &InData, &InSize );
    if( InSize < BufferSize ) BufferSize = InSize;

    TI_DbgPrint(MAX_TRACE, ("Fragment buffer is %d bytes\n", BufferSize));

    NdisStatus = CreateFragment(NCE, IPPacket->Header, IPPacket->HeaderSize, BufferSize, &IFC);
    if (!NT_SUCCESS(NdisStatus))
    {
        IPPacket->Free(IPPacket);
        return NdisStatus;
    }

    IFC->Datagram     = IPPacket->NdisPacket;
    IFC->DatagramData = ((PCHAR)IPPacket->Header) + IPPacket->HeaderSize;
    IFC->PathMTU      = PathMTU;
    IFC->Position     = 0;
    IFC->BytesLeft    = IPPacket->TotalSize - IPPacket->HeaderSize;

    while (PrepareNextFragment(IFC))
    {
        NdisStatus = IPSendFragment(IFC->NdisPacket, NCE, IFC, &Waiting);
        if (!NT_SUCCESS(NdisStatus))
            break;

        if (!Waiting)
        {
            KeWaitForSingleObject(&IFC->Event,
                                  Executive,
                                  KernelMode,
                                  FALSE,
                                  NULL);
            NdisStatus = IFC->Status;
            if (!NT_SUCCESS(NdisStatus))
                break;
        }
        else if (IFC->BytesLeft > 0)
        {
            /* The queue keeps the buffer: the rest needs another one */
            NdisStatus = CreateFragment(NCE, IPPacket->Header, IPPacket->HeaderSize, BufferSize, &NextIFC);
            if (!NT_SUCCESS(NdisStatus))
                break;

            NextIFC->Datagram     = IFC->Datagram;
            NextIFC->DatagramData = IFC->DatagramData;
            NextIFC->PathMTU      = IFC->PathMTU;
            NextIFC->Position     = IFC->Position;
            NextIFC->BytesLeft    = IFC->BytesLeft;
            IPReleaseFragment(IFC);
            IFC = NextIFC;
        }
    }

    IPReleaseFragment(IFC);
    IPPacket->Free(IPPacket);

    return NdisStatus;
}

NTSTATUS IPSendDatagram(PIP_PACKET IPPacket, PNEIGHBOR_CACHE_ENTRY NCE)
/*
 * FUNCTION: Sends an IP datagram to a remote address
 * ARGUMENTS:
 *     IPPacket = Pointer to an IP packet
 *     RCN      = Pointer to route cache node
 * RETURNS:
 *     Status of operation
 * NOTES:
 *     This is the highest level IP send routine. It possibly breaks the packet
 *     into two or more fragments before passing it on to the next lower level
 *     send routine (IPSendFragment)
 */
{
    TI_DbgPrint(MAX_TRACE, ("Called. IPPacket (0x%X)  NCE (0x%X)\n", IPPacket, NCE));

    DISPLAY_IP_PACKET(IPPacket);

    /* Fetch path MTU now, because it may change */
    TI_DbgPrint(MID_TRACE,("PathMTU: %d\n", NCE->Interface->MTU));

    /* A datagram that may not be fragmented and does not fit the path to
     * its destination is not sent: the sender is told its message is too
     * long (WSAEMSGSIZE) */
    if (IPPacket->Type == IP_ADDRESS_V4 &&
        (WN2H(((PIPv4_HEADER)IPPacket->Header)->FlagsFragOfs) & IPv4_DF_MASK) &&
        IPPacket->TotalSize > PathMtuGet(((PIPv4_HEADER)IPPacket->Header)->DstAddr, NCE->Interface->MTU))
    {
        IPPacket->Free(IPPacket);
        return STATUS_BUFFER_TOO_SMALL;
    }

    return SendFragments(IPPacket, NCE, NCE->Interface->MTU);
}

/* EOF */
