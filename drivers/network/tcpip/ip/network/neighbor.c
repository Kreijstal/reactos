/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS TCP/IP protocol driver
 * FILE:        network/neighbor.c
 * PURPOSE:     Neighbor address cache
 * PROGRAMMERS: Casper S. Hornstrup (chorns@users.sourceforge.net)
 * REVISIONS:
 *   CSH 01/08-2000 Created
 */

#include "precomp.h"

/* Use the standard NDEBUG / DPRINT pattern for the neighbour-cache trace
 * prints below.  They fire on every IP packet and dominate the kernel
 * debug log; they're useful when bringing up the NDIS stack but pure
 * noise otherwise.  Comment out the "#define NDEBUG" to re-enable. */
#define NDEBUG
#undef UNIMPLEMENTED
#include <reactos/debug.h>

NEIGHBOR_CACHE_TABLE NeighborCache[NB_HASHMASK + 1];

VOID NBReferenceNeighbor(PNEIGHBOR_CACHE_ENTRY NCE)
{
    ASSERT(NCE->RefCount > 0);
    InterlockedIncrement(&NCE->RefCount);
}

VOID NBDereferenceNeighbor(PNEIGHBOR_CACHE_ENTRY NCE)
{
    ASSERT(NCE->RefCount > 0);
    if (InterlockedDecrement(&NCE->RefCount) == 0)
    {
        ASSERT(NCE->Removed);
        ASSERT(IsListEmpty(&NCE->PacketQueue));
        ExFreePoolWithTag(NCE, NCE_TAG);
    }
}

BOOLEAN NBAcquireNeighbor(PNEIGHBOR_CACHE_ENTRY NCE)
/*
 * FUNCTION: Acquires an NCE that the caller's lock keeps in the cache or in a route
 * RETURNS:
 *     FALSE if its interface goes away
 */
{
    if (!ExAcquireRundownProtection(&NCE->Interface->Rundown))
        return FALSE;

    NBReferenceNeighbor(NCE);
    return TRUE;
}

VOID NBReleaseNeighbor(PNEIGHBOR_CACHE_ENTRY NCE)
{
    PIP_INTERFACE Interface = NCE->Interface;

    NBDereferenceNeighbor(NCE);
    /* The interface may be freed now */
    ExReleaseRundownProtection(&Interface->Rundown);
}

VOID NBCompleteSend( PVOID Context,
		     PNDIS_PACKET NdisPacket,
		     NDIS_STATUS Status ) {
    PNEIGHBOR_PACKET Packet = (PNEIGHBOR_PACKET)Context;
    TI_DbgPrint(MID_TRACE, ("Called\n"));
    ASSERT_KM_POINTER(Packet);
    ASSERT_KM_POINTER(Packet->Complete);
    Packet->Complete( Packet->Context, Packet->Packet, Status );
    TI_DbgPrint(MID_TRACE, ("Completed\n"));
    ExFreePoolWithTag( Packet, NEIGHBOR_PACKET_TAG );
    TI_DbgPrint(MID_TRACE, ("Freed\n"));
}

VOID NBSendPackets( PNEIGHBOR_CACHE_ENTRY NCE ) {
    PLIST_ENTRY PacketEntry;
    PNEIGHBOR_PACKET Packet;
    UINT HashValue;
    UINT Count = 0;

    ASSERT(!(NCE->State & NUD_INCOMPLETE));
    DPRINT("TCPIP-NB: NBSendPackets NCE=%p addr=0x%08x state=0x%x\n",
             NCE, NCE->Address.Address.IPv4Address, NCE->State);

    HashValue  = *(PULONG)(&NCE->Address.Address);
    HashValue ^= HashValue >> 16;
    HashValue ^= HashValue >> 8;
    HashValue ^= HashValue >> 4;
    HashValue &= NB_HASHMASK;

    /* Send any waiting packets */
    while ((PacketEntry = ExInterlockedRemoveHeadList(&NCE->PacketQueue,
                                              &NeighborCache[HashValue].Lock)) != NULL)
    {
	Packet = CONTAINING_RECORD( PacketEntry, NEIGHBOR_PACKET, Next );

	TI_DbgPrint
	    (MID_TRACE,
	     ("PacketEntry: %x, NdisPacket %x\n",
	      PacketEntry, Packet->Packet));

	PC(Packet->Packet)->DLComplete = NBCompleteSend;
	PC(Packet->Packet)->Context  = Packet;

	Count++;
	DPRINT("TCPIP-NB:   flushing queued packet #%u NdisPacket=%p\n",
	         Count, Packet->Packet);
	NCE->Interface->Transmit
	    ( NCE->Interface->Context,
	      Packet->Packet,
	      0,
	      NCE->LinkAddress,
	      LAN_PROTO_IPv4 );
    }
    DPRINT("TCPIP-NB: NBSendPackets drained %u packets for NCE=%p\n",
             Count, NCE);
}

