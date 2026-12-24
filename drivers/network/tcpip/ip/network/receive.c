/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS TCP/IP protocol driver
 * FILE:        network/receive.c
 * PURPOSE:     Internet Protocol receive routines
 * PROGRAMMERS: Casper S. Hornstrup (chorns@users.sourceforge.net)
 * NOTES:       The IP datagram reassembly algorithm is taken from
 *              from RFC 815
 * REVISIONS:
 *   CSH 01/08-2000 Created
 */

#include "precomp.h"

/* Silence the TCPIP-* trace prints below by default; comment out the
 * "#define NDEBUG" to re-enable. */
#define NDEBUG
#undef UNIMPLEMENTED
#include <reactos/debug.h>

LIST_ENTRY ReassemblyListHead;
KSPIN_LOCK ReassemblyListLock;
NPAGED_LOOKASIDE_LIST IPDRList;
NPAGED_LOOKASIDE_LIST IPFragmentList;
NPAGED_LOOKASIDE_LIST IPHoleList;

PIPDATAGRAM_HOLE CreateHoleDescriptor(
  ULONG First,
  ULONG Last)
/*
 * FUNCTION: Returns a pointer to a IP datagram hole descriptor
 * ARGUMENTS:
 *     First = Offset of first octet of the hole
 *     Last  = Offset of last octet of the hole
 * RETURNS:
 *     Pointer to descriptor, NULL if there was not enough free
 *     resources
 */
{
	PIPDATAGRAM_HOLE Hole;

	TI_DbgPrint(DEBUG_IP, ("Called. First (%d)  Last (%d).\n", First, Last));

	Hole = ExAllocateFromNPagedLookasideList(&IPHoleList);
	if (!Hole) {
	    TI_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
	    return NULL;
	}

	Hole->First = First;
	Hole->Last  = Last;

	TI_DbgPrint(DEBUG_IP, ("Returning hole descriptor at (0x%X).\n", Hole));

	return Hole;
}


VOID FreeIPDR(
  PIPDATAGRAM_REASSEMBLY IPDR)
/*
 * FUNCTION: Frees an IP datagram reassembly structure
 * ARGUMENTS:
 *     IPDR = Pointer to IP datagram reassembly structure
 */
{
  PLIST_ENTRY CurrentEntry;
  PLIST_ENTRY NextEntry;
  PIPDATAGRAM_HOLE CurrentH;
  PIP_FRAGMENT CurrentF;

  TI_DbgPrint(DEBUG_IP, ("Freeing IP datagram reassembly descriptor (0x%X).\n", IPDR));

  /* Free all descriptors */
  CurrentEntry = IPDR->HoleListHead.Flink;
  while (CurrentEntry != &IPDR->HoleListHead) {
    NextEntry = CurrentEntry->Flink;
	  CurrentH = CONTAINING_RECORD(CurrentEntry, IPDATAGRAM_HOLE, ListEntry);
    /* Unlink it from the list */
    RemoveEntryList(CurrentEntry);

    TI_DbgPrint(DEBUG_IP, ("Freeing hole descriptor at (0x%X).\n", CurrentH));

    /* And free the hole descriptor */
    ExFreeToNPagedLookasideList(&IPHoleList, CurrentH);

    CurrentEntry = NextEntry;
  }

  /* Free all fragments */
  CurrentEntry = IPDR->FragmentListHead.Flink;
  while (CurrentEntry != &IPDR->FragmentListHead) {
    NextEntry = CurrentEntry->Flink;
	  CurrentF = CONTAINING_RECORD(CurrentEntry, IP_FRAGMENT, ListEntry);
    /* Unlink it from the list */
    RemoveEntryList(CurrentEntry);

    TI_DbgPrint(DEBUG_IP, ("Freeing fragment packet at (0x%X).\n", CurrentF->Packet));

    /* Free the fragment data buffer */
    if (CurrentF->ReturnPacket)
    {
        NdisReturnPackets(&CurrentF->Packet, 1);
    }
    else
    {
        FreeNdisPacket(CurrentF->Packet);
    }

    TI_DbgPrint(DEBUG_IP, ("Freeing fragment at (0x%X).\n", CurrentF));

    /* And free the fragment descriptor */
    ExFreeToNPagedLookasideList(&IPFragmentList, CurrentF);
    CurrentEntry = NextEntry;
  }

  if (IPDR->IPv4Header)
  {
      TI_DbgPrint(DEBUG_IP, ("Freeing IPDR header at (0x%X).\n", IPDR->IPv4Header));
      ExFreePoolWithTag(IPDR->IPv4Header, PACKET_BUFFER_TAG);
  }

  TI_DbgPrint(DEBUG_IP, ("Freeing IPDR data at (0x%X).\n", IPDR));

  ExFreeToNPagedLookasideList(&IPDRList, IPDR);
}


/*
 * All reassembly state, the list and every IPDR on it, is protected by
 * ReassemblyListLock: a fragment finds its IPDR and adds itself to it under
 * the lock, and an IPDR leaves the list (complete, failed or timed out) under
 * the lock before it is freed, so nobody can still be using it then.
 */
static
PIPDATAGRAM_REASSEMBLY
FindReassembly(
  PIP_PACKET IPPacket)
/*
 * FUNCTION: Returns the IP datagram reassembly structure a fragment belongs to
 * ARGUMENTS:
 *     IPPacket = Pointer to IP packet
 * NOTES:
 *     A datagram is identified by four parameters, which are
 *     Source and destination address, protocol number and
 *     identification number. ReassemblyListLock must be held
 */
{
  PLIST_ENTRY CurrentEntry;
  PIPDATAGRAM_REASSEMBLY Current;
  PIPv4_HEADER Header = (PIPv4_HEADER)IPPacket->Header;

  /* FIXME: Assume IPv4 */

  for (CurrentEntry = ReassemblyListHead.Flink;
       CurrentEntry != &ReassemblyListHead;
       CurrentEntry = CurrentEntry->Flink) {
    Current = CONTAINING_RECORD(CurrentEntry, IPDATAGRAM_REASSEMBLY, ListEntry);
    if (AddrIsEqual(&IPPacket->SrcAddr, &Current->SrcAddr) &&
      (Header->Id == Current->Id) &&
      (Header->Protocol == Current->Protocol) &&
      (AddrIsEqual(&IPPacket->DstAddr, &Current->DstAddr))) {
      return Current;
    }
  }

  return NULL;
}


BOOLEAN
ReassembleDatagram(
  PIP_PACKET             IPPacket,
  PIPDATAGRAM_REASSEMBLY IPDR)