/* Must be called with table lock acquired */
VOID NBFlushPacketQueue( PNEIGHBOR_CACHE_ENTRY NCE,
			 NTSTATUS ErrorCode ) {
    PLIST_ENTRY PacketEntry;
    PNEIGHBOR_PACKET Packet;

    while( !IsListEmpty(&NCE->PacketQueue) ) {
        PacketEntry = RemoveHeadList(&NCE->PacketQueue);
        if (NCE->WaitingPackets > 0)
            NCE->WaitingPackets--;
	Packet = CONTAINING_RECORD
	    ( PacketEntry, NEIGHBOR_PACKET, Next );

        ASSERT_KM_POINTER(Packet);

	TI_DbgPrint
	    (MID_TRACE,
	     ("PacketEntry: %x, NdisPacket %x\n",
	      PacketEntry, Packet->Packet));

        ASSERT_KM_POINTER(Packet->Complete);
	Packet->Complete( Packet->Context,
                          Packet->Packet,
                          ErrorCode );

	ExFreePoolWithTag( Packet, NEIGHBOR_PACKET_TAG );
    }
}

/* Must be called with table lock acquired. The caller has unlinked the NCE */
static VOID NBDiscardNeighbor( PNEIGHBOR_CACHE_ENTRY NCE,
                               NTSTATUS ErrorCode )
{
    NCE->Removed = TRUE;
    NBFlushPacketQueue(NCE, ErrorCode);
    NBDereferenceNeighbor(NCE);
}

VOID NBTimeout(VOID)
/*
 * FUNCTION: Neighbor address cache timeout handler
 * NOTES:
 *     This routine is called by IPTimeout to remove outdated cache
 *     entries.
 */
{
    UINT i;
    PNEIGHBOR_CACHE_ENTRY *PrevNCE;
    PNEIGHBOR_CACHE_ENTRY NCE;
    NDIS_STATUS Status;

    for (i = 0; i <= NB_HASHMASK; i++) {
        TcpipAcquireSpinLockAtDpcLevel(&NeighborCache[i].Lock);

        for (PrevNCE = &NeighborCache[i].Cache;
             (NCE = *PrevNCE) != NULL;) {
            if (NCE->State & NUD_INCOMPLETE)
            {
                /* Solicit for an address */
                NBSendSolicit(NCE);
                if (NCE->EventTimer == 0)
                {
                    NCE->EventCount++;
                    if (NCE->EventCount == ARP_INCOMPLETE_TIMEOUT)
                    {
                        NBFlushPacketQueue(NCE, NDIS_STATUS_NETWORK_UNREACHABLE);
                        NCE->EventCount = 0;
                    }
                }
            }

            /* Check if event timer is running */
            if (NCE->EventTimer > 0)  {
                ASSERT(!(NCE->State & NUD_PERMANENT));
                NCE->EventCount++;

                if ((NCE->EventCount > ARP_RATE &&
                     NCE->EventCount % ARP_TIMEOUT_RETRANSMISSION == 0) ||
                    (NCE->EventCount == ARP_RATE))
                {
                    /* We haven't gotten a packet from them in
                     * EventCount seconds so we mark them as stale
                     * and solicit now */
                    NCE->State |= NUD_STALE;
                    NBSendSolicit(NCE);
                }
                if (NCE->EventTimer - NCE->EventCount == 0) {
                    /* Unlink and destroy the NCE */
                    *PrevNCE = NCE->Next;

                    /* Choose the proper failure status */
                    if (NCE->State & NUD_INCOMPLETE)
                    {
                        /* We couldn't get an address to this IP at all */
                        Status = NDIS_STATUS_HOST_UNREACHABLE;
                    }
                    else
                    {
                        /* This guy was stale for way too long */
                        Status = NDIS_STATUS_REQUEST_ABORTED;
                    }

                    NBDiscardNeighbor(NCE, Status);

                    continue;
                }
            }
            PrevNCE = &NCE->Next;
        }

        TcpipReleaseSpinLockFromDpcLevel(&NeighborCache[i].Lock);
    }
}

VOID NBStartup(VOID)
/*
 * FUNCTION: Starts the neighbor cache
 */
{
    UINT i;

    TI_DbgPrint(DEBUG_NCACHE, ("Called.\n"));

    for (i = 0; i <= NB_HASHMASK; i++) {
	NeighborCache[i].Cache = NULL;
	TcpipInitializeSpinLock(&NeighborCache[i].Lock);
    }
}

VOID NBShutdown(VOID)
/*
 * FUNCTION: Shuts down the neighbor cache
 */
{
  PNEIGHBOR_CACHE_ENTRY NextNCE;
  PNEIGHBOR_CACHE_ENTRY CurNCE;
  KIRQL OldIrql;
  UINT i;

  TI_DbgPrint(DEBUG_NCACHE, ("Called.\n"));

  /* Remove possible entries from the cache */
  for (i = 0; i <= NB_HASHMASK; i++)
    {
      TcpipAcquireSpinLock(&NeighborCache[i].Lock, &OldIrql);

      CurNCE = NeighborCache[i].Cache;
      while (CurNCE) {
          NextNCE = CurNCE->Next;

          NBDiscardNeighbor( CurNCE, NDIS_STATUS_NOT_ACCEPTED );

	  CurNCE = NextNCE;
      }

    NeighborCache[i].Cache = NULL;

    TcpipReleaseSpinLock(&NeighborCache[i].Lock, OldIrql);
  }

  TI_DbgPrint(MAX_TRACE, ("Leaving.\n"));
}

VOID NBSendSolicit(PNEIGHBOR_CACHE_ENTRY NCE)
/*
 * FUNCTION: Sends a neighbor solicitation message
 * ARGUMENTS:
 *   NCE = Pointer to NCE of neighbor to solicit
 * NOTES:
 *   May be called with lock held on NCE's table
 */
{
    TI_DbgPrint(DEBUG_NCACHE, ("Called. NCE (0x%X).\n", NCE));

    ARPTransmit(&NCE->Address,
                (NCE->State & NUD_INCOMPLETE) ? NULL : NCE->LinkAddress,
                NCE->Interface);
}

VOID NBAbortPacketsForInterface(PIP_INTERFACE Interface)
/*
 * FUNCTION: Completes the packets that wait for the address of a neighbor, and
 *           lets no other one wait
 * ARGUMENTS:
 *     Interface = Pointer to interface that goes away
 */
{
    KIRQL OldIrql;
    PNEIGHBOR_CACHE_ENTRY NCE;
    ULONG i;

    /* NBQueuePacket looks at this with the lock of the table held */
    Interface->Removing = TRUE;

    for (i = 0; i <= NB_HASHMASK; i++)
    {
        TcpipAcquireSpinLock(&NeighborCache[i].Lock, &OldIrql);

        for (NCE = NeighborCache[i].Cache; NCE != NULL; NCE = NCE->Next)
        {
            if (NCE->Interface == Interface)
                NBFlushPacketQueue(NCE, NDIS_STATUS_REQUEST_ABORTED);
        }

        TcpipReleaseSpinLock(&NeighborCache[i].Lock, OldIrql);
    }
}