/*
 * FUNCTION: Reassembles an IP datagram
 * ARGUMENTS:
 *     IPDR = Pointer to IP datagram reassembly structure
 * NOTES:
 *     This routine concatenates fragments into a complete IP datagram.
 *     The lock is held when this routine is called
 * RETURNS:
 *     Pointer to IP packet, NULL if there was not enough free resources
 * NOTES:
 *     At this point, header is expected to point to the IP header
 */
{
  PLIST_ENTRY CurrentEntry;
  PIP_FRAGMENT Fragment;
  PCHAR Data;

  PAGED_CODE();

  TI_DbgPrint(DEBUG_IP, ("Reassembling datagram from IPDR at (0x%X).\n", IPDR));
  TI_DbgPrint(DEBUG_IP, ("IPDR->HeaderSize = %d\n", IPDR->HeaderSize));
  TI_DbgPrint(DEBUG_IP, ("IPDR->DataSize = %d\n", IPDR->DataSize));

  /* IPv4Receive only passes on headers of a valid size */
  ASSERT(IPDR->HeaderSize >= sizeof(IPv4_HEADER) && IPDR->HeaderSize <= IPv4_MAX_HEADER_SIZE);

  /* The fragments are the sender's word: the datagram they make up must
     fit in an IPv4 datagram, and each of them in the datagram */
  if (IPDR->DataSize > IPv4_MAX_PACKET_SIZE - IPDR->HeaderSize)
  {
    TI_DbgPrint(MIN_TRACE, ("Invalid reassembled datagram size.\n"));
    return FALSE;
  }

  CurrentEntry = IPDR->FragmentListHead.Flink;
  while (CurrentEntry != &IPDR->FragmentListHead)
  {
    Fragment = CONTAINING_RECORD(CurrentEntry, IP_FRAGMENT, ListEntry);
    if (Fragment->Size > IPDR->DataSize || Fragment->Offset > IPDR->DataSize - Fragment->Size)
    {
      TI_DbgPrint(MIN_TRACE, ("Invalid fragment range in reassembled datagram.\n"));
      return FALSE;
    }

    CurrentEntry = CurrentEntry->Flink;
  }

  IPPacket->TotalSize  = IPDR->HeaderSize + IPDR->DataSize;
  IPPacket->HeaderSize = IPDR->HeaderSize;

  RtlCopyMemory(&IPPacket->SrcAddr, &IPDR->SrcAddr, sizeof(IP_ADDRESS));
  RtlCopyMemory(&IPPacket->DstAddr, &IPDR->DstAddr, sizeof(IP_ADDRESS));

  /* Allocate space for full IP datagram */
  IPPacket->Header = ExAllocatePoolWithTag(NonPagedPool, IPPacket->TotalSize, PACKET_BUFFER_TAG);
  if (!IPPacket->Header) {
    TI_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
    (*IPPacket->Free)(IPPacket);
    return FALSE;
  }
  IPPacket->MappedHeader = FALSE;

  /* Copy the header into the buffer */
  RtlCopyMemory(IPPacket->Header, IPDR->IPv4Header, IPDR->HeaderSize);

  Data = (PVOID)((ULONG_PTR)IPPacket->Header + IPDR->HeaderSize);
  IPPacket->Data = Data;

  /* Copy data from all fragments into buffer */
  CurrentEntry = IPDR->FragmentListHead.Flink;
  while (CurrentEntry != &IPDR->FragmentListHead) {
    Fragment = CONTAINING_RECORD(CurrentEntry, IP_FRAGMENT, ListEntry);

    /* Copy fragment data into datagram buffer */
    CopyPacketToBuffer(Data + Fragment->Offset,
                       Fragment->Packet,
                       Fragment->PacketOffset,
                       Fragment->Size);

    CurrentEntry = CurrentEntry->Flink;
  }

  return TRUE;
}


static VOID DiscardIPDR(
  KIRQL OldIrql,
  PIPDATAGRAM_REASSEMBLY IPDR)
/*
 * FUNCTION: Drops a reassembly on errors
 * ARGUMENTS:
 *     OldIrql  = Value of IRQL when ReassemblyListLock was acquired
 *     IPDR     = Pointer to IP datagram reassembly structure to free
 * NOTES:
 *     Called with ReassemblyListLock held, returns with it released
 */
{
  TI_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));

  RemoveEntryList(&IPDR->ListEntry);
  TcpipReleaseSpinLock(&ReassemblyListLock, OldIrql);
  FreeIPDR(IPDR);
}


VOID ProcessFragment(
  PIP_INTERFACE IF,
  PIP_PACKET IPPacket)
/*
 * FUNCTION: Processes an IP datagram or fragment
 * ARGUMENTS:
 *     IF       = Pointer to IP interface packet was receive on
 *     IPPacket = Pointer to IP packet
 * NOTES:
 *     This routine reassembles fragments and, if a whole datagram can
 *     be assembled, passes the datagram on to the IP protocol dispatcher
 */
{
  KIRQL OldIrql;
  PIPDATAGRAM_REASSEMBLY IPDR;
  PLIST_ENTRY CurrentEntry;
  PIPDATAGRAM_HOLE Hole, NewHole;
  UINT FragFirst;
  UINT FragLast;
  UINT FragmentSize;
  UINT FlagsFragOfs;
  BOOLEAN MoreFragments;
  PIPv4_HEADER IPv4Header;
  IP_PACKET Datagram;
  PIP_FRAGMENT Fragment;
  BOOLEAN Success;

  /* FIXME: Assume IPv4 */

  IPv4Header = (PIPv4_HEADER)IPPacket->Header;
  FlagsFragOfs = WN2H(IPv4Header->FlagsFragOfs);
  FragFirst = (FlagsFragOfs & IPv4_FRAGOFS_MASK) << 3;
  FragmentSize = IPPacket->TotalSize - IPPacket->HeaderSize;
  MoreFragments = (FlagsFragOfs & IPv4_MF_MASK) > 0;

  /* A fragment may not end past the largest datagram */
  if (FragmentSize > IPv4_MAX_PACKET_SIZE - FragFirst)
  {
    TI_DbgPrint(MIN_TRACE, ("Discarding IPv4 fragment with invalid size (%u, %u).\n", FragFirst, FragmentSize));
    return;
  }

  /* Only a whole datagram may be empty */
  if (FragmentSize == 0 && (FragFirst != 0 || MoreFragments))
  {
    TI_DbgPrint(MIN_TRACE, ("Discarding empty IPv4 fragment (%u).\n", FragFirst));
    return;
  }

  /* The last octet of the fragment's data, not of the whole IP packet */
  FragLast = FragmentSize ? FragFirst + FragmentSize - 1 : FragFirst;

  TcpipAcquireSpinLock(&ReassemblyListLock, &OldIrql);

  /* Check if we already have an reassembly structure for this datagram */
  IPDR = FindReassembly(IPPacket);
  if (IPDR) {
    TI_DbgPrint(DEBUG_IP, ("Continueing assembly.\n"));

    /* Reset the timeout since we received a fragment */
    ASSERT(IPDR->TimeoutCount < MAX_TIMEOUT_COUNT);
    IPDR->TimeoutCount = 0;
  } else {
    TI_DbgPrint(DEBUG_IP, ("Starting new assembly.\n"));

    /* We don't have a reassembly structure, create one */
    IPDR = ExAllocateFromNPagedLookasideList(&IPDRList);
    if (!IPDR) {
      /* We don't have the resources to process this packet, discard it */
      TcpipReleaseSpinLock(&ReassemblyListLock, OldIrql);
      return;
    }

    /* Create a descriptor spanning from zero to infinity.
       Actually, we use a value slightly greater than the
       maximum number of octets an IP datagram can contain */
    Hole = CreateHoleDescriptor(0, 65536);
    if (!Hole) {
      /* We don't have the resources to process this packet, discard it */
      TcpipReleaseSpinLock(&ReassemblyListLock, OldIrql);
      ExFreeToNPagedLookasideList(&IPDRList, IPDR);
      return;
    }
    AddrInitIPv4(&IPDR->SrcAddr, IPv4Header->SrcAddr);
    AddrInitIPv4(&IPDR->DstAddr, IPv4Header->DstAddr);
    IPDR->Id         = IPv4Header->Id;
    IPDR->Protocol   = IPv4Header->Protocol;
    IPDR->TimeoutCount = 0;
    /* Lookaside memory is recycled: until the first fragment arrives there
     * is no header, and FreeIPDR must not free a previous user's */
    IPDR->IPv4Header = NULL;
    IPDR->HeaderSize = 0;
    IPDR->DataSize   = 0;
    InitializeListHead(&IPDR->FragmentListHead);
    InitializeListHead(&IPDR->HoleListHead);
    InsertTailList(&IPDR->HoleListHead, &Hole->ListEntry);

    /* Update the reassembly list */
    InsertTailList(&ReassemblyListHead, &IPDR->ListEntry);
  }

  CurrentEntry = IPDR->HoleListHead.Flink;
  for (;;) {
    if (CurrentEntry == &IPDR->HoleListHead)
        break;

    Hole = CONTAINING_RECORD(CurrentEntry, IPDATAGRAM_HOLE, ListEntry);

    TI_DbgPrint(DEBUG_IP, ("Comparing Fragment (%d,%d) to Hole (%d,%d).\n",
      FragFirst, FragLast, Hole->First, Hole->Last));

    if ((FragFirst > Hole->Last) || (FragLast < Hole->First)) {
      TI_DbgPrint(MID_TRACE, ("No overlap.\n"));
      /* The fragment does not overlap with the hole, try next
         descriptor in the list */

      CurrentEntry = CurrentEntry->Flink;
      continue;
    }

    /* The fragment overlap with the hole, unlink the descriptor */
    RemoveEntryList(CurrentEntry);

    if (FragFirst > Hole->First) {
      NewHole = CreateHoleDescriptor(Hole->First, FragFirst - 1);
      if (!NewHole) {
        /* We don't have the resources to process this packet, discard it */
        ExFreeToNPagedLookasideList(&IPHoleList, Hole);
        DiscardIPDR(OldIrql, IPDR);
        return;
      }

      /* Put the new descriptor in the list */
      InsertTailList(&IPDR->HoleListHead, &NewHole->ListEntry);
    }

    if ((FragLast < Hole->Last) && MoreFragments) {
      NewHole = CreateHoleDescriptor(FragLast + 1, Hole->Last);
      if (!NewHole) {
        /* We don't have the resources to process this packet, discard it */
        ExFreeToNPagedLookasideList(&IPHoleList, Hole);
        DiscardIPDR(OldIrql, IPDR);
        return;
      }

      /* Put the new hole descriptor in the list */
      InsertTailList(&IPDR->HoleListHead, &NewHole->ListEntry);
    }

    ExFreeToNPagedLookasideList(&IPHoleList, Hole);

    /* If this is the first fragment, save the IP header */
    if (FragFirst == 0) {
        IPDR->IPv4Header = ExAllocatePoolWithTag(NonPagedPool,
                                                 IPPacket->HeaderSize,
                                                 PACKET_BUFFER_TAG);
        if (!IPDR->IPv4Header)
        {
            DiscardIPDR(OldIrql, IPDR);
            return;
        }

        RtlCopyMemory(IPDR->IPv4Header, IPPacket->Header, IPPacket->HeaderSize);
        IPDR->HeaderSize = IPPacket->HeaderSize;

        TI_DbgPrint(DEBUG_IP, ("First fragment found. Header buffer is at (0x%X). "
                               "Header size is (%d).\n", &IPDR->IPv4Header, IPPacket->HeaderSize));

    }

    /* Create a buffer, copy the data into it and put it
       in the fragment list */

    Fragment = ExAllocateFromNPagedLookasideList(&IPFragmentList);
    if (!Fragment) {
      /* We don't have the resources to process this packet, discard it */
      DiscardIPDR(OldIrql, IPDR);
      return;
    }

    TI_DbgPrint(DEBUG_IP, ("Fragment descriptor allocated at (0x%X).\n", Fragment));

    Fragment->Size = FragmentSize;
    Fragment->Packet = IPPacket->NdisPacket;
    Fragment->ReturnPacket = IPPacket->ReturnPacket;
    Fragment->IF = IF;
    Fragment->PacketOffset = IPPacket->Position + IPPacket->HeaderSize;
    Fragment->Offset = FragFirst;

    /* Disassociate the NDIS packet so it isn't freed upon return from IPReceive() */
    IPPacket->NdisPacket = NULL;

    /* If this is the last fragment, compute and save the datagram data size */
    if (!MoreFragments)
      IPDR->DataSize = FragFirst + FragmentSize;

    /* Put the fragment in the list */
    InsertTailList(&IPDR->FragmentListHead, &Fragment->ListEntry);
    break;
  }

  TI_DbgPrint(DEBUG_IP, ("Done searching for hole descriptor.\n"));

  if (!IsListEmpty(&IPDR->HoleListHead)) {
    TcpipReleaseSpinLock(&ReassemblyListLock, OldIrql);
    return;
  }

  /* Hole list is empty which means a complete datagram can be assembled.
     Take it off the list: from now on it is ours alone. Assemble the
     datagram and pass it to an upper layer protocol */
  RemoveEntryList(&IPDR->ListEntry);
  TcpipReleaseSpinLock(&ReassemblyListLock, OldIrql);

  /* FIXME: Assumes IPv4 */
  IPInitializePacket(&Datagram, IP_ADDRESS_V4);

  Success = ReassembleDatagram(&Datagram, IPDR);

  FreeIPDR(IPDR);

  if (!Success)
    /* Not enough free resources, discard the packet */
    return;

  DISPLAY_IP_PACKET(&Datagram);

  /* Give the packet to the protocol dispatcher */
  IPDispatchProtocol(IF, &Datagram);

  /* We're done with this datagram */
  TI_DbgPrint(MAX_TRACE, ("Freeing datagram at (0x%X).\n", Datagram));
  Datagram.Free(&Datagram);
}