VOID NBDestroyNeighborsForInterface(PIP_INTERFACE Interface)
{
    KIRQL OldIrql;
    PNEIGHBOR_CACHE_ENTRY *PrevNCE;
    PNEIGHBOR_CACHE_ENTRY NCE;
    ULONG i;

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    for (i = 0; i <= NB_HASHMASK; i++)
    {
        TcpipAcquireSpinLockAtDpcLevel(&NeighborCache[i].Lock);

        for (PrevNCE = &NeighborCache[i].Cache;
             (NCE = *PrevNCE) != NULL;)
        {
            if (NCE->Interface == Interface)
            {
                /* Unlink and destroy the NCE */
                *PrevNCE = NCE->Next;

                NBDiscardNeighbor(NCE, NDIS_STATUS_REQUEST_ABORTED);

                continue;
            }
            else
            {
                PrevNCE = &NCE->Next;
            }
        }

        TcpipReleaseSpinLockFromDpcLevel(&NeighborCache[i].Lock);
    }
    KeLowerIrql(OldIrql);
}

PNEIGHBOR_CACHE_ENTRY NBAddNeighbor(
  PIP_INTERFACE Interface,
  PIP_ADDRESS Address,
  PVOID LinkAddress,
  UINT LinkAddressLength,
  UCHAR State,
  UINT EventTimer)
/*
 * FUNCTION: Adds a neighbor to the neighbor cache
 * ARGUMENTS:
 *   Interface         = Pointer to interface
 *   Address           = Pointer to IP address
 *   LinkAddress       = Pointer to link address (may be NULL)
 *   LinkAddressLength = Length of link address
 *   State             = State of NCE
 * RETURNS:
 *   Pointer to NCE, NULL if there is not enough free resources or the
 *   interface goes away
 * NOTES:
 *   The NCE is acquired for the caller if created. The NCE retains
 *   a reference to the IP address if it is created, the caller is
 *   responsible for providing this reference
 */
{
  PNEIGHBOR_CACHE_ENTRY NCE;
  ULONG HashValue;
  KIRQL OldIrql;
  IP_ADDRESS InternalAddress;

  TI_DbgPrint
      (DEBUG_NCACHE,
       ("Called. Interface (0x%X)  Address (0x%X)  "
	"LinkAddress (0x%X)  LinkAddressLength (%d)  State (0x%X)\n",
	Interface, Address, LinkAddress, LinkAddressLength, State));

  /* This is the caller's: it is given back with NBReleaseNeighbor */
  if (!ExAcquireRundownProtection(&Interface->Rundown))
      return NULL;

  NCE = ExAllocatePoolWithTag
      (NonPagedPool, sizeof(NEIGHBOR_CACHE_ENTRY) + LinkAddressLength,
       NCE_TAG);
  if (NCE == NULL)
    {
      ExReleaseRundownProtection(&Interface->Rundown);
      TI_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
      return NULL;
    }

  RtlCopyMemory(&InternalAddress, Address, sizeof(*Address));

  /* Map 127.x.x.x adresses to the loopback address (127.0.0.1) */
  if ((InternalAddress.Address.IPv4Address & LOOPBACK_ADDRMASK_IPv4) == (LOOPBACK_ADDRESS_IPv4 & LOOPBACK_ADDRMASK_IPv4))
    InternalAddress.Address.IPv4Address = LOOPBACK_ADDRESS_IPv4;

  /* The cache and the caller */
  NCE->RefCount = 2;
  NCE->Removed = FALSE;
  NCE->Interface = Interface;
  NCE->Address = InternalAddress;
  NCE->LinkAddressLength = LinkAddressLength;
  NCE->LinkAddress = (PVOID)&NCE[1];
  if( LinkAddress )
      RtlCopyMemory(NCE->LinkAddress, LinkAddress, LinkAddressLength);
  else
      memset(NCE->LinkAddress, 0xff, LinkAddressLength);
  NCE->State = State;
  NCE->EventTimer = EventTimer;
  NCE->EventCount = 0;
  InitializeListHead( &NCE->PacketQueue );
  NCE->WaitingPackets = 0;

  TI_DbgPrint(MID_TRACE,("NCE: %x\n", NCE));

  HashValue = *(PULONG)&InternalAddress.Address;
  HashValue ^= HashValue >> 16;
  HashValue ^= HashValue >> 8;
  HashValue ^= HashValue >> 4;
  HashValue &= NB_HASHMASK;

  TcpipAcquireSpinLock(&NeighborCache[HashValue].Lock, &OldIrql);

  NCE->Next = NeighborCache[HashValue].Cache;
  NeighborCache[HashValue].Cache = NCE;

  TcpipReleaseSpinLock(&NeighborCache[HashValue].Lock, OldIrql);

  return NCE;
}

VOID NBUpdateNeighbor(
  PNEIGHBOR_CACHE_ENTRY NCE,
  PVOID LinkAddress,
  UCHAR State)
/*
 * FUNCTION: Update link address information in NCE
 * ARGUMENTS:
 *   NCE         = Pointer to NCE to update
 *   LinkAddress = Pointer to link address
 *   State       = State of NCE
 * NOTES:
 *   The link address and state is updated. Any waiting packets are sent.
 *   An NCE that was removed from the cache stays as it is: nothing waits on it
 */
{
    KIRQL OldIrql;
    UINT HashValue;

    TI_DbgPrint(DEBUG_NCACHE, ("Called. NCE (0x%X)  LinkAddress (0x%X)  State (0x%X).\n", NCE, LinkAddress, State));
    DPRINT("TCPIP-NB: NBUpdateNeighbor NCE=%p addr=0x%08x oldState=0x%x newState=0x%x\n",
             NCE, NCE->Address.Address.IPv4Address, NCE->State, State);

    HashValue  = *(PULONG)(&NCE->Address.Address);
    HashValue ^= HashValue >> 16;
    HashValue ^= HashValue >> 8;
    HashValue ^= HashValue >> 4;
    HashValue &= NB_HASHMASK;

    TcpipAcquireSpinLock(&NeighborCache[HashValue].Lock, &OldIrql);

    if (NCE->Removed)
    {
        TcpipReleaseSpinLock(&NeighborCache[HashValue].Lock, OldIrql);
        return;
    }

    RtlCopyMemory(NCE->LinkAddress, LinkAddress, NCE->LinkAddressLength);
    NCE->State = State;
    NCE->EventCount = 0;
    if (!(State & NUD_INCOMPLETE))
        NCE->WaitingPackets = 0;

    TcpipReleaseSpinLock(&NeighborCache[HashValue].Lock, OldIrql);

    if( !(NCE->State & NUD_INCOMPLETE) )
    {
        if (NCE->EventTimer) NCE->EventTimer = ARP_COMPLETE_TIMEOUT;
        DPRINT("TCPIP-NB:   NCE resolved, flushing queue\n");
        NBSendPackets( NCE );
    }
}

VOID
NBResetNeighborTimeout(PIP_ADDRESS Address)
{
    KIRQL OldIrql;
    UINT HashValue;
    PNEIGHBOR_CACHE_ENTRY NCE;

    TI_DbgPrint(DEBUG_NCACHE, ("Resetting NCE timout for 0x%s\n", A2S(Address)));

    HashValue  = *(PULONG)(&Address->Address);
    HashValue ^= HashValue >> 16;
    HashValue ^= HashValue >> 8;
    HashValue ^= HashValue >> 4;
    HashValue &= NB_HASHMASK;

    TcpipAcquireSpinLock(&NeighborCache[HashValue].Lock, &OldIrql);

    for (NCE = NeighborCache[HashValue].Cache;
         NCE != NULL;
         NCE = NCE->Next)
    {
         if (AddrIsEqual(Address, &NCE->Address))
         {
             NCE->EventCount = 0;
             break;
         }
    }

    TcpipReleaseSpinLock(&NeighborCache[HashValue].Lock, OldIrql);
}