static VOID FreeIPDRList(
  PLIST_ENTRY ListHead)
/*
 * FUNCTION: Frees IP datagram reassembly structures taken off the global list
 * NOTES:
 *     Called without ReassemblyListLock: freeing fragments returns their
 *     packets to the miniport
 */
{
  while (!IsListEmpty(ListHead))
    FreeIPDR(CONTAINING_RECORD(RemoveHeadList(ListHead), IPDATAGRAM_REASSEMBLY, ListEntry));
}


VOID IPFreeReassemblyList(
  VOID)
/*
 * FUNCTION: Frees all IP datagram reassembly structures in the list
 */
{
  KIRQL OldIrql;
  LIST_ENTRY FreeList;

  InitializeListHead(&FreeList);

  TcpipAcquireSpinLock(&ReassemblyListLock, &OldIrql);
  while (!IsListEmpty(&ReassemblyListHead))
    InsertTailList(&FreeList, RemoveHeadList(&ReassemblyListHead));
  TcpipReleaseSpinLock(&ReassemblyListLock, OldIrql);

  FreeIPDRList(&FreeList);
}


VOID IPFreeReassembliesForInterface(
  PIP_INTERFACE IF)
/*
 * FUNCTION: Discards the datagrams with fragments received on an interface
 * ARGUMENTS:
 *     IF = Pointer to interface that goes away. Nothing is received on it anymore
 * NOTES:
 *     The packets belong to its miniport, which has to have them all back
 *     before the binding is closed
 */
{
  PLIST_ENTRY CurrentEntry, NextEntry, FragmentEntry;
  PIPDATAGRAM_REASSEMBLY IPDR;
  LIST_ENTRY FreeList;
  KIRQL OldIrql;

  PAGED_CODE();

  InitializeListHead(&FreeList);

  TcpipAcquireSpinLock(&ReassemblyListLock, &OldIrql);
  for (CurrentEntry = ReassemblyListHead.Flink;
       CurrentEntry != &ReassemblyListHead;
       CurrentEntry = NextEntry)
  {
    NextEntry = CurrentEntry->Flink;
    IPDR = CONTAINING_RECORD(CurrentEntry, IPDATAGRAM_REASSEMBLY, ListEntry);

    for (FragmentEntry = IPDR->FragmentListHead.Flink;
         FragmentEntry != &IPDR->FragmentListHead;
         FragmentEntry = FragmentEntry->Flink)
    {
      if (CONTAINING_RECORD(FragmentEntry, IP_FRAGMENT, ListEntry)->IF == IF)
      {
        RemoveEntryList(CurrentEntry);
        InsertTailList(&FreeList, CurrentEntry);
        break;
      }
    }
  }
  TcpipReleaseSpinLock(&ReassemblyListLock, OldIrql);

  FreeIPDRList(&FreeList);

  /* The timeout may have taken others off the list, and return their packets now */
  KeFlushQueuedDpcs();
}