PNEIGHBOR_CACHE_ENTRY NBLocateNeighbor(
  PIP_ADDRESS Address,
  PIP_INTERFACE Interface)
/*
 * FUNCTION: Locates a neighbor in the neighbor cache
 * ARGUMENTS:
 *   Address = Pointer to IP address
 *   Interface = Pointer to IP interface
 * RETURNS:
 *   Pointer to NCE, NULL if not found
 * NOTES:
 *   If the NCE is found, it is acquired. The caller is
 *   responsible for releasing it again after use
 */
{
  PNEIGHBOR_CACHE_ENTRY NCE;
  UINT HashValue;
  KIRQL OldIrql;
  IP_ADDRESS InternalAddress;

  TI_DbgPrint(DEBUG_NCACHE, ("Called. Address (0x%X).\n", Address));

  RtlCopyMemory(&InternalAddress, Address, sizeof(*Address));

  /* Map 127.x.x.x adresses to the loopback address (127.0.0.1) */
  if ((InternalAddress.Address.IPv4Address & LOOPBACK_ADDRMASK_IPv4) == (LOOPBACK_ADDRESS_IPv4 & LOOPBACK_ADDRMASK_IPv4))
    InternalAddress.Address.IPv4Address = LOOPBACK_ADDRESS_IPv4;

  HashValue = *(PULONG)&InternalAddress.Address;;
  HashValue ^= HashValue >> 16;
  HashValue ^= HashValue >> 8;
  HashValue ^= HashValue >> 4;
  HashValue &= NB_HASHMASK;

  TcpipAcquireSpinLock(&NeighborCache[HashValue].Lock, &OldIrql);

  for (NCE = NeighborCache[HashValue].Cache; NCE != NULL; NCE = NCE->Next)
  {
      if (NCE->Interface == Interface &&
          AddrIsEqual(&InternalAddress, &NCE->Address))
      {
          if (!NBAcquireNeighbor(NCE))
              NCE = NULL;
          break;
      }
  }

  TcpipReleaseSpinLock(&NeighborCache[HashValue].Lock, OldIrql);

  TI_DbgPrint(MAX_TRACE, ("Leaving.\n"));

  return NCE;
}

PNEIGHBOR_CACHE_ENTRY NBFindOrCreateNeighbor(
  PIP_INTERFACE Interface,
  PIP_ADDRESS Address,
  BOOLEAN NoTimeout)
/*
 * FUNCTION: Tries to find a neighbor and if unsuccesful, creates a new NCE
 * ARGUMENTS:
 *   Interface = Pointer to interface to use (in case NCE is not found)
 *   Address   = Pointer to IP address
 * RETURNS:
 *   Pointer to NCE, NULL if there is not enough free resources
 * NOTES:
 *   The NCE is acquired if found or created. The caller is
 *   responsible for releasing it again after use
 */
{
  PNEIGHBOR_CACHE_ENTRY NCE;

  TI_DbgPrint(DEBUG_NCACHE, ("Called. Interface (0x%X)  Address (0x%X).\n", Interface, Address));

  NCE = NBLocateNeighbor(Address, Interface);
  if (NCE == NULL)
    {
        TI_DbgPrint(MID_TRACE,("BCAST: %s\n", A2S(&Interface->Broadcast)));
        if (Address->Type == IP_ADDRESS_V4 && Interface->AddressLength == 6 &&
            (DN2H(Address->Address.IPv4Address) & 0xFFFFFF00) == 0xE0000000)
        {
            /* IPv4 local control block (224.0.0.0/24), including mDNS.
             * Map directly to Ethernet per RFC 1112, without ARP. */
            UCHAR Group[6] = {0x01, 0x00, 0x5E, 0, 0, 0};
            Group[5] = (UCHAR)DN2H(Address->Address.IPv4Address);
            NCE = NBAddNeighbor(Interface, Address, Group, sizeof(Group), NUD_PERMANENT, 0);
        }
        else if( AddrIsEqual(Address, &Interface->Broadcast) ||
            Address->Address.IPv4Address == IP_BCASTADDR_IPv4 ||
            AddrIsUnspecified(Address) ||
            (Interface != Loopback && Interface->AddressLength == 0) ) {
            /* A link without hardware addresses (raw IP, point-to-point)
             * has nothing to resolve: the adapter is the next hop */
            TI_DbgPrint(MID_TRACE,("Packet targeted at broadcast addr or point-to-point link\n"));
            NCE = NBAddNeighbor(Interface, Address, NULL,
                                Interface->AddressLength, NUD_PERMANENT, 0);
        } else {
            NCE = NBAddNeighbor(Interface, Address, NULL,
                                Interface->AddressLength, NUD_INCOMPLETE, NoTimeout ? 0 : ARP_INCOMPLETE_TIMEOUT);
            if (!NCE) return NULL;
            NBSendSolicit(NCE);
        }
    }

  return NCE;
}

BOOLEAN NBQueuePacket(
  PNEIGHBOR_CACHE_ENTRY NCE,
  PNDIS_PACKET NdisPacket,
  PNEIGHBOR_PACKET_COMPLETE PacketComplete,
  PVOID PacketContext,
  PBOOLEAN Waiting)
/*
 * FUNCTION: Queues a packet on an NCE for later transmission
 * ARGUMENTS:
 *   NCE        = Pointer to NCE to queue packet on
 *   NdisPacket = Pointer to NDIS packet to queue
 *   Waiting    = Set if the packet has to wait for the address of the neighbor,
 *                which can take seconds
 * RETURNS:
 *   TRUE if the packet was successfully queued, FALSE if not
 * NOTES:
 *   The caller has acquired the NCE, and keeps it until PacketComplete is called
 */
{
  KIRQL OldIrql;
  PNEIGHBOR_PACKET Packet, Oldest = NULL;
  UINT HashValue;

  TI_DbgPrint
      (DEBUG_NCACHE,
       ("Called. NCE (0x%X)  NdisPacket (0x%X).\n", NCE, NdisPacket));
  DPRINT("TCPIP-NB: NBQueuePacket NCE=%p addr=0x%08x state=0x%x NdisPacket=%p\n",
           NCE, NCE->Address.Address.IPv4Address, NCE->State, NdisPacket);

  Packet = ExAllocatePoolWithTag( NonPagedPool, sizeof(NEIGHBOR_PACKET),
                                  NEIGHBOR_PACKET_TAG );
  if( !Packet ) return FALSE;

  HashValue  = *(PULONG)(&NCE->Address.Address);
  HashValue ^= HashValue >> 16;
  HashValue ^= HashValue >> 8;
  HashValue ^= HashValue >> 4;
  HashValue &= NB_HASHMASK;

  TcpipAcquireSpinLock(&NeighborCache[HashValue].Lock, &OldIrql);

  if ((NCE->State & NUD_INCOMPLETE) && (NCE->Removed || NCE->Interface->Removing))
  {
      /* It was removed since the caller looked it up, or its interface goes
       * away: nobody would ever resolve the address and send the packet */
      TcpipReleaseSpinLock(&NeighborCache[HashValue].Lock, OldIrql);
      ExFreePoolWithTag( Packet, NEIGHBOR_PACKET_TAG );
      return FALSE;
  }

  Packet->Complete = PacketComplete;
  Packet->Context = PacketContext;
  Packet->Packet = NdisPacket;
  InsertTailList( &NCE->PacketQueue, &Packet->Next );

  *Waiting = (NCE->State & NUD_INCOMPLETE) != 0;
  if (*Waiting && ++NCE->WaitingPackets > NB_MAX_WAITING_PACKETS)
  {
      /* Nobody waits for these: the oldest one makes room */
      Oldest = CONTAINING_RECORD(RemoveHeadList(&NCE->PacketQueue), NEIGHBOR_PACKET, Next);
      NCE->WaitingPackets--;
  }

  TcpipReleaseSpinLock(&NeighborCache[HashValue].Lock, OldIrql);

  if (Oldest)
  {
      Oldest->Complete(Oldest->Context, Oldest->Packet, NDIS_STATUS_RESOURCES);
      ExFreePoolWithTag(Oldest, NEIGHBOR_PACKET_TAG);
  }

  if( !*Waiting ) {
      DPRINT("TCPIP-NB:   NCE complete, calling NBSendPackets now\n");
      NBSendPackets( NCE );
  } else {
      DPRINT("TCPIP-NB:   NCE INCOMPLETE - packet queued, awaiting ARP\n");
  }

  return TRUE;
}