VOID IPDatagramReassemblyTimeout(
  VOID)
/*
 * FUNCTION: IP datagram reassembly timeout handler
 * NOTES:
 *     This routine is called by IPTimeout to free any resources used
 *     to hold IP fragments that have taken too long to reassemble
 */
{
    PLIST_ENTRY CurrentEntry, NextEntry;
    PIPDATAGRAM_REASSEMBLY CurrentIPDR;
    LIST_ENTRY FreeList;

    InitializeListHead(&FreeList);

    TcpipAcquireSpinLockAtDpcLevel(&ReassemblyListLock);

    CurrentEntry = ReassemblyListHead.Flink;
    while (CurrentEntry != &ReassemblyListHead)
    {
       NextEntry = CurrentEntry->Flink;
       CurrentIPDR = CONTAINING_RECORD(CurrentEntry, IPDATAGRAM_REASSEMBLY, ListEntry);

       if (++CurrentIPDR->TimeoutCount == MAX_TIMEOUT_COUNT)
       {
           RemoveEntryList(CurrentEntry);
           InsertTailList(&FreeList, CurrentEntry);
       }
       else
       {
           ASSERT(CurrentIPDR->TimeoutCount < MAX_TIMEOUT_COUNT);
       }

       CurrentEntry = NextEntry;
    }

    TcpipReleaseSpinLockFromDpcLevel(&ReassemblyListLock);

    FreeIPDRList(&FreeList);
}