VOID NBRemoveNeighbor(
  PNEIGHBOR_CACHE_ENTRY NCE)
/*
 * FUNCTION: Removes a neighbor from the neighbor cache
 * ARGUMENTS:
 *   NCE = Pointer to NCE to remove from cache
 * NOTES:
 *   The caller has acquired the NCE, and has to release it still
 */
{
  PNEIGHBOR_CACHE_ENTRY *PrevNCE;
  PNEIGHBOR_CACHE_ENTRY CurNCE;
  ULONG HashValue;
  KIRQL OldIrql;

  TI_DbgPrint(DEBUG_NCACHE, ("Called. NCE (0x%X).\n", NCE));

  HashValue  = *(PULONG)(&NCE->Address.Address);
  HashValue ^= HashValue >> 16;
  HashValue ^= HashValue >> 8;
  HashValue ^= HashValue >> 4;
  HashValue &= NB_HASHMASK;

  TcpipAcquireSpinLock(&NeighborCache[HashValue].Lock, &OldIrql);

  /* Search the list and remove the NCE from the list if found */
  for (PrevNCE = &NeighborCache[HashValue].Cache;
    (CurNCE = *PrevNCE) != NULL;
    PrevNCE = &CurNCE->Next)
    {
      if (CurNCE == NCE)
        {
          /* Found it, now unlink it from the list */
          *PrevNCE = CurNCE->Next;

          NBDiscardNeighbor( CurNCE, NDIS_STATUS_REQUEST_ABORTED );

	  break;
        }
    }

  TcpipReleaseSpinLock(&NeighborCache[HashValue].Lock, OldIrql);
}

ULONG NBCopyNeighbors
(PIP_INTERFACE Interface,
 PIPARP_ENTRY ArpTable,
 ULONG MaxEntries)
{
  PNEIGHBOR_CACHE_ENTRY CurNCE;
  KIRQL OldIrql;
  UINT Size = 0, i;

  for (i = 0; i <= NB_HASHMASK; i++) {
      TcpipAcquireSpinLock(&NeighborCache[i].Lock, &OldIrql);
      for( CurNCE = NeighborCache[i].Cache;
	   CurNCE;
	   CurNCE = CurNCE->Next ) {
	  if( CurNCE->Interface == Interface &&
              !AddrIsEqual( &CurNCE->Address, &CurNCE->Interface->Unicast ) ) {
	      if( ArpTable ) {
		  /* There can be more neighbors than when they were counted */
		  if( Size == MaxEntries )
		      break;
		  ArpTable[Size].Index = Interface->Index;
		  ArpTable[Size].AddrSize = CurNCE->LinkAddressLength;
		  RtlCopyMemory
		      (ArpTable[Size].PhysAddr,
		       CurNCE->LinkAddress,
		       CurNCE->LinkAddressLength);
		  ArpTable[Size].LogAddr = CurNCE->Address.Address.IPv4Address;
		  if( CurNCE->State & NUD_PERMANENT )
		      ArpTable[Size].Type = ARP_ENTRY_STATIC;
		  else if( CurNCE->State & NUD_INCOMPLETE )
		      ArpTable[Size].Type = ARP_ENTRY_INVALID;
		  else
		      ArpTable[Size].Type = ARP_ENTRY_DYNAMIC;
	      }
	      Size++;
	  }
      }
      TcpipReleaseSpinLock(&NeighborCache[i].Lock, OldIrql);
  }

  return Size;
}