VOID IPv4Receive(PIP_INTERFACE IF, PIP_PACKET IPPacket)
/*
 * FUNCTION: Receives an IPv4 datagram (or fragment)
 * ARGUMENTS:
 *     Context  = Pointer to context information (IP_INTERFACE)
 *     IPPacket = Pointer to IP packet
 */
{
    UCHAR FirstByte;
    ULONG BytesCopied;
    UINT ReceivedSize = IPPacket->TotalSize;
    static volatile LONG IPv4Count = 0;
    LONG ic = InterlockedIncrement(&IPv4Count);

    if (ic <= 5)
        DPRINT("TCPIP-IP: IPv4Receive #%ld TotalSize=%lu\n", ic, IPPacket->TotalSize);

    /* Read in the first IP header byte for size information */
    BytesCopied = CopyPacketToBuffer((PCHAR)&FirstByte,
                                     IPPacket->NdisPacket,
                                     IPPacket->Position,
                                     sizeof(UCHAR));
    if (BytesCopied != sizeof(UCHAR))
    {
        TI_DbgPrint(MIN_TRACE, ("Failed to copy in first byte\n"));
        /* Discard packet */
        return;
    }

    IPPacket->HeaderSize = (FirstByte & 0x0F) << 2;
    TI_DbgPrint(DEBUG_IP, ("IPPacket->HeaderSize = %d\n", IPPacket->HeaderSize));

    if (IPPacket->HeaderSize < sizeof(IPv4_HEADER) || IPPacket->HeaderSize > IPv4_MAX_HEADER_SIZE)
    {
        TI_DbgPrint(MIN_TRACE, ("Datagram received with incorrect header size (%d).\n",
	      IPPacket->HeaderSize));
        /* Discard packet */
        return;
    }

    /* This is freed by IPPacket->Free() */
    IPPacket->Header = ExAllocatePoolWithTag(NonPagedPool,
                                             IPPacket->HeaderSize,
                                             PACKET_BUFFER_TAG);
    if (!IPPacket->Header)
    {
        TI_DbgPrint(MIN_TRACE, ("No resources to allocate header\n"));
        /* Discard packet */
        return;
    }

    IPPacket->MappedHeader = FALSE;

    BytesCopied = CopyPacketToBuffer((PCHAR)IPPacket->Header,
                                     IPPacket->NdisPacket,
                                     IPPacket->Position,
                                     IPPacket->HeaderSize);
    if (BytesCopied != IPPacket->HeaderSize)
    {
        TI_DbgPrint(MIN_TRACE, ("Failed to copy in header\n"));
        /* Discard packet */
        return;
    }

    /* Checksum IPv4 header */
    if (!IPv4CorrectChecksum(IPPacket->Header, IPPacket->HeaderSize)) {
        if (ic <= 5)
            DPRINT("TCPIP-IP: IPv4Receive #%ld BAD CHECKSUM 0x%04x\n", ic,
                     WN2H(((PIPv4_HEADER)IPPacket->Header)->Checksum));
        /* Discard packet */
        return;
    }

    IPPacket->TotalSize = WN2H(((PIPv4_HEADER)IPPacket->Header)->TotalLength);
    if (IPPacket->TotalSize < IPPacket->HeaderSize || IPPacket->TotalSize > ReceivedSize)
    {
        TI_DbgPrint(MIN_TRACE, ("Datagram received with incorrect total size (%d).\n", IPPacket->TotalSize));
        /* Discard packet */
        return;
    }

    AddrInitIPv4(&IPPacket->SrcAddr, ((PIPv4_HEADER)IPPacket->Header)->SrcAddr);
    AddrInitIPv4(&IPPacket->DstAddr, ((PIPv4_HEADER)IPPacket->Header)->DstAddr);

    if (ic <= 5)
        DPRINT("TCPIP-IP: IPv4Receive #%ld src=0x%08x dst=0x%08x proto=%d\n", ic,
                 ((PIPv4_HEADER)IPPacket->Header)->SrcAddr,
                 ((PIPv4_HEADER)IPPacket->Header)->DstAddr,
                 ((PIPv4_HEADER)IPPacket->Header)->Protocol);

    /* FIXME: Possibly forward packets with multicast addresses */

    /* FIXME: Should we allow packets to be received on the wrong interface? */
    /* XXX Find out if this packet is destined for us */
    ProcessFragment(IF, IPPacket);
}


VOID IPReceive( PIP_INTERFACE IF, PIP_PACKET IPPacket )
/*
 * FUNCTION: Receives an IP datagram (or fragment)
 * ARGUMENTS:
 *     IF       = Interface
 *     IPPacket = Pointer to IP packet
 */
{
    UCHAR FirstByte;
    UINT Version, BytesCopied;

    /* Read in the first IP header byte for version information */
    BytesCopied = CopyPacketToBuffer((PCHAR)&FirstByte,
                                     IPPacket->NdisPacket,
                                     IPPacket->Position,
                                     sizeof(UCHAR));
    if (BytesCopied != sizeof(UCHAR))
    {
        TI_DbgPrint(MIN_TRACE, ("Failed to copy in first byte\n"));
        IPPacket->Free(IPPacket);
        return;
    }

    /* Check that IP header has a supported version */
    Version = (FirstByte >> 4);

    switch (Version) {
        case 4:
            IPPacket->Type = IP_ADDRESS_V4;
            IPv4Receive(IF, IPPacket);
            break;
        case 6:
            IPPacket->Type = IP_ADDRESS_V6;
            TI_DbgPrint(MAX_TRACE, ("Datagram of type IPv6 discarded.\n"));
            break;
        default:
            TI_DbgPrint(MIN_TRACE, ("Datagram has an unsupported IP version %d.\n", Version));
            break;
    }

    IPPacket->Free(IPPacket);
}

/* EOF */
