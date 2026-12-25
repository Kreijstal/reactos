/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS library
 * FILE:        ndis/miniport.c
 * PURPOSE:     Routines used by NDIS miniport drivers
 * PROGRAMMERS: Casper S. Hornstrup (chorns@users.sourceforge.net)
 *              Vizzini (vizzini@plasmic.com)
 * REVISIONS:
 *   CSH 01/08-2000 Created
 *   20 Aug 2003 vizzini - DMA support
 *   3  Oct 2003 vizzini - SendPackets support
 */

#include "ndissys.h"

#include <ndisguid.h>

/*
 * Define to 1 to get a debugger breakpoint at the end of NdisInitializeWrapper
 * for each new miniport starting up
 */
#define BREAK_ON_MINIPORT_INIT 0

/*
 * This has to be big enough to hold the results of querying the Route value
 * from the Linkage key.  Please re-code me to determine this dynamically.
 */
#define ROUTE_DATA_SIZE 256

/* Number of media we know */
#define MEDIA_ARRAY_SIZE    15

static NDIS_MEDIUM MediaArray[MEDIA_ARRAY_SIZE] =
{
    NdisMedium802_3,
    NdisMedium802_5,
    NdisMediumFddi,
    NdisMediumWan,
    NdisMediumLocalTalk,
    NdisMediumDix,
    NdisMediumArcnetRaw,
    NdisMediumArcnet878_2,
    NdisMediumAtm,
    NdisMediumWirelessWan,
    NdisMediumIrda,
    NdisMediumBpc,
    NdisMediumCoWan,
    NdisMedium1394,
    NdisMediumMax
};

/* global list and lock of Miniports NDIS has registered */
LIST_ENTRY MiniportListHead;
KSPIN_LOCK MiniportListLock;

/* global list and lock of adapters NDIS has registered */
LIST_ENTRY AdapterListHead;
KSPIN_LOCK AdapterListLock;

#if DBG
VOID
MiniDisplayPacket(
    PNDIS_PACKET Packet,
    PCSTR Reason)
{
    ULONG i, Length;
    UCHAR Buffer[64];
    if ((DebugTraceLevel & DEBUG_PACKET) > 0) {
        Length = CopyPacketToBuffer(
            Buffer,
            Packet,
            0,
            64);

        DbgPrint("*** %s PACKET START (%p) ***\n", Reason, Packet);

        for (i = 0; i < Length; i++) {
            if (i % 16 == 0)
                DbgPrint("\n%04X ", i);
            DbgPrint("%02X ", Buffer[i]);
        }

        DbgPrint("\n*** %s PACKET STOP ***\n", Reason);
    }
}

static
VOID
MiniDisplayPacket2(
    PVOID  HeaderBuffer,
    UINT   HeaderBufferSize,
    PVOID  LookaheadBuffer,
    UINT   LookaheadBufferSize)
{
    if ((DebugTraceLevel & DEBUG_PACKET) > 0) {
        ULONG i, Length;
        PUCHAR p;

        DbgPrint("*** RECEIVE PACKET START ***\n");
        DbgPrint("HEADER:");
        p = HeaderBuffer;
        for (i = 0; i < HeaderBufferSize; i++) {
            if (i % 16 == 0)
                DbgPrint("\n%04X ", i);
            DbgPrint("%02X ", *p++);
        }

        DbgPrint("\nFRAME:");

        p = LookaheadBuffer;
        Length = (LookaheadBufferSize < 64)? LookaheadBufferSize : 64;
        for (i = 0; i < Length; i++) {
            if (i % 16 == 0)
                DbgPrint("\n%04X ", i);
            DbgPrint("%02X ", *p++);
        }

        DbgPrint("\n*** RECEIVE PACKET STOP ***\n");
    }
}
#endif /* DBG */

PNDIS_MINIPORT_WORK_ITEM
MiniGetFirstWorkItem(
    PLOGICAL_ADAPTER Adapter,
    NDIS_WORK_ITEM_TYPE Type)
{
    PNDIS_MINIPORT_WORK_ITEM CurrentEntry = Adapter->WorkQueueHead;

    while (CurrentEntry)
    {
      if (CurrentEntry->WorkItemType == Type || Type == NdisMaxWorkItems)
          return CurrentEntry;

      CurrentEntry = (PNDIS_MINIPORT_WORK_ITEM)CurrentEntry->Link.Next;
    }

    return NULL;
}

static
BOOLEAN
MiniIsPacketClosing(
    PNDIS_PACKET Packet)
/*
 * FUNCTION: Tells whether the binding that sent a packet is closed: the
 *           packet must not wait in the work queue then, nothing takes it out
 *           any more (ProAbortQueuedSends). The adapter's lock must be held.
 */
{
    return ((PADAPTER_BINDING)Packet->Reserved[1])->Closing;
}

BOOLEAN
MiniQueueSendIfBusy(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET     Packet,
    PNDIS_STATUS     Status)
/*
 * FUNCTION: Queues a send behind the sends that wait already, if any do
 * ARGUMENTS:
 *     Adapter = Adapter to send on
 *     Packet  = Packet to send
 *     Status  = NDIS_STATUS_PENDING if the packet was queued, or the status
 *               to fail it with
 * RETURNS:
 *     FALSE if no send waits: the caller sends the packet itself
 * NOTES:
 *     Whatever ends the wait of the queued sends (a send completion, the
 *     serialization owner's release, the running worker) runs this one too.
 *     That holds only while they wait, so the check and the queueing are
 *     one hold of the lock: checked apart, the worker can drain the queue
 *     and stop in between, and nothing would ever send the packet.
 */
{
    PNDIS_MINIPORT_WORK_ITEM WorkItem;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);

    if (!MiniGetFirstWorkItem(Adapter, NdisWorkItemSend) &&
        !Adapter->NdisMiniportBlock.FirstPendingPacket)
    {
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        return FALSE;
    }

    if (MiniIsPacketClosing(Packet))
    {
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        *Status = NDIS_STATUS_CLOSING;
        return TRUE;
    }

    WorkItem = ExAllocatePool(NonPagedPool, sizeof(NDIS_MINIPORT_WORK_ITEM));
    if (!WorkItem)
    {
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        *Status = NDIS_STATUS_RESOURCES;
        return TRUE;
    }

    WorkItem->WorkItemType = NdisWorkItemSend;
    WorkItem->WorkItemContext = Packet;
    WorkItem->Link.Next = NULL;
    if (!Adapter->WorkQueueHead)
        Adapter->WorkQueueHead = WorkItem;
    else
        Adapter->WorkQueueTail->Link.Next = (PSINGLE_LIST_ENTRY)WorkItem;
    Adapter->WorkQueueTail = WorkItem;

    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    *Status = NDIS_STATUS_PENDING;
    return TRUE;
}

PNDIS_PACKET
MiniDequeueSendOfBinding(
    PLOGICAL_ADAPTER Adapter,
    PADAPTER_BINDING Binding)
/*
 * FUNCTION: Takes a packet that a binding sent, and that waits for the
 *           miniport, off the work queue
 * RETURNS:
 *     The packet, which the caller has to complete, or NULL if none waits
 */
{
    PNDIS_MINIPORT_WORK_ITEM WorkItem, Previous = NULL;
    PNDIS_PACKET Packet;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);

    Packet = Adapter->NdisMiniportBlock.FirstPendingPacket;
    if (Packet && (PADAPTER_BINDING)Packet->Reserved[1] == Binding)
    {
        Adapter->NdisMiniportBlock.FirstPendingPacket = NULL;
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        return Packet;
    }

    for (WorkItem = Adapter->WorkQueueHead;
         WorkItem != NULL;
         Previous = WorkItem, WorkItem = (PNDIS_MINIPORT_WORK_ITEM)WorkItem->Link.Next)
    {
        if (WorkItem->WorkItemType != NdisWorkItemSend &&
            WorkItem->WorkItemType != NdisWorkItemSendLoopback)
            continue;

        Packet = WorkItem->WorkItemContext;
        if ((PADAPTER_BINDING)Packet->Reserved[1] != Binding)
            continue;

        if (Previous)
            Previous->Link.Next = WorkItem->Link.Next;
        else
            Adapter->WorkQueueHead = (PNDIS_MINIPORT_WORK_ITEM)WorkItem->Link.Next;
        if (Adapter->WorkQueueTail == WorkItem)
            Adapter->WorkQueueTail = Previous;

        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        ExFreePool(WorkItem);
        return Packet;
    }

    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
    return NULL;
}

VOID
MiniIndicateData(
    PLOGICAL_ADAPTER    Adapter,
    PNDIS_PACKET        LoopbackPacket,
    NDIS_HANDLE         MacReceiveContext,
    PVOID               HeaderBuffer,
    UINT                HeaderBufferSize,
    PVOID               LookaheadBuffer,
    UINT                LookaheadBufferSize,
    UINT                PacketSize)
/*
 * FUNCTION: Indicate received data to bound protocols
 * ARGUMENTS:
 *     Adapter             = Pointer to logical adapter
 *     LoopbackPacket      = Packet that NDIS loops back, NULL if the miniport
 *                           received the data
 *     MacReceiveContext   = MAC receive context handle
 *     HeaderBuffer        = Pointer to header buffer
 *     HeaderBufferSize    = Size of header buffer
 *     LookaheadBuffer     = Pointer to lookahead buffer
 *     LookaheadBufferSize = Size of lookahead buffer
 *     PacketSize          = Total size of received packet
 * NOTES:
 *     The protocols are called at DISPATCH_LEVEL without any lock held: they
 *     may send, issue requests or close their binding from the handler.
 */
{
  KIRQL OldIrql;
  PADAPTER_BINDING AdapterBinding;
  PNDIS_PACKET *IndicatedPacket;
  PNDIS_PACKET OuterPacket;

  NDIS_DbgPrint(DEBUG_MINIPORT, ("Called. Adapter (0x%X)  HeaderBuffer (0x%X)  "
      "HeaderBufferSize (0x%X)  LookaheadBuffer (0x%X)  LookaheadBufferSize (0x%X).\n",
      Adapter, HeaderBuffer, HeaderBufferSize, LookaheadBuffer, LookaheadBufferSize));

#if DBG
  MiniDisplayPacket2(HeaderBuffer, HeaderBufferSize, LookaheadBuffer, LookaheadBufferSize);
#endif

  KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);

  /* What NdisTransferData copies from. Indications nest: a handler can send
   * a packet that is looped back, or that lets the miniport indicate more */
  IndicatedPacket = &Adapter->NdisMiniportBlock.IndicatedPacket[NdisCurrentProcessorIndex()];
  OuterPacket = *IndicatedPacket;
  *IndicatedPacket = LoopbackPacket;

  for (AdapterBinding = ProNextBinding(Adapter, NULL);
       AdapterBinding != NULL;
       AdapterBinding = ProNextBinding(Adapter, AdapterBinding))
    {
      NDIS_DbgPrint(DEBUG_MINIPORT, ("AdapterBinding = %p\n", AdapterBinding));

      /* call the receive handler */
      (*AdapterBinding->ProtocolBinding->Chars.ReceiveHandler)(
          AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
          MacReceiveContext,
          HeaderBuffer,
          HeaderBufferSize,
          LookaheadBuffer,
          LookaheadBufferSize,
          PacketSize);
    }

  *IndicatedPacket = OuterPacket;

  KeLowerIrql(OldIrql);

  NDIS_DbgPrint(MAX_TRACE, ("Leaving.\n"));
}

/*
 * @implemented
 */
static
VOID
MiniCallReturnPacket(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET     Packet)
{
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(!MiniIsSerialized(Adapter) || Adapter->SerialOwned);

    Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.ReturnPacketHandler(
          Adapter->NdisMiniportBlock.MiniportAdapterContext,
          Packet);
}

static
VOID
MiniReturnPacket(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET     Packet)
/*
 * FUNCTION: Gives a received packet back to the miniport that indicated it
 * NOTES:
 *     Called at DISPATCH_LEVEL. Like Windows, NDIS never calls a serialized
 *     miniport's MiniportReturnPacket concurrently with its other handlers:
 *     if the miniport is busy (another processor, or the protocol returns
 *     the packet from inside the indication), its owner returns the packet
 *     when it releases the miniport.
 */
{
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    if (!MiniIsSerialized(Adapter))
    {
        MiniCallReturnPacket(Adapter, Packet);
        return;
    }

    KeAcquireSpinLockAtDpcLevel(&Adapter->SerialLock);
    if (!MiniTakeSerialization(Adapter))
    {
        MINI_RETURN_LINK(Packet) = NULL;
        if (Adapter->SerialReturnTail)
            MINI_RETURN_LINK(Adapter->SerialReturnTail) = Packet;
        else
            Adapter->SerialReturnHead = Packet;
        Adapter->SerialReturnTail = Packet;
        KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
        return;
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);

    MiniCallReturnPacket(Adapter, Packet);
    MiniReleaseSerialization(Adapter);
}

/*
 * Gives a received packet back to the miniport that indicated it, once
 * its last reference is gone: the protocols have returned it and the
 * indication is done with it.
 */
static
VOID
MiniReleaseReceivedPacket(
    PNDIS_PACKET Packet)
{
    PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)Packet->Reserved[1];
    KIRQL OldIrql;

    NDIS_DbgPrint(MAX_TRACE, ("Freeing packet %p (adapter = 0x%p)\n", Packet, Adapter));

    /* dev-nt6-1: NDIS 6 adapters route returns through the Phase 3 RX
     * thunk. The legacy ReturnPacketHandler is NULL for them: the bridge
     * decrements the per-NBL refcount and possibly returns the NBL to the
     * miniport. */
    if (Adapter->IsNdis6)
    {
        extern VOID Ndis6RxReturnLegacyPacket(PNDIS_PACKET);
        Ndis6RxReturnLegacyPacket(Packet);
        return;
    }

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    MiniReturnPacket(Adapter, Packet);
    KeLowerIrql(OldIrql);
}

VOID
EXPORT
NdisReturnPackets(
    IN  PNDIS_PACKET    *PacketsToReturn,
    IN  UINT            NumberOfPackets)
/*
 * FUNCTION: Releases ownership of one or more packets
 * ARGUMENTS:
 *     PacketsToReturn = Pointer to an array of pointers to packet descriptors
 *     NumberOfPackets = Number of pointers in descriptor pointer array
 */
{
    UINT i;

    NDIS_DbgPrint(MID_TRACE, ("Returning %d packets\n", NumberOfPackets));

    for (i = 0; i < NumberOfPackets; i++)
    {
        LONG References = InterlockedDecrement(&MINI_PACKET_REFS(PacketsToReturn[i]));

        /* A packet returned more often than the protocols kept it */
        ASSERT(References >= 0);
        if (References == 0)
            MiniReleaseReceivedPacket(PacketsToReturn[i]);
    }
}

VOID NTAPI
MiniIndicateReceivePacket(
    IN  NDIS_HANDLE    MiniportAdapterHandle,
    IN  PPNDIS_PACKET  PacketArray,
    IN  UINT           NumberOfPackets)
/*
 * FUNCTION: receives miniport packet array indications
 * ARGUMENTS:
 *     MiniportAdapterHandle: Miniport handle for the adapter
 *     PacketArray: pointer to a list of packet pointers to indicate
 *     NumberOfPackets: number of packets to indicate
 * NOTES:
 *     The protocols are called at DISPATCH_LEVEL without any lock held: they
 *     may send, issue requests or close their binding from the handler.
 */
{
    PLOGICAL_ADAPTER Adapter = MiniportAdapterHandle;
    PADAPTER_BINDING AdapterBinding;
    PNDIS_PACKET *IndicatedPacket;
    PNDIS_PACKET OuterPacket;
    KIRQL OldIrql;
    UINT i;

    /*
     * The indication holds references on each packet it may give to the
     * protocols until it is done with the packet. Without them, a protocol
     * that keeps the packet and returns it from another processor before
     * the indication is done would let both give it back to the miniport.
     * They are many: a protocol can return a packet it keeps before its
     * ReceivePacketHandler has told how many references it keeps.
     */
    for (i = 0; i < NumberOfPackets; i++)
    {
        PacketArray[i]->Reserved[1] = (ULONG_PTR)Adapter;
        MINI_PACKET_REFS(PacketArray[i]) =
            (NDIS_GET_PACKET_STATUS(PacketArray[i]) == NDIS_STATUS_RESOURCES) ?
            0 : MINI_INDICATION_REFS;
    }

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);

    /* Not a looped back packet, even if one is being indicated and let the
     * miniport indicate these (see MiniIndicateData) */
    IndicatedPacket = &Adapter->NdisMiniportBlock.IndicatedPacket[NdisCurrentProcessorIndex()];
    OuterPacket = *IndicatedPacket;
    *IndicatedPacket = NULL;

    for (AdapterBinding = ProNextBinding(Adapter, NULL);
         AdapterBinding != NULL;
         AdapterBinding = ProNextBinding(Adapter, AdapterBinding))
    {
        for (i = 0; i < NumberOfPackets; i++)
        {
            if (AdapterBinding->ProtocolBinding->Chars.ReceivePacketHandler &&
                NDIS_GET_PACKET_STATUS(PacketArray[i]) != NDIS_STATUS_RESOURCES)
            {
                INT Held;

                NDIS_DbgPrint(MID_TRACE, ("Indicating packet to protocol's ReceivePacket handler\n"));
                Held = (*AdapterBinding->ProtocolBinding->Chars.ReceivePacketHandler)(
                           AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
                           PacketArray[i]);
                ASSERT(Held >= 0);
                /* The protocol may already be returning them elsewhere */
                if (Held > 0)
                    InterlockedExchangeAdd(&MINI_PACKET_REFS(PacketArray[i]), Held);
                NDIS_DbgPrint(MID_TRACE, ("Protocol is holding %d references to the packet\n", Held));
            }
            else
            {
                UINT FirstBufferLength, TotalBufferLength, LookAheadSize, HeaderSize;
                PNDIS_BUFFER NdisBuffer;
                PVOID NdisBufferVA, LookAheadBuffer;

                NdisGetFirstBufferFromPacket(PacketArray[i],
                                             &NdisBuffer,
                                             &NdisBufferVA,
                                             &FirstBufferLength,
                                             &TotalBufferLength);

                HeaderSize = NDIS_GET_PACKET_HEADER_SIZE(PacketArray[i]);

                LookAheadSize = TotalBufferLength - HeaderSize;

                LookAheadBuffer = ExAllocatePool(NonPagedPool, LookAheadSize);
                if (!LookAheadBuffer)
                {
                    /* This protocol misses the packet; the others still get
                     * it, and it still goes back to the miniport below */
                    NDIS_DbgPrint(MIN_TRACE, ("Failed to allocate lookahead buffer!\n"));
                    continue;
                }

                CopyBufferChainToBuffer(LookAheadBuffer,
                                        NdisBuffer,
                                        HeaderSize,
                                        LookAheadSize);

                NDIS_DbgPrint(MID_TRACE, ("Indicating packet to protocol's legacy Receive handler\n"));
                /* NdisTransferData copies from it: the miniport does not
                 * have to have a TransferDataHandler */
                *IndicatedPacket = PacketArray[i];
                (*AdapterBinding->ProtocolBinding->Chars.ReceiveHandler)(
                     AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
                     AdapterBinding->NdisOpenBlock.MacHandle,
                     NdisBufferVA,
                     HeaderSize,
                     LookAheadBuffer,
                     LookAheadSize,
                     TotalBufferLength - HeaderSize);
                *IndicatedPacket = NULL;

                ExFreePool(LookAheadBuffer);
            }
        }
    }

    *IndicatedPacket = OuterPacket;

    KeLowerIrql(OldIrql);

    /* Drop the indication's references: the packet goes back to the miniport
     * now if no protocol kept it, else when the last one returns it */
    for (i = 0; i < NumberOfPackets; i++)
    {
        PNDIS_PACKET Packet = PacketArray[i];

        /* The miniport gets it back as soon as we return; nobody holds it */
        if (NDIS_GET_PACKET_STATUS(Packet) == NDIS_STATUS_RESOURCES)
        {
            NDIS_DbgPrint(MID_TRACE, ("Miniport needs the packet back immediately\n"));
            continue;
        }

        if (Adapter->IsNdis6 ||
            (Adapter->NdisMiniportBlock.Flags & NDIS_ATTRIBUTE_DESERIALIZE))
        {
            /* NOTE: Unlike serialized miniports, a deserialized one
             * REQUIRES its MiniportReturnPacket for each packet, even one
             * that can be reused immediately, it is not implied! */
            if (InterlockedExchangeAdd(&MINI_PACKET_REFS(Packet),
                                       -MINI_INDICATION_REFS) == MINI_INDICATION_REFS)
            {
                MiniReleaseReceivedPacket(Packet);
            }
        }
        else
        {
            /*
             * NDIS_STATUS_PENDING means the miniport waits for its
             * MiniportReturnPacket, NDIS_STATUS_SUCCESS that it has the
             * packet back when we return. Say pending before letting go of
             * the packet: once our references are gone, a protocol can
             * return the packet at any time.
             */
            NDIS_SET_PACKET_STATUS(Packet, NDIS_STATUS_PENDING);
            if (InterlockedExchangeAdd(&MINI_PACKET_REFS(Packet),
                                       -MINI_INDICATION_REFS) == MINI_INDICATION_REFS)
            {
                NDIS_SET_PACKET_STATUS(Packet, NDIS_STATUS_SUCCESS);
            }
        }
    }
}

static
VOID
MiniIndicateReset(
    PLOGICAL_ADAPTER Adapter,
    NDIS_STATUS      StatusCode)
/*
 * FUNCTION: Tells the protocols that a reset starts (NDIS_STATUS_RESET_START)
 *           or ended (NDIS_STATUS_RESET_END)
 */
{
    if (Adapter->IsNdis6)
    {
        Ndis6IndicateReset(Adapter, StatusCode);
        return;
    }

    NdisMIndicateStatus(Adapter, StatusCode, NULL, 0);
    NdisMIndicateStatusComplete(Adapter);
}

VOID NTAPI
MiniResetComplete(
    IN  NDIS_HANDLE MiniportAdapterHandle,
    IN  NDIS_STATUS Status,
    IN  BOOLEAN     AddressingReset)
{
    PLOGICAL_ADAPTER Adapter = MiniportAdapterHandle;
    PADAPTER_BINDING AdapterBinding;
    KIRQL OldIrql;

    if (AddressingReset)
        MiniDoAddressingReset(Adapter);

    MiniIndicateReset(Adapter, NDIS_STATUS_RESET_END);

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);

    if (Adapter->NdisMiniportBlock.ResetStatus != NDIS_STATUS_PENDING)
    {
        KeBugCheckEx(BUGCODE_ID_DRIVER,
                     (ULONG_PTR)MiniportAdapterHandle,
                     (ULONG_PTR)Status,
                     (ULONG_PTR)AddressingReset,
                     0);
    }

    Adapter->NdisMiniportBlock.ResetStatus = Status;

    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    for (AdapterBinding = ProNextBinding(Adapter, NULL);
         AdapterBinding != NULL;
         AdapterBinding = ProNextBinding(Adapter, AdapterBinding))
    {
        (*AdapterBinding->ProtocolBinding->Chars.ResetCompleteHandler)(
               AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
               Status);
    }
    KeLowerIrql(OldIrql);

    /* A send that the miniport refused before may go now */
    MiniKickWorker(Adapter);
}

static
VOID
MiniCompleteRequest(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_REQUEST    Request,
    NDIS_STATUS      Status)
/*
 * FUNCTION: Hands a finished request back to whoever issued it
 */
{
    PNDIS_REQUEST_MAC_BLOCK MacBlock = (PNDIS_REQUEST_MAC_BLOCK)Request->MacReserved;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    /* We may or may not be doing this request on behalf of an adapter binding */
    if (MacBlock->Binding != NULL)
    {
        /* We are, so invoke its request complete handler */
        if (MacBlock->Binding->RequestCompleteHandler != NULL)
        {
            (*MacBlock->Binding->RequestCompleteHandler)(
                MacBlock->Binding->ProtocolBindingContext,
                Request,
                Status);
        }
    }
    else if (MacBlock->Unknown1 != NULL)
    {
        /* We are doing this internally, so we'll signal this event we've stashed in the MacBlock */
        ASSERT(MacBlock->Unknown3 == NULL);
        MacBlock->Unknown3 = UlongToPtr(Status);
        KeSetEvent(MacBlock->Unknown1, IO_NO_INCREMENT, FALSE);
    }
    else
    {
        /* Issued internally without anyone waiting for it */
        ExFreePool(Request);
    }
}

static
NDIS_STATUS
MiniIssueRequest(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_REQUEST    NdisRequest);

static
VOID
MiniStartQueuedRequests(
    PLOGICAL_ADAPTER Adapter)
/*
 * FUNCTION: Issues the requests that were queued behind the one that just
 *           finished, oldest first, until one of them is pending
 */
{
    PNDIS_MINIPORT_WORK_ITEM WorkItem;
    PNDIS_REQUEST Request;
    NDIS_STATUS Status;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (;;)
    {
        KeAcquireSpinLockAtDpcLevel(&Adapter->NdisMiniportBlock.Lock);
        WorkItem = Adapter->RequestQueueHead;
        if (!WorkItem || Adapter->NdisMiniportBlock.PendingRequest)
        {
            /* Nothing queued, or the request in progress starts the queue
             * when it finishes */
            KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);
            break;
        }
        Adapter->RequestQueueHead = (PNDIS_MINIPORT_WORK_ITEM)WorkItem->Link.Next;
        if (!Adapter->RequestQueueHead)
            Adapter->RequestQueueTail = NULL;
        Request = WorkItem->WorkItemContext;
        Adapter->NdisMiniportBlock.PendingRequest = Request;
        KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);

        ExFreePool(WorkItem);

        Status = MiniIssueRequest(Adapter, Request);
        if (Status == NDIS_STATUS_PENDING)
            break;

        MiniCompleteRequest(Adapter, Request, Status);
    }
}

VOID NTAPI
MiniRequestComplete(
    IN NDIS_HANDLE MiniportAdapterHandle,
    IN NDIS_STATUS Status)
/*
 * FUNCTION: Completes the adapter's request in progress (PendingRequest),
 *           which the miniport pended or NDIS deferred
 */
{
    PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)MiniportAdapterHandle;
    PNDIS_REQUEST Request;
    KIRQL OldIrql;

    NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);

    KeAcquireSpinLockAtDpcLevel(&Adapter->NdisMiniportBlock.Lock);
    Request = Adapter->NdisMiniportBlock.PendingRequest;
    Adapter->NdisMiniportBlock.PendingRequest = NULL;
    KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);

    /* The miniport completed a request it was never given */
    ASSERT(Request != NULL);

    MiniCompleteRequest(Adapter, Request, Status);
    MiniStartQueuedRequests(Adapter);

    KeLowerIrql(OldIrql);
}

VOID
MiniEndSend(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET     Packet,
    NDIS_STATUS      Status,
    BOOLEAN          KickWorker)
/*
 * FUNCTION: Tells the protocol that a packet it sent is complete
 * ARGUMENTS:
 *     Adapter    = Adapter the packet was sent on
 *     Packet     = The packet
 *     Status     = Status of the send
 *     KickWorker = Whether a send waiting for the miniport may go now
 */
{
    PADAPTER_BINDING AdapterBinding;
    KIRQL OldIrql;
    PSCATTER_GATHER_LIST SGList;

    NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

    AdapterBinding = (PADAPTER_BINDING)Packet->Reserved[1];

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);

    if (Adapter->NdisMiniportBlock.ScatterGatherListSize != 0)
    {
        NDIS_DbgPrint(MAX_TRACE, ("Freeing Scatter/Gather list\n"));

        SGList = NDIS_PER_PACKET_INFO_FROM_PACKET(Packet,
                                                  ScatterGatherListPacketInfo);

        /* A packet that failed before it was mapped (or was looped back
         * by NDIS) has no scatter/gather list */
        if (SGList)
        {
            Adapter->NdisMiniportBlock.SystemAdapterObject->
                DmaOperations->PutScatterGatherList(
                               Adapter->NdisMiniportBlock.SystemAdapterObject,
                               SGList,
                               TRUE);

            NDIS_PER_PACKET_INFO_FROM_PACKET(Packet,
                                             ScatterGatherListPacketInfo) = NULL;
        }
    }

    (*AdapterBinding->ProtocolBinding->Chars.SendCompleteHandler)(
        AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
        Packet,
        Status);

    KeLowerIrql(OldIrql);

    if (KickWorker)
        MiniKickWorker(Adapter);

    /* The protocol may have closed the binding: it can go now, and the
     * adapter after it */
    ProSendDone(AdapterBinding);
}

VOID NTAPI
MiniSendComplete(
    IN  NDIS_HANDLE     MiniportAdapterHandle,
    IN  PNDIS_PACKET    Packet,
    IN  NDIS_STATUS     Status)
/*
 * FUNCTION: Forwards a message to the initiating protocol saying
 *           that a packet was handled
 * ARGUMENTS:
 *     NdisAdapterHandle = Handle input to MiniportInitialize
 *     Packet            = Pointer to NDIS packet that was sent
 *     Status            = Status of send operation
 */
{
    MiniEndSend(MiniportAdapterHandle, Packet, Status, TRUE);
}


VOID NTAPI
MiniSendResourcesAvailable(
    IN  NDIS_HANDLE MiniportAdapterHandle)
{
    /* Run the work if anything is waiting */
    MiniKickWorker((PLOGICAL_ADAPTER)MiniportAdapterHandle);
}


VOID NTAPI
MiniTransferDataComplete(
    IN  NDIS_HANDLE     MiniportAdapterHandle,
    IN  PNDIS_PACKET    Packet,
    IN  NDIS_STATUS     Status,
    IN  UINT            BytesTransferred)
{
    PADAPTER_BINDING AdapterBinding;
    KIRQL OldIrql;

    NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

    AdapterBinding = (PADAPTER_BINDING)Packet->Reserved[1];

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    (*AdapterBinding->ProtocolBinding->Chars.TransferDataCompleteHandler)(
        AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
        Packet,
        Status,
        BytesTransferred);
    KeLowerIrql(OldIrql);
}


BOOLEAN
MiniAdapterHasAddress(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET Packet)
/*
 * FUNCTION: Determines whether a packet has the same destination address as an adapter
 * ARGUMENTS:
 *     Adapter = Pointer to logical adapter object
 *     Packet  = Pointer to NDIS packet
 * RETURNS:
 *     TRUE if the destination address is that of the adapter, FALSE if not
 */
{
    UINT Length;
    PUCHAR PacketAddress;
    PUCHAR AdapterAddress;
    PNDIS_BUFFER NdisBuffer;
    UINT BufferLength;

    NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

#if DBG
    if(!Adapter)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Adapter object was null\n"));
        return FALSE;
    }

    if(!Packet)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Packet was null\n"));
        return FALSE;
    }
#endif

    NdisQueryPacket(Packet, NULL, NULL, &NdisBuffer, NULL);

    if (!NdisBuffer)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Packet contains no buffers.\n"));
        return FALSE;
    }

    NdisQueryBuffer(NdisBuffer, (PVOID)&PacketAddress, &BufferLength);

    /* FIXME: Should handle fragmented packets */

    switch (Adapter->NdisMiniportBlock.MediaType)
    {
        case NdisMedium802_3:
            Length = ETH_LENGTH_OF_ADDRESS;
            /* Destination address is the first field */
            break;

        case NdisMediumIP:
            /* No link address to loop back on */
            return FALSE;

        default:
            NDIS_DbgPrint(MIN_TRACE, ("Adapter has unsupported media type (0x%X).\n", Adapter->NdisMiniportBlock.MediaType));
            return FALSE;
    }

    if (BufferLength < Length)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Buffer is too small.\n"));
        return FALSE;
    }

    AdapterAddress = (PUCHAR)&Adapter->Address;
    NDIS_DbgPrint(MAX_TRACE, ("packet address: %x:%x:%x:%x:%x:%x adapter address: %x:%x:%x:%x:%x:%x\n",
                              *(PacketAddress), *(PacketAddress+1), *(PacketAddress+2), *(PacketAddress+3), *(PacketAddress+4), *(PacketAddress+5),
                              *(AdapterAddress), *(AdapterAddress+1), *(AdapterAddress+2), *(AdapterAddress+3), *(AdapterAddress+4), *(AdapterAddress+5)));

    return (RtlCompareMemory(PacketAddress, AdapterAddress, Length) == Length);
}


PLOGICAL_ADAPTER
MiniLocateDevice(
    PNDIS_STRING AdapterName)
/*
 * FUNCTION: Finds an adapter object by name
 * ARGUMENTS:
 *     AdapterName = Pointer to name of adapter
 * RETURNS:
 *     Pointer to logical adapter object, or NULL if none was found.
 *     If found, the adapter is referenced for the caller. The caller
 *     is responsible for dereferencing after use
 */
{
    KIRQL OldIrql;
    PLIST_ENTRY CurrentEntry;
    PLOGICAL_ADAPTER Adapter = 0;

    ASSERT(AdapterName);

    NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

    if(IsListEmpty(&AdapterListHead))
    {
        NDIS_DbgPrint(MIN_TRACE, ("No registered miniports for protocol to bind to\n"));
        return NULL;
    }

    NDIS_DbgPrint(DEBUG_MINIPORT, ("AdapterName = %wZ\n", AdapterName));

    KeAcquireSpinLock(&AdapterListLock, &OldIrql);
    {
        PLOGICAL_ADAPTER Native80211 = NULL;

        CurrentEntry = AdapterListHead.Flink;

        while (CurrentEntry != &AdapterListHead)
        {
            Adapter = CONTAINING_RECORD(CurrentEntry, LOGICAL_ADAPTER, ListEntry);

            ASSERT(Adapter);

            NDIS_DbgPrint(DEBUG_MINIPORT, ("Examining adapter 0x%lx\n", Adapter));

            /* We're technically not allowed to call this above PASSIVE_LEVEL, but it doesn't break
             * right now and I'd rather use a working API than reimplement it here */
            if (RtlCompareUnicodeString(AdapterName, &Adapter->NdisMiniportBlock.MiniportName, TRUE) == 0)
            {
                /* A native 802.11 miniport shares its name with the 802.3
                 * instance nwifi presents above it (Ndis6CreateImInstance),
                 * as the Native Wi-Fi filter does on Windows: whoever opens
                 * the adapter by name gets the 802.3 one. */
                if (Adapter->NdisMiniportBlock.MediaType != NdisMediumNative802_11)
                    break;
                if (Native80211 == NULL)
                    Native80211 = Adapter;
            }

            Adapter = NULL;
            CurrentEntry = CurrentEntry->Flink;
        }

        if (Adapter == NULL)
            Adapter = Native80211;
    }
    KeReleaseSpinLock(&AdapterListLock, OldIrql);

    if(Adapter)
    {
        NDIS_DbgPrint(DEBUG_MINIPORT, ("Leaving. Adapter found at 0x%x\n", Adapter));
    }
    else
    {
        NDIS_DbgPrint(MIN_TRACE, ("Leaving (adapter not found for %wZ).\n", AdapterName));
    }

    return Adapter;
}

NDIS_STATUS
MiniSetInformation(
    PLOGICAL_ADAPTER    Adapter,
    NDIS_OID            Oid,
    ULONG               Size,
    PVOID               Buffer,
    PULONG              BytesRead)
{
  NDIS_STATUS NdisStatus;
  PNDIS_REQUEST NdisRequest;
  KEVENT Event;
  PNDIS_REQUEST_MAC_BLOCK MacBlock;

  NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

  /* Waits for the request, which may have to wait for the miniport */
  ASSERT(KeGetCurrentIrql() < DISPATCH_LEVEL);

  NdisRequest = ExAllocatePool(NonPagedPool, sizeof(NDIS_REQUEST));
  if (!NdisRequest) {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
      return NDIS_STATUS_RESOURCES;
  }

  RtlZeroMemory(NdisRequest, sizeof(NDIS_REQUEST));

  NdisRequest->RequestType = NdisRequestSetInformation;
  NdisRequest->DATA.SET_INFORMATION.Oid = Oid;
  NdisRequest->DATA.SET_INFORMATION.InformationBuffer = Buffer;
  NdisRequest->DATA.SET_INFORMATION.InformationBufferLength = Size;

  /* We'll need to give the completion routine some way of letting us know
   * when it's finished. We'll stash a pointer to an event in the MacBlock */
  KeInitializeEvent(&Event, NotificationEvent, FALSE);
  MacBlock = (PNDIS_REQUEST_MAC_BLOCK)NdisRequest->MacReserved;
  MacBlock->Unknown1 = &Event;

  NdisStatus = MiniDoRequest(Adapter, NdisRequest);

  if (NdisStatus == NDIS_STATUS_PENDING)
  {
      KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
      NdisStatus = PtrToUlong(MacBlock->Unknown3);
  }

  *BytesRead = NdisRequest->DATA.SET_INFORMATION.BytesRead;

  ExFreePool(NdisRequest);

  return NdisStatus;
}

NDIS_STATUS
MiniQueryInformation(
    PLOGICAL_ADAPTER    Adapter,
    NDIS_OID            Oid,
    ULONG               Size,
    PVOID               Buffer,
    PULONG              BytesWritten)
/*
 * FUNCTION: Queries a logical adapter for properties
 * ARGUMENTS:
 *     Adapter      = Pointer to the logical adapter object to query
 *     Oid          = Specifies the Object ID to query for
 *     Size         = Size of the passed buffer
 *     Buffer       = Buffer for the output
 *     BytesWritten = Address of buffer to place number of bytes written
 * RETURNS:
 *     Status of operation
 */
{
  NDIS_STATUS NdisStatus;
  PNDIS_REQUEST NdisRequest;
  KEVENT Event;
  PNDIS_REQUEST_MAC_BLOCK MacBlock;

  NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

  /* Waits for the request, which may have to wait for the miniport */
  ASSERT(KeGetCurrentIrql() < DISPATCH_LEVEL);

  NdisRequest = ExAllocatePool(NonPagedPool, sizeof(NDIS_REQUEST));
  if (!NdisRequest) {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
      return NDIS_STATUS_RESOURCES;
  }

  RtlZeroMemory(NdisRequest, sizeof(NDIS_REQUEST));

  NdisRequest->RequestType = NdisRequestQueryInformation;
  NdisRequest->DATA.QUERY_INFORMATION.Oid = Oid;
  NdisRequest->DATA.QUERY_INFORMATION.InformationBuffer = Buffer;
  NdisRequest->DATA.QUERY_INFORMATION.InformationBufferLength = Size;

  /* We'll need to give the completion routine some way of letting us know
   * when it's finished. We'll stash a pointer to an event in the MacBlock */
  KeInitializeEvent(&Event, NotificationEvent, FALSE);
  MacBlock = (PNDIS_REQUEST_MAC_BLOCK)NdisRequest->MacReserved;
  MacBlock->Unknown1 = &Event;

  NdisStatus = MiniDoRequest(Adapter, NdisRequest);

  if (NdisStatus == NDIS_STATUS_PENDING)
  {
      KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
      NdisStatus = PtrToUlong(MacBlock->Unknown3);
  }

  *BytesWritten = NdisRequest->DATA.QUERY_INFORMATION.BytesWritten;

  ExFreePool(NdisRequest);

  return NdisStatus;
}

BOOLEAN
MiniCheckForHang( PLOGICAL_ADAPTER Adapter )
/*
 * FUNCTION: Checks to see if the miniport is hung
 * ARGUMENTS:
 *     Adapter = Pointer to the logical adapter object
 * RETURNS:
 *     TRUE if the miniport is hung
 *     FALSE if the miniport is not hung
 */
{
   BOOLEAN Ret = FALSE;
   KIRQL OldIrql;

   /* dev-nt6-1: NDIS 6 adapters route CheckForHang through the NDIS 6
    * CheckForHangHandlerEx in the driver block characteristics. e1000e
    * and usbrndis don't register one; other drivers may. Helper lives
    * in 60oid.c so this file doesn't need NDIS 6 struct visibility. */
   if (Adapter->IsNdis6)
   {
       extern BOOLEAN Ndis6CallCheckForHangHandlerEx(PLOGICAL_ADAPTER);
       KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
       Ret = Ndis6CallCheckForHangHandlerEx(Adapter);
       KeLowerIrql(OldIrql);
       return Ret;
   }

   if (!Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.CheckForHangHandler)
       return FALSE;

   KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
   if (MiniIsSerialized(Adapter))
   {
       /* Never concurrently with the miniport's other handlers. A miniport
        * that is busy right now is not hung: it is checked next period */
       KeAcquireSpinLockAtDpcLevel(&Adapter->SerialLock);
       if (!MiniTakeSerialization(Adapter))
       {
           KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
           KeLowerIrql(OldIrql);
           return FALSE;
       }
       KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);

       Ret = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.CheckForHangHandler)(
         Adapter->NdisMiniportBlock.MiniportAdapterContext);

       MiniReleaseSerialization(Adapter);
   }
   else
   {
       Ret = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.CheckForHangHandler)(
         Adapter->NdisMiniportBlock.MiniportAdapterContext);
   }
   KeLowerIrql(OldIrql);

   return Ret;
}

VOID
MiniDoAddressingReset(PLOGICAL_ADAPTER Adapter)
/*
 * FUNCTION: Restores the miniport's settings after a reset
 * NOTES:
 *     Called at up to DISPATCH_LEVEL (reset completion), so the requests
 *     are not waited for: they may have to wait for the miniport
 */
{
   PNDIS_REQUEST NdisRequest;

   if (Adapter->IsNdis6)
   {
       /* FIXME: Restore the packet filter and the multicast addresses. The
        * requests to an NDIS 6 miniport are waited for: use a worker thread */
       DbgPrint("NDIS: %wZ lost its addressing information in a reset\n",
                &Adapter->NdisMiniportBlock.MiniportName);
       return;
   }

   NdisRequest = ExAllocatePool(NonPagedPool, sizeof(NDIS_REQUEST));
   if (!NdisRequest)
   {
       NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
       return;
   }

   /* No binding and no event: MiniCompleteRequest frees it */
   RtlZeroMemory(NdisRequest, sizeof(NDIS_REQUEST));
   NdisRequest->RequestType = NdisRequestSetInformation;
   NdisRequest->DATA.SET_INFORMATION.Oid = OID_GEN_CURRENT_LOOKAHEAD;
   NdisRequest->DATA.SET_INFORMATION.InformationBuffer = &Adapter->NdisMiniportBlock.CurrentLookahead;
   NdisRequest->DATA.SET_INFORMATION.InformationBufferLength = sizeof(ULONG);

   if (MiniDoRequest(Adapter, NdisRequest) != NDIS_STATUS_PENDING)
       ExFreePool(NdisRequest);

   /* FIXME: Set more stuff */
}

static
NDIS_STATUS
MiniCallResetHandler(
    PLOGICAL_ADAPTER Adapter,
    PBOOLEAN         AddressingReset)
/*
 * FUNCTION: Calls the miniport's reset handler. For a serialized miniport
 *           the caller owns the serialization.
 */
{
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(!MiniIsSerialized(Adapter) || Adapter->SerialOwned);
    ASSERT(Adapter->NdisMiniportBlock.ResetStatus == NDIS_STATUS_PENDING);

    if (Adapter->IsNdis6)
        return Ndis6CallResetHandlerEx(Adapter, AddressingReset);

    *AddressingReset = TRUE;
    return (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.ResetHandler)(
            AddressingReset,
            Adapter->NdisMiniportBlock.MiniportAdapterContext);
}

NDIS_STATUS
MiniReset(
    PLOGICAL_ADAPTER Adapter)
/*
 * FUNCTION: Resets the miniport
 * ARGUMENTS:
 *     Adapter = Pointer to the logical adapter object
 * RETURNS:
 *     Status of the operation: NDIS_STATUS_PENDING if the reset completes
 *     through MiniResetComplete, NDIS_STATUS_RESET_IN_PROGRESS if another
 *     reset has not completed yet
 * NOTES:
 *     Like Windows, NDIS never calls a serialized miniport's MiniportReset
 *     concurrently with its other handlers: if the miniport is busy, its
 *     owner resets it when it releases the miniport.
 */
{
   NDIS_STATUS Status;
   KIRQL OldIrql;
   BOOLEAN AddressingReset = TRUE;

   /* MiniportResetEx is optional */
   if (Adapter->IsNdis6 && !Ndis6HasResetHandlerEx(Adapter))
       return NDIS_STATUS_NOT_SUPPORTED;

   /* One reset at a time. ResetStatus is pending before the miniport is
    * called: it may complete the reset (MiniResetComplete) at once */
   KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
   if (Adapter->NdisMiniportBlock.ResetStatus == NDIS_STATUS_PENDING)
   {
       KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
       return NDIS_STATUS_RESET_IN_PROGRESS;
   }
   Adapter->NdisMiniportBlock.ResetStatus = NDIS_STATUS_PENDING;
   KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

   MiniIndicateReset(Adapter, NDIS_STATUS_RESET_START);

   KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
   if (MiniIsSerialized(Adapter))
   {
       KeAcquireSpinLockAtDpcLevel(&Adapter->SerialLock);
       if (!MiniTakeSerialization(Adapter))
       {
           /* The owner resets the miniport when it releases it; the reset
            * then completes like a pended one */
           ASSERT(!Adapter->SerialResetDeferred);
           Adapter->SerialResetDeferred = TRUE;
           KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
           KeLowerIrql(OldIrql);
           return NDIS_STATUS_PENDING;
       }
       KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);

       Status = MiniCallResetHandler(Adapter, &AddressingReset);

       MiniReleaseSerialization(Adapter);
   }
   else
   {
       Status = MiniCallResetHandler(Adapter, &AddressingReset);
   }
   KeLowerIrql(OldIrql);

   if (Status != NDIS_STATUS_PENDING) {
       KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
       Adapter->NdisMiniportBlock.ResetStatus = Status;
       KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

       if (AddressingReset)
           MiniDoAddressingReset(Adapter);

       MiniIndicateReset(Adapter, NDIS_STATUS_RESET_END);

       /* A send that the miniport refused before may go now */
       MiniKickWorker(Adapter);
   }

   return Status;
}

VOID NTAPI
MiniportHangDpc(
        PKDPC Dpc,
        PVOID DeferredContext,
        PVOID SystemArgument1,
        PVOID SystemArgument2)
{
  PLOGICAL_ADAPTER Adapter = DeferredContext;

  /* dev-nt6-1: NDIS 6 adapters never have the legacy WakeUpDpcTimer
   * armed (the bridge never starts it). If we somehow get here for an
   * NDIS 6 adapter, bail. */
  if (Adapter && Adapter->IsNdis6)
      return;

  if (MiniCheckForHang(Adapter)) {
      NDIS_DbgPrint(MIN_TRACE, ("Miniport detected adapter hang\n"));
      MiniReset(Adapter);
  }
}

VOID
MiniKickWorker(
    PLOGICAL_ADAPTER Adapter)
/*
 * FUNCTION: Makes sure the work queue gets serviced: starts MiniportWorker
 *           if it is neither queued nor running, otherwise has it make
 *           another pass
 */
{
    KIRQL OldIrql;
    BOOLEAN Queue = FALSE;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    if (Adapter->WorkQueueHead || Adapter->NdisMiniportBlock.FirstPendingPacket)
    {
        if (Adapter->WorkerQueued)
        {
            Adapter->WorkerRerun = TRUE;
        }
        else
        {
            Adapter->WorkerQueued = TRUE;
            KeClearEvent(&Adapter->WorkerIdleEvent);
            Queue = TRUE;
        }
    }
    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    if (Queue)
    {
        ASSERT(Adapter->WorkerItem);
        IoQueueWorkItem(Adapter->WorkerItem, MiniportWorker, DelayedWorkQueue, NULL);
    }
}

BOOLEAN
MiniIsSerialized(
    PLOGICAL_ADAPTER Adapter)
{
    return !Adapter->IsNdis6 &&
           !(Adapter->NdisMiniportBlock.Flags & NDIS_ATTRIBUTE_DESERIALIZE);
}

VOID
MiniRunHandleInterrupt(
    PLOGICAL_ADAPTER Adapter)
/*
 * FUNCTION: Runs the miniport's deferred interrupt handler and re-enables
 *           its interrupt. For a serialized miniport the caller owns the
 *           serialization.
 */
{
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(!MiniIsSerialized(Adapter) || Adapter->SerialOwned);

    (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.HandleInterruptHandler)(
        Adapter->NdisMiniportBlock.MiniportAdapterContext);

    if (Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.EnableInterruptHandler)
        (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.EnableInterruptHandler)(
            Adapter->NdisMiniportBlock.MiniportAdapterContext);
}

static
NDIS_STATUS
MiniCallRequestHandler(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_REQUEST    NdisRequest);

VOID
MiniReleaseSerialization(
    PLOGICAL_ADAPTER Adapter)
/*
 * FUNCTION: Ends a serialized MiniportXxx call. Before giving up ownership,
 *           runs the calls deferred to us; afterwards starts the
 *           worker for the sends that were queued while we owned the miniport.
 */
{
    BOOLEAN KickSend;
    BOOLEAN CompleteRequest = FALSE;
    NDIS_STATUS RequestStatus = NDIS_STATUS_SUCCESS;
    PNDIS_REQUEST Request;
    BOOLEAN CompleteReset = FALSE;
    BOOLEAN AddressingReset = FALSE;
    NDIS_STATUS ResetStatus = NDIS_STATUS_SUCCESS;
    PNDIS_PACKET Packet;
    PNDIS_MINIPORT_TIMER Timer;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    for (;;)
    {
        KeAcquireSpinLockAtDpcLevel(&Adapter->SerialLock);
        ASSERT(Adapter->SerialOwned);

        if (Adapter->SerialDpcDeferred)
        {
            Adapter->SerialDpcDeferred = FALSE;
            KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
            MiniRunHandleInterrupt(Adapter);
            continue;
        }

        if (Adapter->SerialReturnHead)
        {
            /* Returned while the miniport was busy */
            Packet = Adapter->SerialReturnHead;
            Adapter->SerialReturnHead = MINI_RETURN_LINK(Packet);
            if (!Adapter->SerialReturnHead)
                Adapter->SerialReturnTail = NULL;
            KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
            MiniCallReturnPacket(Adapter, Packet);
            continue;
        }

        if (Adapter->NdisMiniportBlock.TimerQueue)
        {
            /* Expired while the miniport was busy */
            Timer = Adapter->NdisMiniportBlock.TimerQueue;
            Adapter->NdisMiniportBlock.TimerQueue = Timer->NextDeferredTimer;
            Timer->NextDeferredTimer = NULL;
            KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
            MiniRunTimer(Adapter, Timer);
            continue;
        }

        if (Adapter->SerialResetDeferred)
        {
            /* A reset found the miniport busy: reset it now */
            Adapter->SerialResetDeferred = FALSE;
            KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
            ASSERT(!CompleteReset);

            ResetStatus = MiniCallResetHandler(Adapter, &AddressingReset);
            CompleteReset = (ResetStatus != NDIS_STATUS_PENDING);
            continue;
        }

        if (Adapter->SerialRequestDeferred)
        {
            /* The request in progress found the miniport busy: issue it */
            Adapter->SerialRequestDeferred = FALSE;
            KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);

            KeAcquireSpinLockAtDpcLevel(&Adapter->NdisMiniportBlock.Lock);
            Request = Adapter->NdisMiniportBlock.PendingRequest;
            KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);
            ASSERT(Request != NULL);
            ASSERT(!CompleteRequest);

            RequestStatus = MiniCallRequestHandler(Adapter, Request);
            CompleteRequest = (RequestStatus != NDIS_STATUS_PENDING);
            continue;
        }

        KickSend = Adapter->SerialSendDeferred;
        Adapter->SerialSendDeferred = FALSE;
        Adapter->SerialOwned = FALSE;
        Adapter->SerialOwnerCpu = MAXULONG;
        KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
        break;
    }

    /* Their issuers were told they are pending: complete them as if the
     * miniport had */
    if (CompleteRequest)
        MiniRequestComplete(Adapter, RequestStatus);

    if (CompleteReset)
        MiniResetComplete(Adapter, ResetStatus, AddressingReset);

    if (KickSend)
        MiniKickWorker(Adapter);
}

static
BOOLEAN
MiniInsertSendWorkItem(
    PLOGICAL_ADAPTER         Adapter,
    PNDIS_MINIPORT_WORK_ITEM WorkItem,
    PNDIS_PACKET             Packet,
    BOOLEAN                  Head)
{
    KIRQL OldIrql;

    WorkItem->WorkItemType = NdisWorkItemSend;
    WorkItem->WorkItemContext = Packet;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    if (MiniIsPacketClosing(Packet))
    {
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        ExFreePool(WorkItem);
        return FALSE;
    }

    if (Head)
    {
        WorkItem->Link.Next = (PSINGLE_LIST_ENTRY)Adapter->WorkQueueHead;
        Adapter->WorkQueueHead = WorkItem;
        if (!Adapter->WorkQueueTail)
            Adapter->WorkQueueTail = WorkItem;
    }
    else
    {
        WorkItem->Link.Next = NULL;
        if (!Adapter->WorkQueueHead)
            Adapter->WorkQueueHead = WorkItem;
        else
            Adapter->WorkQueueTail->Link.Next = (PSINGLE_LIST_ENTRY)WorkItem;
        Adapter->WorkQueueTail = WorkItem;
    }
    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    return TRUE;
}

NDIS_STATUS
MiniSendSerialized(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET     Packet,
    BOOLEAN          Requeue,
    PBOOLEAN         Queued)
/*
 * FUNCTION: Hands one packet to a serialized miniport's MiniportSend(Packets)
 * ARGUMENTS:
 *     Adapter = Serialized adapter
 *     Packet  = Packet to send
 *     Requeue = TRUE if the packet came off the work queue (it goes back to
 *               the head of the queue if it has to wait again)
 *     Queued  = Set to TRUE if the packet waits in the work queue: whoever
 *               ends the wait (the owner releasing the miniport, a send
 *               completion) kicks the worker
 * RETURNS:
 *     NDIS_STATUS_PENDING if the miniport (or NDIS, on its behalf) owns the
 *     packet and will complete it, otherwise the final status of the send.
 * NOTES:
 *     Called at DISPATCH_LEVEL. Like Windows, NDIS never calls a serialized
 *     miniport's send and interrupt handlers concurrently: the miniport's
 *     transmit ring state is not otherwise protected. A send that finds the
 *     miniport busy (another CPU, or a re-entrant send from inside one of
 *     its own calls) is queued and issued by the worker once the owner
 *     releases the miniport.
 */
{
    PNDIS_MINIPORT_WORK_ITEM WorkItem;
    NDIS_STATUS NdisStatus;
    BOOLEAN Wait;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(MiniIsSerialized(Adapter));

    *Queued = FALSE;

    /* Allocated up front: queueing a packet that has to wait cannot fail */
    WorkItem = ExAllocatePool(NonPagedPool, sizeof(NDIS_MINIPORT_WORK_ITEM));
    if (!WorkItem)
        return NDIS_STATUS_RESOURCES;

    KeAcquireSpinLockAtDpcLevel(&Adapter->SerialLock);
    if (!MiniTakeSerialization(Adapter))
    {
        /* The owner starts the worker when it releases the miniport */
        *Queued = MiniInsertSendWorkItem(Adapter, WorkItem, Packet, Requeue);
        if (*Queued)
            Adapter->SerialSendDeferred = TRUE;
        KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
        return *Queued ? NDIS_STATUS_PENDING : NDIS_STATUS_CLOSING;
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);

    /* A packet the miniport refused with NDIS_STATUS_RESOURCES is resent
     * first, on its next send completion (MiniSendComplete) */
    KeAcquireSpinLockAtDpcLevel(&Adapter->NdisMiniportBlock.Lock);
    Wait = (Adapter->NdisMiniportBlock.FirstPendingPacket != NULL);
    KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);

    if (Wait)
    {
        *Queued = MiniInsertSendWorkItem(Adapter, WorkItem, Packet, Requeue);
        NdisStatus = *Queued ? NDIS_STATUS_PENDING : NDIS_STATUS_CLOSING;
    }
    else
    {
        ExFreePool(WorkItem);

        if (Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendPacketsHandler)
        {
            NDIS_DbgPrint(MAX_TRACE, ("Calling miniport's SendPackets handler\n"));
            (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendPacketsHandler)(
                Adapter->NdisMiniportBlock.MiniportAdapterContext, &Packet, 1);
            NdisStatus = NDIS_GET_PACKET_STATUS(Packet);
        }
        else
        {
            NDIS_DbgPrint(MAX_TRACE, ("Calling miniport's Send handler\n"));
            NdisStatus = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendHandler)(
                          Adapter->NdisMiniportBlock.MiniportAdapterContext, Packet, Packet->Private.Flags);
        }

        if (NdisStatus == NDIS_STATUS_RESOURCES)
        {
            /* Requeuing at the top takes no allocation */
            NdisStatus = MiniQueueWorkItem(Adapter, NdisWorkItemSend, Packet, TRUE);
            ASSERT(NdisStatus == NDIS_STATUS_SUCCESS || NdisStatus == NDIS_STATUS_CLOSING);
            if (NdisStatus == NDIS_STATUS_SUCCESS)
            {
                NdisStatus = NDIS_STATUS_PENDING;
                *Queued = TRUE;
            }
        }
    }

    MiniReleaseSerialization(Adapter);

    return NdisStatus;
}

NDIS_STATUS
FASTCALL
MiniQueueWorkItem(
    PLOGICAL_ADAPTER     Adapter,
    NDIS_WORK_ITEM_TYPE  WorkItemType,
    PVOID                WorkItemContext,
    BOOLEAN              Top)
/*
 * FUNCTION: Queues a work item for execution at a later time
 * ARGUMENTS:
 *     Adapter         = Pointer to the logical adapter object to queue work item on
 *     WorkItemType    = Type of work item to queue
 *     WorkItemContext = Pointer to context information for work item
 *     Top             = Requeue a send the miniport refused, ahead of the others
 * RETURNS:
 *     NDIS_STATUS_SUCCESS if queued; NDIS_STATUS_RESOURCES, or
 *     NDIS_STATUS_CLOSING for a packet of a closed binding, if not, and the
 *     caller still owns the work (it must fail it)
 */
{
    PNDIS_MINIPORT_WORK_ITEM MiniportWorkItem;
    KIRQL OldIrql;

    NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

    ASSERT(Adapter);

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    if ((WorkItemType == NdisWorkItemSend || WorkItemType == NdisWorkItemSendLoopback) &&
        MiniIsPacketClosing(WorkItemContext))
    {
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        return NDIS_STATUS_CLOSING;
    }

    if (Top)
    {
        if (WorkItemType == NdisWorkItemSend)
        {
            NDIS_DbgPrint(MIN_TRACE, ("Requeuing failed packet (%x).\n", WorkItemContext));
            /* One slot: only the serialization owner requeues, and it
             * never sends while a refused packet is still waiting */
            ASSERT(Adapter->NdisMiniportBlock.FirstPendingPacket == NULL);
            Adapter->NdisMiniportBlock.FirstPendingPacket = WorkItemContext;
        }
        else
        {
            //This should never happen
            ASSERT(FALSE);
        }
    }
    else
    {
        MiniportWorkItem = ExAllocatePool(NonPagedPool, sizeof(NDIS_MINIPORT_WORK_ITEM));
        if (!MiniportWorkItem)
        {
            KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
            NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
            return NDIS_STATUS_RESOURCES;
        }

        MiniportWorkItem->WorkItemType    = WorkItemType;
        MiniportWorkItem->WorkItemContext = WorkItemContext;

        /* safe due to adapter lock held */
        MiniportWorkItem->Link.Next = NULL;
        if (!Adapter->WorkQueueHead)
        {
            Adapter->WorkQueueHead = MiniportWorkItem;
            Adapter->WorkQueueTail = MiniportWorkItem;
        }
        else
        {
            Adapter->WorkQueueTail->Link.Next = (PSINGLE_LIST_ENTRY)MiniportWorkItem;
            Adapter->WorkQueueTail = MiniportWorkItem;
        }
    }

    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS
FASTCALL
MiniDequeueWorkItem(
    PLOGICAL_ADAPTER    Adapter,
    NDIS_WORK_ITEM_TYPE *WorkItemType,
    PVOID               *WorkItemContext)
/*
 * FUNCTION: Dequeues a work item from the work queue of a logical adapter
 * ARGUMENTS:
 *     Adapter         = Pointer to the logical adapter object to dequeue work item from
 *     AdapterBinding  = Address of buffer for adapter binding for this request
 *     WorkItemType    = Address of buffer for work item type
 *     WorkItemContext = Address of buffer for pointer to context information
 * NOTES:
 *     Adapter lock must be held when called
 * RETURNS:
 *     Status of operation
 */
{
    PNDIS_MINIPORT_WORK_ITEM MiniportWorkItem;
    PNDIS_PACKET Packet;

    NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

    MiniportWorkItem = Adapter->WorkQueueHead;

    if ((Packet = Adapter->NdisMiniportBlock.FirstPendingPacket))
    {
        Adapter->NdisMiniportBlock.FirstPendingPacket = NULL;

        *WorkItemType = NdisWorkItemSend;
        *WorkItemContext = Packet;

        return NDIS_STATUS_SUCCESS;
    }
    else if (MiniportWorkItem)
    {
        /* safe due to adapter lock held */
        Adapter->WorkQueueHead = (PNDIS_MINIPORT_WORK_ITEM)MiniportWorkItem->Link.Next;

        if (MiniportWorkItem == Adapter->WorkQueueTail)
            Adapter->WorkQueueTail = NULL;

        *WorkItemType    = MiniportWorkItem->WorkItemType;
        *WorkItemContext = MiniportWorkItem->WorkItemContext;

        ExFreePool(MiniportWorkItem);

        return NDIS_STATUS_SUCCESS;
    }
    else
    {
        /* Drained */
        return NDIS_STATUS_FAILURE;
    }
}

static
NDIS_STATUS
MiniCallRequestHandler(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_REQUEST    NdisRequest)
/*
 * FUNCTION: Calls the miniport's request handler for the adapter's request
 *           in progress. For a serialized miniport the caller owns the
 *           serialization.
 */
{
    NDIS_STATUS Status;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(!MiniIsSerialized(Adapter) || Adapter->SerialOwned);
    ASSERT(Adapter->NdisMiniportBlock.PendingRequest == NdisRequest);

    if (!Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.CoRequestHandler)
    {
        switch (NdisRequest->RequestType)
        {
        case NdisRequestQueryInformation:
            Status = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.QueryInformationHandler)(
                Adapter->NdisMiniportBlock.MiniportAdapterContext,
                NdisRequest->DATA.QUERY_INFORMATION.Oid,
                NdisRequest->DATA.QUERY_INFORMATION.InformationBuffer,
                NdisRequest->DATA.QUERY_INFORMATION.InformationBufferLength,
                (PULONG)&NdisRequest->DATA.QUERY_INFORMATION.BytesWritten,
                (PULONG)&NdisRequest->DATA.QUERY_INFORMATION.BytesNeeded);
            break;

        case NdisRequestSetInformation:
            Status = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SetInformationHandler)(
                Adapter->NdisMiniportBlock.MiniportAdapterContext,
                NdisRequest->DATA.SET_INFORMATION.Oid,
                NdisRequest->DATA.SET_INFORMATION.InformationBuffer,
                NdisRequest->DATA.SET_INFORMATION.InformationBufferLength,
                (PULONG)&NdisRequest->DATA.SET_INFORMATION.BytesRead,
                (PULONG)&NdisRequest->DATA.SET_INFORMATION.BytesNeeded);
            break;

        default:
            NDIS_DbgPrint(MIN_TRACE, ("Bad request type\n"));
            Status = NDIS_STATUS_FAILURE;
        }
    }
    else
    {
        Status = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.CoRequestHandler)(
            Adapter->NdisMiniportBlock.MiniportAdapterContext,
            NULL, /* FIXME */
            NdisRequest);
    }

    return Status;
}

static
NDIS_STATUS
MiniIssueRequest(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_REQUEST    NdisRequest)
/*
 * FUNCTION: Hands the adapter's request in progress (PendingRequest) to the
 *           miniport
 * RETURNS:
 *     NDIS_STATUS_PENDING if it will be completed through MiniRequestComplete,
 *     otherwise its final status: PendingRequest is cleared and the caller
 *     completes it
 * NOTES:
 *     Called at DISPATCH_LEVEL. Like Windows, NDIS never calls a serialized
 *     miniport's request handlers concurrently with its send or interrupt
 *     handlers: if the miniport is busy, its owner issues the request when
 *     it releases the miniport (MiniReleaseSerialization).
 */
{
    NDIS_STATUS Status;

    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);
    ASSERT(Adapter->NdisMiniportBlock.PendingRequest == NdisRequest);

    if (MiniIsSerialized(Adapter))
    {
        KeAcquireSpinLockAtDpcLevel(&Adapter->SerialLock);
        if (!MiniTakeSerialization(Adapter))
        {
            /* One request at a time: nothing else can be deferred */
            ASSERT(!Adapter->SerialRequestDeferred);
            Adapter->SerialRequestDeferred = TRUE;
            KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);
            return NDIS_STATUS_PENDING;
        }
        KeReleaseSpinLockFromDpcLevel(&Adapter->SerialLock);

        Status = MiniCallRequestHandler(Adapter, NdisRequest);

        MiniReleaseSerialization(Adapter);
    }
    else
    {
        Status = MiniCallRequestHandler(Adapter, NdisRequest);
    }

    if (Status != NDIS_STATUS_PENDING)
    {
        KeAcquireSpinLockAtDpcLevel(&Adapter->NdisMiniportBlock.Lock);
        /* A miniport must not complete a request it did not pend */
        ASSERT(Adapter->NdisMiniportBlock.PendingRequest == NdisRequest);
        Adapter->NdisMiniportBlock.PendingRequest = NULL;
        KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);
    }

    return Status;
}

NDIS_STATUS
MiniDoRequest(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_REQUEST NdisRequest)
/*
 * FUNCTION: Sends a request to a miniport
 * ARGUMENTS:
 *     Adapter     = Adapter to send the request to
 *     NdisRequest = Pointer to NDIS request structure describing request
 * RETURNS:
 *     NDIS_STATUS_PENDING if the request will be completed (to the binding
 *     in its MAC block, or to the internal waiter), otherwise its status
 * NOTES:
 *     A miniport gets one request at a time: a request issued while
 *     another one is in progress waits behind it, in order.
 */
{
    PNDIS_MINIPORT_WORK_ITEM WorkItem;
    NDIS_STATUS Status;
    KIRQL OldIrql;
    NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

    /* dev-nt6-1: NDIS 6 adapters don't carry a legacy DriverHandle, so
     * the classic dereference below would crash on a NULL pointer. Serve
     * the request from the NDIS 6 bridge's cached attributes instead. */
    if (Adapter->IsNdis6)
    {
        extern NDIS_STATUS Ndis6LegacyDoRequest(PLOGICAL_ADAPTER, PNDIS_REQUEST);
        return Ndis6LegacyDoRequest(Adapter, NdisRequest);
    }

    /* Allocated up front: queueing a request that has to wait cannot fail */
    WorkItem = ExAllocatePool(NonPagedPool, sizeof(NDIS_MINIPORT_WORK_ITEM));
    if (!WorkItem)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
        return NDIS_STATUS_RESOURCES;
    }

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);

    KeAcquireSpinLockAtDpcLevel(&Adapter->NdisMiniportBlock.Lock);
    if (Adapter->NdisMiniportBlock.PendingRequest || Adapter->RequestQueueHead)
    {
        /* Started by MiniStartQueuedRequests once those before it are done */
        WorkItem->WorkItemType = NdisWorkItemRequest;
        WorkItem->WorkItemContext = NdisRequest;
        WorkItem->Link.Next = NULL;
        if (Adapter->RequestQueueTail)
            Adapter->RequestQueueTail->Link.Next = (PSINGLE_LIST_ENTRY)WorkItem;
        else
            Adapter->RequestQueueHead = WorkItem;
        Adapter->RequestQueueTail = WorkItem;
        KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);
        KeLowerIrql(OldIrql);
        return NDIS_STATUS_PENDING;
    }
    Adapter->NdisMiniportBlock.PendingRequest = NdisRequest;
    KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);

    ExFreePool(WorkItem);

    Status = MiniIssueRequest(Adapter, NdisRequest);

    /* Requests issued meanwhile waited for this one */
    if (Status != NDIS_STATUS_PENDING)
        MiniStartQueuedRequests(Adapter);

    KeLowerIrql(OldIrql);

    return Status;
}

/*
 * @implemented
 */
#undef NdisMSetInformationComplete
VOID
EXPORT
NdisMSetInformationComplete(
    IN  NDIS_HANDLE MiniportAdapterHandle,
    IN  NDIS_STATUS Status)
{
  PLOGICAL_ADAPTER Adapter =
	(PLOGICAL_ADAPTER)MiniportAdapterHandle;
  KIRQL OldIrql;
  ASSERT(Adapter);
  KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
  if (Adapter->NdisMiniportBlock.SetCompleteHandler)
     (Adapter->NdisMiniportBlock.SetCompleteHandler)(MiniportAdapterHandle, Status);
  KeLowerIrql(OldIrql);
}

/*
 * @implemented
 */
#undef NdisMQueryInformationComplete
VOID
EXPORT
NdisMQueryInformationComplete(
    IN  NDIS_HANDLE MiniportAdapterHandle,
    IN  NDIS_STATUS Status)
{
    PLOGICAL_ADAPTER Adapter =
	(PLOGICAL_ADAPTER)MiniportAdapterHandle;
    KIRQL OldIrql;
    ASSERT(Adapter);
    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    if( Adapter->NdisMiniportBlock.QueryCompleteHandler )
	(Adapter->NdisMiniportBlock.QueryCompleteHandler)(MiniportAdapterHandle, Status);
    KeLowerIrql(OldIrql);
}

static
BOOLEAN
MiniRunWorkItem(
    PLOGICAL_ADAPTER    Adapter,
    NDIS_WORK_ITEM_TYPE WorkItemType,
    PVOID               WorkItemContext)
/*
 * FUNCTION: Runs one item of the work queue
 * RETURNS:
 *     TRUE if the item went back to the queue to wait for the miniport
 */
{
  KIRQL RaiseOldIrql;
  NDIS_STATUS NdisStatus;
  BOOLEAN Queued = FALSE;

      switch (WorkItemType)
      {
        case NdisWorkItemSend:
          /*
           * called by ProSend when protocols want to send packets to the miniport
           */

          /* dev-nt6-1: NDIS 6 adapters route through the Phase 3 TX
           * thunk. Drop into Ndis6TxSendPacket; if it doesn't return
           * PENDING, signal MiniSendComplete here. */
          if (Adapter->IsNdis6)
          {
              extern NDIS_STATUS Ndis6TxSendPacket(PLOGICAL_ADAPTER, PNDIS_PACKET);
              NdisStatus = Ndis6TxSendPacket(Adapter, (PNDIS_PACKET)WorkItemContext);
              if (NdisStatus != NDIS_STATUS_PENDING)
                  MiniSendComplete(Adapter, (PNDIS_PACKET)WorkItemContext, NdisStatus);
              break;
          }

          if (MiniIsSerialized(Adapter))
            {
              /* Serialized miniport: issued at DISPATCH_LEVEL, never
               * concurrently with its other send/interrupt handlers */
              KeRaiseIrql(DISPATCH_LEVEL, &RaiseOldIrql);
              NdisStatus = MiniSendSerialized(Adapter, (PNDIS_PACKET)WorkItemContext, TRUE, &Queued);
              KeLowerIrql(RaiseOldIrql);
              if (Queued)
                  break;
            }
          else if(Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendPacketsHandler)
            {
              NDIS_DbgPrint(MAX_TRACE, ("Calling miniport's SendPackets handler\n"));
              (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendPacketsHandler)(
               Adapter->NdisMiniportBlock.MiniportAdapterContext, (PPNDIS_PACKET)&WorkItemContext, 1);
              NdisStatus = NDIS_STATUS_PENDING;
            }
          else
            {
              NDIS_DbgPrint(MAX_TRACE, ("Calling miniport's Send handler\n"));
              NdisStatus = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendHandler)(
                            Adapter->NdisMiniportBlock.MiniportAdapterContext, (PNDIS_PACKET)WorkItemContext,
                            ((PNDIS_PACKET)WorkItemContext)->Private.Flags);
              NDIS_DbgPrint(MAX_TRACE, ("back from miniport's send handler\n"));
            }

	    if( NdisStatus != NDIS_STATUS_PENDING ) {
		MiniSendComplete
		    ( Adapter, (PNDIS_PACKET)WorkItemContext, NdisStatus );
	    }
          break;

        case NdisWorkItemSendLoopback:
          /*
           * called by ProSend when protocols want to send loopback packets
           */
          /* XXX atm ProIndicatePacket sends a packet up via the loopback adapter only */
          NdisStatus = ProIndicatePacket(Adapter, (PNDIS_PACKET)WorkItemContext);

          if( NdisStatus != NDIS_STATUS_PENDING )
              MiniSendComplete((NDIS_HANDLE)Adapter, (PNDIS_PACKET)WorkItemContext, NdisStatus);
          break;

        case NdisWorkItemReturnPackets:
          break;

        case NdisWorkItemResetRequested:
          /* Resets are not queued (MiniReset) */
          ASSERT(FALSE);
          break;

        case NdisWorkItemResetInProgress:
          break;

        case NdisWorkItemMiniportCallback:
          break;

        case NdisWorkItemRequest:
          /* Requests wait in their own queue (MiniDoRequest) */
          ASSERT(FALSE);
          break;

        default:
          NDIS_DbgPrint(MIN_TRACE, ("Unknown NDIS work item type (%d).\n", WorkItemType));
          break;
      }

  return Queued;
}

VOID
NTAPI
MiniportWorker(IN PDEVICE_OBJECT DeviceObject, IN PVOID Context)
/*
 * FUNCTION: Services the adapter's work queue (MiniKickWorker), until it is
 *           drained or its head has to wait for the miniport
 */
{
  PLOGICAL_ADAPTER Adapter = DeviceObject->DeviceExtension;
  KIRQL OldIrql;
  NDIS_STATUS NdisStatus;
  PVOID WorkItemContext;
  NDIS_WORK_ITEM_TYPE WorkItemType;

  UNREFERENCED_PARAMETER(Context);

  for (;;)
    {
      KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
      ASSERT(Adapter->WorkerQueued);
      Adapter->WorkerRerun = FALSE;
      NdisStatus = MiniDequeueWorkItem(Adapter, &WorkItemType, &WorkItemContext);
      if (NdisStatus != NDIS_STATUS_SUCCESS)
        {
          Adapter->WorkerQueued = FALSE;
          KeSetEvent(&Adapter->WorkerIdleEvent, IO_NO_INCREMENT, FALSE);
          KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
          return;
        }
      KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

      if (!MiniRunWorkItem(Adapter, WorkItemType, WorkItemContext))
          continue;

      /* The item waits for the miniport again, and whoever ends the wait
       * kicks the worker: stop, unless that already happened */
      KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
      if (!Adapter->WorkerRerun)
        {
          Adapter->WorkerQueued = FALSE;
          KeSetEvent(&Adapter->WorkerIdleEvent, IO_NO_INCREMENT, FALSE);
          KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
          return;
        }
      KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
    }
}


VOID
NTAPI
MiniStatus(
    IN NDIS_HANDLE  MiniportHandle,
    IN NDIS_STATUS  GeneralStatus,
    IN PVOID  StatusBuffer,
    IN UINT  StatusBufferSize)
{
    PLOGICAL_ADAPTER Adapter = MiniportHandle;
    PADAPTER_BINDING AdapterBinding;
    KIRQL OldIrql;

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    for (AdapterBinding = ProNextBinding(Adapter, NULL);
         AdapterBinding != NULL;
         AdapterBinding = ProNextBinding(Adapter, AdapterBinding))
    {
       (*AdapterBinding->ProtocolBinding->Chars.StatusHandler)(
           AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
           GeneralStatus,
           StatusBuffer,
           StatusBufferSize);
    }
    KeLowerIrql(OldIrql);
}

VOID
NTAPI
MiniStatusComplete(
    IN NDIS_HANDLE  MiniportAdapterHandle)
{
    PLOGICAL_ADAPTER Adapter = MiniportAdapterHandle;
    PADAPTER_BINDING AdapterBinding;
    KIRQL OldIrql;

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
    for (AdapterBinding = ProNextBinding(Adapter, NULL);
         AdapterBinding != NULL;
         AdapterBinding = ProNextBinding(Adapter, AdapterBinding))
    {
       (*AdapterBinding->ProtocolBinding->Chars.StatusCompleteHandler)(
           AdapterBinding->NdisOpenBlock.ProtocolBindingContext);
    }
    KeLowerIrql(OldIrql);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisMCloseLog(
    IN  NDIS_HANDLE LogHandle)
{
    PNDIS_LOG Log = (PNDIS_LOG)LogHandle;
    PNDIS_MINIPORT_BLOCK Miniport = Log->Miniport;
    KIRQL OldIrql;

    NDIS_DbgPrint(MAX_TRACE, ("called: LogHandle 0x%x\n", LogHandle));

    KeAcquireSpinLock(&(Miniport)->Lock, &OldIrql);
    Miniport->Log = NULL;
    KeReleaseSpinLock(&(Miniport)->Lock, OldIrql);

    ExFreePool(Log);
}

/*
 * @implemented
 */
NDIS_STATUS
EXPORT
NdisMCreateLog(
    IN  NDIS_HANDLE     MiniportAdapterHandle,
    IN  UINT            Size,
    OUT PNDIS_HANDLE    LogHandle)
{
    PLOGICAL_ADAPTER Adapter = MiniportAdapterHandle;
    PNDIS_LOG Log;
    KIRQL OldIrql;

    NDIS_DbgPrint(MAX_TRACE, ("called: MiniportAdapterHandle 0x%x, Size %ld\n", MiniportAdapterHandle, Size));

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);

    if (Adapter->NdisMiniportBlock.Log)
    {
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        *LogHandle = NULL;
        return NDIS_STATUS_FAILURE;
    }

    Log = ExAllocatePool(NonPagedPool, Size + sizeof(NDIS_LOG));
    if (!Log)
    {
        KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);
        *LogHandle = NULL;
        return NDIS_STATUS_RESOURCES;
    }

    Adapter->NdisMiniportBlock.Log = Log;

    KeInitializeSpinLock(&Log->LogLock);

    Log->Miniport = &Adapter->NdisMiniportBlock;
    Log->TotalSize = Size;
    Log->CurrentSize = 0;
    Log->OutPtr = 0;
    Log->InPtr = 0;
    Log->Irp = NULL;

    *LogHandle = Log;

    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    return NDIS_STATUS_SUCCESS;
}

/*
 * @implemented
 */
VOID
EXPORT
NdisMDeregisterAdapterShutdownHandler(
    IN  NDIS_HANDLE MiniportHandle)
/*
 * FUNCTION: de-registers a shutdown handler
 * ARGUMENTS:  MiniportHandle:  Handle passed into MiniportInitialize
 */
{
  PLOGICAL_ADAPTER  Adapter = (PLOGICAL_ADAPTER)MiniportHandle;

  NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

  if(Adapter->BugcheckContext->ShutdownHandler) {
    KeDeregisterBugCheckCallback(Adapter->BugcheckContext->CallbackRecord);
    IoUnregisterShutdownNotification(Adapter->NdisMiniportBlock.DeviceObject);
  }
}

/*
 * @implemented
 */
VOID
EXPORT
NdisMFlushLog(
    IN  NDIS_HANDLE LogHandle)
{
    PNDIS_LOG Log = (PNDIS_LOG) LogHandle;
    KIRQL OldIrql;

    NDIS_DbgPrint(MAX_TRACE, ("called: LogHandle 0x%x\n", LogHandle));

    /* Lock object */
    KeAcquireSpinLock(&Log->LogLock, &OldIrql);

    /* Set buffers size */
    Log->CurrentSize = 0;
    Log->OutPtr = 0;
    Log->InPtr = 0;

    /* Unlock object */
    KeReleaseSpinLock(&Log->LogLock, OldIrql);
}

/*
 * @implemented
 */
#undef NdisMIndicateStatus
VOID
EXPORT
NdisMIndicateStatus(
    IN  NDIS_HANDLE MiniportAdapterHandle,
    IN  NDIS_STATUS GeneralStatus,
    IN  PVOID       StatusBuffer,
    IN  UINT        StatusBufferSize)
{
    MiniStatus(MiniportAdapterHandle, GeneralStatus, StatusBuffer, StatusBufferSize);
}

/*
 * @implemented
 */
#undef NdisMIndicateStatusComplete
VOID
EXPORT
NdisMIndicateStatusComplete(
    IN  NDIS_HANDLE MiniportAdapterHandle)
{
    MiniStatusComplete(MiniportAdapterHandle);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisInitializeWrapper(
    OUT PNDIS_HANDLE    NdisWrapperHandle,
    IN  PVOID           SystemSpecific1,
    IN  PVOID           SystemSpecific2,
    IN  PVOID           SystemSpecific3)
/*
 * FUNCTION: Notifies the NDIS library that a new miniport is initializing
 * ARGUMENTS:
 *     NdisWrapperHandle = Address of buffer to place NDIS wrapper handle
 *     SystemSpecific1   = Pointer to the driver's driver object
 *     SystemSpecific2   = Pointer to the driver's registry path
 *     SystemSpecific3   = Always NULL
 * NOTES:
 *     - SystemSpecific2 goes invalid so we copy it
 */
{
  PNDIS_M_DRIVER_BLOCK Miniport;
  PUNICODE_STRING RegistryPath;
  WCHAR *RegistryBuffer;

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  ASSERT(NdisWrapperHandle);

  *NdisWrapperHandle = NULL;

#if BREAK_ON_MINIPORT_INIT
  DbgBreakPoint();
#endif

  Miniport = ExAllocatePool(NonPagedPool, sizeof(NDIS_M_DRIVER_BLOCK));

  if (!Miniport)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
      return;
    }

  RtlZeroMemory(Miniport, sizeof(NDIS_M_DRIVER_BLOCK));

  KeInitializeSpinLock(&Miniport->Lock);

  Miniport->DriverObject = (PDRIVER_OBJECT)SystemSpecific1;

  /* set the miniport's driver registry path */
  RegistryPath = ExAllocatePool(PagedPool, sizeof(UNICODE_STRING));
  if(!RegistryPath)
    {
      ExFreePool(Miniport);
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
      return;
    }

  RegistryPath->Length = ((PUNICODE_STRING)SystemSpecific2)->Length;
  RegistryPath->MaximumLength = RegistryPath->Length + sizeof(WCHAR);	/* room for 0-term */

  RegistryBuffer = ExAllocatePool(PagedPool, RegistryPath->MaximumLength);
  if(!RegistryBuffer)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
      ExFreePool(Miniport);
      ExFreePool(RegistryPath);
      return;
    }

  RtlCopyMemory(RegistryBuffer, ((PUNICODE_STRING)SystemSpecific2)->Buffer, RegistryPath->Length);
  RegistryBuffer[RegistryPath->Length/sizeof(WCHAR)] = 0;

  RegistryPath->Buffer = RegistryBuffer;
  Miniport->RegistryPath = RegistryPath;

  InitializeListHead(&Miniport->DeviceList);

  /* Put miniport in global miniport list */
  ExInterlockedInsertTailList(&MiniportListHead, &Miniport->ListEntry, &MiniportListLock);

  *NdisWrapperHandle = Miniport;
}

VOID NTAPI NdisIBugcheckCallback(
    IN PVOID   Buffer,
    IN ULONG   Length)
/*
 * FUNCTION:  Internal callback for handling bugchecks - calls adapter's shutdown handler
 * ARGUMENTS:
 *     Buffer:  Pointer to a bugcheck callback context
 *     Length:  Unused
 */
{
  PMINIPORT_BUGCHECK_CONTEXT Context = (PMINIPORT_BUGCHECK_CONTEXT)Buffer;
  ADAPTER_SHUTDOWN_HANDLER sh = (ADAPTER_SHUTDOWN_HANDLER)Context->ShutdownHandler;

   NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

  if(sh)
    sh(Context->DriverContext);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisMRegisterAdapterShutdownHandler(
    IN  NDIS_HANDLE                 MiniportHandle,
    IN  PVOID                       ShutdownContext,
    IN  ADAPTER_SHUTDOWN_HANDLER    ShutdownHandler)
/*
 * FUNCTION:  Register a shutdown handler for an adapter
 * ARGUMENTS:
 *     MiniportHandle:  Handle originally passed into MiniportInitialize
 *     ShutdownContext:  Pre-initialized bugcheck context
 *     ShutdownHandler:  Function to call to handle the bugcheck
 * NOTES:
 *     - I'm not sure about ShutdownContext
 */
{
  PLOGICAL_ADAPTER            Adapter = (PLOGICAL_ADAPTER)MiniportHandle;
  PMINIPORT_BUGCHECK_CONTEXT  BugcheckContext;

  NDIS_DbgPrint(DEBUG_MINIPORT, ("Called.\n"));

  if (Adapter->BugcheckContext != NULL)
  {
      NDIS_DbgPrint(MIN_TRACE, ("Attempted to register again for a shutdown callback\n"));
      return;
  }

  BugcheckContext = ExAllocatePool(NonPagedPool, sizeof(MINIPORT_BUGCHECK_CONTEXT));
  if(!BugcheckContext)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
      return;
    }

  BugcheckContext->ShutdownHandler = ShutdownHandler;
  BugcheckContext->DriverContext = ShutdownContext;

  BugcheckContext->CallbackRecord = ExAllocatePool(NonPagedPool, sizeof(KBUGCHECK_CALLBACK_RECORD));
  if (!BugcheckContext->CallbackRecord) {
      ExFreePool(BugcheckContext);
      return;
  }

  Adapter->BugcheckContext = BugcheckContext;

  KeInitializeCallbackRecord(BugcheckContext->CallbackRecord);

  KeRegisterBugCheckCallback(BugcheckContext->CallbackRecord, NdisIBugcheckCallback,
      BugcheckContext, sizeof(*BugcheckContext), (PUCHAR)"Ndis Miniport");

  IoRegisterShutdownNotification(Adapter->NdisMiniportBlock.DeviceObject);
}

NDIS_STATUS
DoQueries(
    PLOGICAL_ADAPTER Adapter,
    NDIS_OID AddressOID)
/*
 * FUNCTION: Queries miniport for information
 * ARGUMENTS:
 *     Adapter    = Pointer to logical adapter
 *     AddressOID = OID to use to query for current address
 * RETURNS:
 *     Status of operation
 */
{
  ULONG BytesWritten;
  NDIS_STATUS NdisStatus;

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  /* Get MAC options for adapter */
  NdisStatus = MiniQueryInformation(Adapter, OID_GEN_MAC_OPTIONS, sizeof(UINT),
                                    &Adapter->NdisMiniportBlock.MacOptions,
                                    &BytesWritten);

  if (NdisStatus != NDIS_STATUS_SUCCESS)
    {
      NDIS_DbgPrint(MIN_TRACE, ("OID_GEN_MAC_OPTIONS failed. NdisStatus (0x%X).\n", NdisStatus));
      return NdisStatus;
    }

  NDIS_DbgPrint(DEBUG_MINIPORT, ("MacOptions (0x%X).\n", Adapter->NdisMiniportBlock.MacOptions));

  /* Get current hardware address of adapter */
  NdisStatus = MiniQueryInformation(Adapter, AddressOID, Adapter->AddressLength,
                                    &Adapter->Address, &BytesWritten);

  if (NdisStatus != NDIS_STATUS_SUCCESS)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Address OID (0x%X) failed. NdisStatus (0x%X).\n", AddressOID, NdisStatus));
      return NdisStatus;
    }

#if DBG
    {
      /* 802.3 only */

      PUCHAR A = (PUCHAR)&Adapter->Address.Type.Medium802_3;

      NDIS_DbgPrint(MAX_TRACE, ("Adapter address is (%02X %02X %02X %02X %02X %02X).\n", A[0], A[1], A[2], A[3], A[4], A[5]));
    }
#endif /* DBG */

  /* Get maximum lookahead buffer size of adapter */
  NdisStatus = MiniQueryInformation(Adapter, OID_GEN_MAXIMUM_LOOKAHEAD, sizeof(ULONG),
                                    &Adapter->NdisMiniportBlock.MaximumLookahead, &BytesWritten);

  if (NdisStatus != NDIS_STATUS_SUCCESS)
    {
      NDIS_DbgPrint(MIN_TRACE, ("OID_GEN_MAXIMUM_LOOKAHEAD failed. NdisStatus (0x%X).\n", NdisStatus));
      return NdisStatus;
    }

  NDIS_DbgPrint(DEBUG_MINIPORT, ("MaxLookaheadLength (0x%X).\n", Adapter->NdisMiniportBlock.MaximumLookahead));

  /* Get current lookahead buffer size of adapter */
  NdisStatus = MiniQueryInformation(Adapter, OID_GEN_CURRENT_LOOKAHEAD, sizeof(ULONG),
                                    &Adapter->NdisMiniportBlock.CurrentLookahead, &BytesWritten);

  if (NdisStatus != NDIS_STATUS_SUCCESS)
    {
      NDIS_DbgPrint(MIN_TRACE, ("OID_GEN_CURRENT_LOOKAHEAD failed. NdisStatus (0x%X).\n", NdisStatus));
      return NdisStatus;
    }

  NdisStatus = MiniQueryInformation(Adapter, OID_GEN_MAXIMUM_SEND_PACKETS, sizeof(ULONG),
                                    &Adapter->NdisMiniportBlock.MaxSendPackets, &BytesWritten);

  if (NdisStatus != NDIS_STATUS_SUCCESS)
    {
      NDIS_DbgPrint(MIN_TRACE, ("OID_GEN_MAXIMUM_SEND_PACKETS failed. NdisStatus (0x%X).\n", NdisStatus));

      /* Set it to 1 if it fails because some drivers don't support this (?)*/
      Adapter->NdisMiniportBlock.MaxSendPackets = 1;
    }

  NDIS_DbgPrint(DEBUG_MINIPORT, ("CurLookaheadLength (0x%X).\n", Adapter->NdisMiniportBlock.CurrentLookahead));

  return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NdisIForwardIrpAndWaitCompletionRoutine(
    PDEVICE_OBJECT Fdo,
    PIRP Irp,
    PVOID Context)
{
  PKEVENT Event = Context;

  if (Irp->PendingReturned)
    KeSetEvent(Event, IO_NO_INCREMENT, FALSE);

  return STATUS_MORE_PROCESSING_REQUIRED;
}

NTSTATUS
NTAPI
NdisIForwardIrpAndWait(PLOGICAL_ADAPTER Adapter, PIRP Irp)
{
  KEVENT Event;
  NTSTATUS Status;

  KeInitializeEvent(&Event, NotificationEvent, FALSE);
  IoCopyCurrentIrpStackLocationToNext(Irp);
  IoSetCompletionRoutine(Irp, NdisIForwardIrpAndWaitCompletionRoutine, &Event,
                         TRUE, TRUE, TRUE);
  Status = IoCallDriver(Adapter->NdisMiniportBlock.NextDeviceObject, Irp);
  if (Status == STATUS_PENDING)
    {
      KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
      Status = Irp->IoStatus.Status;
    }
  return Status;
}

NTSTATUS
NTAPI
NdisICreateClose(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
  Irp->IoStatus.Status = STATUS_SUCCESS;
  Irp->IoStatus.Information = 0;

  IoCompleteRequest(Irp, IO_NO_INCREMENT);

  return STATUS_SUCCESS;
}

static
VOID
MiniHalt(
    PLOGICAL_ADAPTER Adapter)
/*
 * FUNCTION: Halts an initialized NDIS 5 miniport that no protocol is bound
 *           to. Afterwards nothing calls it any more.
 */
{
    KIRQL OldIrql;

    PAGED_CODE();

    /* MiniportHalt is not serialized with the check for hang: let one that
     * runs already finish */
    KeCancelTimer(&Adapter->NdisMiniportBlock.WakeUpDpcTimer.Timer);
    KeFlushQueuedDpcs();

    /* The sends are complete with the last binding, but the worker may be on
     * its way out still. It sets the event with the lock held */
    KeWaitForSingleObject(&Adapter->WorkerIdleEvent, Executive, KernelMode, FALSE, NULL);
    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    ASSERT(!Adapter->WorkerQueued);
    ASSERT(!Adapter->WorkQueueHead);
    ASSERT(!Adapter->NdisMiniportBlock.FirstPendingPacket);
    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    /* Set this here so MiniportISR will be forced to run for interrupts generated in MiniportHalt */
    Adapter->NdisMiniportBlock.OldPnPDeviceState = Adapter->NdisMiniportBlock.PnPDeviceState;
    Adapter->NdisMiniportBlock.PnPDeviceState = NdisPnPDeviceStopped;

    (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.HaltHandler)(
        Adapter->NdisMiniportBlock.MiniportAdapterContext);

    /* A timer DPC that already ran when the miniport cancelled the timer
     * still releases the miniport: let it finish */
    KeFlushQueuedDpcs();
    ASSERT(!Adapter->NdisMiniportBlock.TimerQueue);
}

NTSTATUS
NTAPI
NdisIPnPStartDevice(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
/*
 * FUNCTION: Handle the PnP start device event
 * ARGUMENTS:
 *     DeviceObject = Functional Device Object
 *     Irp          = IRP_MN_START_DEVICE I/O request packet
 * RETURNS:
 *     Status of operation
 */
{
  PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
  PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  NDIS_WRAPPER_CONTEXT WrapperContext;
  /* dev-nt6-1: legacy NdisIPnPStartDevice must NEVER run for NDIS 6
   * adapters — Ndis6DispatchPnp in 60driver.c owns the dispatch table
   * for NDIS 6 drivers. If this fires, the driver-object hijack is
   * broken and we'd crash on DriverHandle below anyway. */
  ASSERT(!Adapter->IsNdis6);
  NDIS_STATUS NdisStatus;
  NDIS_STATUS OpenErrorStatus;
  NTSTATUS Status;
  UINT SelectedMediumIndex = 0;
  NDIS_OID AddressOID;
  BOOLEAN Success = FALSE;
  ULONG ResourceCount;
  ULONG ResourceListSize;
  UNICODE_STRING ParamName;
  PNDIS_CONFIGURATION_PARAMETER ConfigParam;
  NDIS_HANDLE ConfigHandle;
  ULONG Size;
  LARGE_INTEGER Timeout;
  UINT MaxMulticastAddresses;
  ULONG BytesWritten;
  PLIST_ENTRY CurrentEntry;
  PPROTOCOL_BINDING ProtocolBinding;

  /*
   * Prepare wrapper context used by HW and configuration routines.
   */

  NDIS_DbgPrint(DEBUG_MINIPORT, ("Start Device %wZ\n", &Adapter->NdisMiniportBlock.MiniportName));

  NDIS_DbgPrint(MAX_TRACE, ("Inserting adapter 0x%x into adapter list\n", Adapter));

  /* Put adapter in global adapter list */
  ExInterlockedInsertTailList(&AdapterListHead, &Adapter->ListEntry, &AdapterListLock);

  Status = IoOpenDeviceRegistryKey(
    Adapter->NdisMiniportBlock.PhysicalDeviceObject, PLUGPLAY_REGKEY_DRIVER,
    KEY_ALL_ACCESS, &WrapperContext.RegistryHandle);
  if (!NT_SUCCESS(Status))
    {
      NDIS_DbgPrint(MIN_TRACE,("failed to open adapter-specific reg key\n"));
      ExInterlockedRemoveEntryList( &Adapter->ListEntry, &AdapterListLock );
      return Status;
    }

  NDIS_DbgPrint(MAX_TRACE, ("opened device reg key\n"));

  WrapperContext.DeviceObject = Adapter->NdisMiniportBlock.DeviceObject;

  /*
   * Store the adapter resources used by HW routines such as
   * NdisMQueryAdapterResources.
   */

  if (Stack->Parameters.StartDevice.AllocatedResources != NULL)
    {
      ResourceCount = Stack->Parameters.StartDevice.AllocatedResources->List[0].
                      PartialResourceList.Count;
      ResourceListSize =
        FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.
                     PartialDescriptors[ResourceCount]);

      Adapter->NdisMiniportBlock.AllocatedResources =
        ExAllocatePool(PagedPool, ResourceListSize);
      if (Adapter->NdisMiniportBlock.AllocatedResources == NULL)
        {
          NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
          ZwClose(WrapperContext.RegistryHandle);
	  ExInterlockedRemoveEntryList( &Adapter->ListEntry, &AdapterListLock );
          return STATUS_INSUFFICIENT_RESOURCES;
        }

      Adapter->NdisMiniportBlock.Resources =
        ExAllocatePool(PagedPool, ResourceListSize);
      if (!Adapter->NdisMiniportBlock.Resources)
      {
          NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
          ZwClose(WrapperContext.RegistryHandle);
          ExFreePool(Adapter->NdisMiniportBlock.AllocatedResources);
          Adapter->NdisMiniportBlock.AllocatedResources = NULL;
          ExInterlockedRemoveEntryList(&Adapter->ListEntry, &AdapterListLock);
          return STATUS_INSUFFICIENT_RESOURCES;
      }

      RtlCopyMemory(Adapter->NdisMiniportBlock.Resources,
                    Stack->Parameters.StartDevice.AllocatedResources,
                    ResourceListSize);

      RtlCopyMemory(Adapter->NdisMiniportBlock.AllocatedResources,
                    Stack->Parameters.StartDevice.AllocatedResources,
                    ResourceListSize);
    }

  if (Stack->Parameters.StartDevice.AllocatedResourcesTranslated != NULL)
    {
      ResourceCount = Stack->Parameters.StartDevice.AllocatedResourcesTranslated->List[0].
                      PartialResourceList.Count;
      ResourceListSize =
        FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.
                     PartialDescriptors[ResourceCount]);

      Adapter->NdisMiniportBlock.AllocatedResourcesTranslated =
        ExAllocatePool(PagedPool, ResourceListSize);
      if (Adapter->NdisMiniportBlock.AllocatedResourcesTranslated == NULL)
        {
          NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
          ZwClose(WrapperContext.RegistryHandle);
	  ExInterlockedRemoveEntryList( &Adapter->ListEntry, &AdapterListLock );
          return STATUS_INSUFFICIENT_RESOURCES;
        }

      RtlCopyMemory(Adapter->NdisMiniportBlock.AllocatedResourcesTranslated,
                    Stack->Parameters.StartDevice.AllocatedResourcesTranslated,
                    ResourceListSize);
   }

  /*
   * Store the Bus Type, Bus Number and Slot information. It's used by
   * the hardware routines then.
   */

  NdisOpenConfiguration(&NdisStatus, &ConfigHandle, (NDIS_HANDLE)&WrapperContext);
  if (NdisStatus != NDIS_STATUS_SUCCESS)
  {
      NDIS_DbgPrint(MIN_TRACE, ("Failed to open configuration key\n"));
      ZwClose(WrapperContext.RegistryHandle);
      ExInterlockedRemoveEntryList( &Adapter->ListEntry, &AdapterListLock );
      return NdisStatus;
  }

  Size = sizeof(ULONG);
  Status = IoGetDeviceProperty(Adapter->NdisMiniportBlock.PhysicalDeviceObject,
                               DevicePropertyLegacyBusType, Size,
                               &Adapter->NdisMiniportBlock.BusType, &Size);
  if (!NT_SUCCESS(Status) || (INTERFACE_TYPE)Adapter->NdisMiniportBlock.BusType == InterfaceTypeUndefined)
    {
      NdisInitUnicodeString(&ParamName, L"BusType");
      NdisReadConfiguration(&NdisStatus, &ConfigParam, ConfigHandle,
                            &ParamName, NdisParameterInteger);
      if (NdisStatus == NDIS_STATUS_SUCCESS)
        Adapter->NdisMiniportBlock.BusType = ConfigParam->ParameterData.IntegerData;
      else
        Adapter->NdisMiniportBlock.BusType = NdisInterfaceIsa;
    }

  Status = IoGetDeviceProperty(Adapter->NdisMiniportBlock.PhysicalDeviceObject,
                               DevicePropertyBusNumber, Size,
                               &Adapter->NdisMiniportBlock.BusNumber, &Size);
  if (!NT_SUCCESS(Status) || Adapter->NdisMiniportBlock.BusNumber == 0xFFFFFFF0)
    {
      NdisInitUnicodeString(&ParamName, L"BusNumber");
      NdisReadConfiguration(&NdisStatus, &ConfigParam, ConfigHandle,
                            &ParamName, NdisParameterInteger);
      if (NdisStatus == NDIS_STATUS_SUCCESS)
        Adapter->NdisMiniportBlock.BusNumber = ConfigParam->ParameterData.IntegerData;
      else
        Adapter->NdisMiniportBlock.BusNumber = 0;
    }
  WrapperContext.BusNumber = Adapter->NdisMiniportBlock.BusNumber;

  Status = IoGetDeviceProperty(Adapter->NdisMiniportBlock.PhysicalDeviceObject,
                               DevicePropertyAddress, Size,
                               &Adapter->NdisMiniportBlock.SlotNumber, &Size);
  if (!NT_SUCCESS(Status) || Adapter->NdisMiniportBlock.SlotNumber == (NDIS_INTERFACE_TYPE)-1)
    {
      NdisInitUnicodeString(&ParamName, L"SlotNumber");
      NdisReadConfiguration(&NdisStatus, &ConfigParam, ConfigHandle,
                            &ParamName, NdisParameterInteger);
      if (NdisStatus == NDIS_STATUS_SUCCESS)
        Adapter->NdisMiniportBlock.SlotNumber = ConfigParam->ParameterData.IntegerData;
      else
        Adapter->NdisMiniportBlock.SlotNumber = 0;
    }
  else
    {
        /* Convert slotnumber to PCI_SLOT_NUMBER */
        ULONG PciSlotNumber = Adapter->NdisMiniportBlock.SlotNumber;
        PCI_SLOT_NUMBER SlotNumber;

        SlotNumber.u.AsULONG = 0;
        SlotNumber.u.bits.DeviceNumber = (PciSlotNumber >> 16) & 0xFFFF;
        SlotNumber.u.bits.FunctionNumber = PciSlotNumber & 0xFFFF;

        Adapter->NdisMiniportBlock.SlotNumber = SlotNumber.u.AsULONG;
    }
  WrapperContext.SlotNumber = Adapter->NdisMiniportBlock.SlotNumber;

  if (Adapter->NdisMiniportBlock.BusType == NdisInterfacePci)
    Status = NdisQueryPciBusInterface(Adapter);

  NdisCloseConfiguration(ConfigHandle);

  /* Set handlers (some NDIS macros require these) */
  Adapter->NdisMiniportBlock.EthRxCompleteHandler = EthFilterDprIndicateReceiveComplete;
  Adapter->NdisMiniportBlock.EthRxIndicateHandler = EthFilterDprIndicateReceive;
  Adapter->NdisMiniportBlock.SendCompleteHandler  = MiniSendComplete;
  Adapter->NdisMiniportBlock.SendResourcesHandler = MiniSendResourcesAvailable;
  Adapter->NdisMiniportBlock.ResetCompleteHandler = MiniResetComplete;
  Adapter->NdisMiniportBlock.TDCompleteHandler    = MiniTransferDataComplete;
  Adapter->NdisMiniportBlock.PacketIndicateHandler= MiniIndicateReceivePacket;
  Adapter->NdisMiniportBlock.StatusHandler        = MiniStatus;
  Adapter->NdisMiniportBlock.StatusCompleteHandler= MiniStatusComplete;
  Adapter->NdisMiniportBlock.SendPacketsHandler   = ProSendPackets;
  Adapter->NdisMiniportBlock.QueryCompleteHandler = MiniRequestComplete;
  Adapter->NdisMiniportBlock.SetCompleteHandler   = MiniRequestComplete;

  /*
   * Call MiniportInitialize.
   */

  NDIS_DbgPrint(MID_TRACE, ("calling MiniportInitialize\n"));
  NdisStatus = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.InitializeHandler)(
    &OpenErrorStatus, &SelectedMediumIndex, &MediaArray[0],
    MEDIA_ARRAY_SIZE, Adapter, (NDIS_HANDLE)&WrapperContext);

  ZwClose(WrapperContext.RegistryHandle);

  if (NdisStatus != NDIS_STATUS_SUCCESS)
    {
      NDIS_DbgPrint(MIN_TRACE, ("MiniportInitialize() failed for an adapter (%lx).\n", NdisStatus));
      ExInterlockedRemoveEntryList( &Adapter->ListEntry, &AdapterListLock );
      if (Adapter->NdisMiniportBlock.Interrupt)
      {
          KeBugCheckEx(BUGCODE_ID_DRIVER,
                       (ULONG_PTR)Adapter,
                       (ULONG_PTR)Adapter->NdisMiniportBlock.Interrupt,
                       (ULONG_PTR)Adapter->NdisMiniportBlock.TimerQueue,
                       1);
      }
      if (Adapter->NdisMiniportBlock.TimerQueue)
      {
          KeBugCheckEx(BUGCODE_ID_DRIVER,
                       (ULONG_PTR)Adapter,
                       (ULONG_PTR)Adapter->NdisMiniportBlock.Interrupt,
                       (ULONG_PTR)Adapter->NdisMiniportBlock.TimerQueue,
                       1);
      }
      return NdisStatus;
    }

  if (SelectedMediumIndex >= MEDIA_ARRAY_SIZE)
    {
      NDIS_DbgPrint(MIN_TRACE, ("MiniportInitialize() selected a bad index\n"));
      NdisStatus = NDIS_STATUS_UNSUPPORTED_MEDIA;
      goto Halt;
    }

  Adapter->NdisMiniportBlock.MediaType = MediaArray[SelectedMediumIndex];

  switch (Adapter->NdisMiniportBlock.MediaType)
    {
      case NdisMedium802_3:
        Adapter->MediumHeaderSize = 14;       /* XXX figure out what to do about LLC */
        AddressOID = OID_802_3_CURRENT_ADDRESS;
        Adapter->AddressLength = ETH_LENGTH_OF_ADDRESS;
        NdisStatus = DoQueries(Adapter, AddressOID);
        if (NdisStatus == NDIS_STATUS_SUCCESS)
          {
            NdisStatus = MiniQueryInformation(Adapter, OID_802_3_MAXIMUM_LIST_SIZE, sizeof(UINT),
                                    &MaxMulticastAddresses, &BytesWritten);

            if (NdisStatus != NDIS_STATUS_SUCCESS)
            {
               NDIS_DbgPrint(MIN_TRACE, ("MiniQueryInformation failed (%x)\n", NdisStatus));
               goto Halt;
            }

            Success = EthCreateFilter(MaxMulticastAddresses,
                                      Adapter->Address.Type.Medium802_3,
                                      &Adapter->NdisMiniportBlock.EthDB);
            if (Success)
              ((PETHI_FILTER)Adapter->NdisMiniportBlock.EthDB)->Miniport = (PNDIS_MINIPORT_BLOCK)Adapter;
            else
              NdisStatus = NDIS_STATUS_RESOURCES;
          }
        break;

      default:
        /* FIXME: Support other types of media */
        NDIS_DbgPrint(MIN_TRACE, ("error: unsupported media\n"));
        ASSERT(FALSE);
        NdisStatus = NDIS_STATUS_FAILURE;
        goto Halt;
    }

  if (NdisStatus != NDIS_STATUS_SUCCESS)
    {
      NDIS_DbgPrint(MIN_TRACE, ("couldn't create filter (%x)\n", NdisStatus));
      goto Halt;
    }

  /* Check for a hang every two seconds if it wasn't set in MiniportInitialize */
  if (Adapter->NdisMiniportBlock.CheckForHangSeconds == 0)
      Adapter->NdisMiniportBlock.CheckForHangSeconds = 2;

  Adapter->NdisMiniportBlock.OldPnPDeviceState = Adapter->NdisMiniportBlock.PnPDeviceState;
  Adapter->NdisMiniportBlock.PnPDeviceState = NdisPnPDeviceStarted;

  IoSetDeviceInterfaceState(&Adapter->NdisMiniportBlock.SymbolicLinkName, TRUE);

  Timeout.QuadPart = Int32x32To64(Adapter->NdisMiniportBlock.CheckForHangSeconds, -1000000);
  KeSetTimerEx(&Adapter->NdisMiniportBlock.WakeUpDpcTimer.Timer, Timeout,
               Adapter->NdisMiniportBlock.CheckForHangSeconds * 1000,
               &Adapter->NdisMiniportBlock.WakeUpDpcTimer.Dpc);

  /* Put adapter in adapter list for this miniport */
  ExInterlockedInsertTailList(&Adapter->NdisMiniportBlock.DriverHandle->DeviceList, &Adapter->MiniportListEntry, &Adapter->NdisMiniportBlock.DriverHandle->Lock);

  /* Refresh bindings for all protocols */
  CurrentEntry = ProtocolListHead.Flink;
  while (CurrentEntry != &ProtocolListHead)
  {
      ProtocolBinding = CONTAINING_RECORD(CurrentEntry, PROTOCOL_BINDING, ListEntry);

      ndisBindMiniportsToProtocol(&NdisStatus, ProtocolBinding);

      CurrentEntry = CurrentEntry->Flink;
  }

  return STATUS_SUCCESS;

Halt:
  /* The miniport is initialized: its interrupt and timers may be live, and
   * the PnP manager removes the device next */
  ExInterlockedRemoveEntryList(&Adapter->ListEntry, &AdapterListLock);
  MiniHalt(Adapter);
  return NdisStatus;
}

NTSTATUS
NTAPI
NdisIPnPStopDevice(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
/*
 * FUNCTION: Handle the PnP stop device event
 * ARGUMENTS:
 *     DeviceObject = Functional Device Object
 *     Irp          = IRP_MN_STOP_DEVICE I/O request packet
 * RETURNS:
 *     Status of operation
 */
{
  PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  extern VOID Ndis6UnbindProtocolsFromAdapter(PLOGICAL_ADAPTER);

  /* dev-nt6-1: Ndis6DispatchPnp handles IRP_MN_STOP_DEVICE with a
   * pass-through; this legacy path must never run for NDIS 6 adapters. */
  ASSERT(!Adapter->IsNdis6);

  /* Remove adapter from adapter list for this miniport */
  ExInterlockedRemoveEntryList(&Adapter->MiniportListEntry, &Adapter->NdisMiniportBlock.DriverHandle->Lock);

  /* Remove adapter from global adapter list */
  ExInterlockedRemoveEntryList(&Adapter->ListEntry, &AdapterListLock);

  /* They are bound again by the next start */
  Ndis6UnbindProtocolsFromAdapter(Adapter);

  MiniHalt(Adapter);

  IoSetDeviceInterfaceState(&Adapter->NdisMiniportBlock.SymbolicLinkName, FALSE);

  if (Adapter->NdisMiniportBlock.AllocatedResources)
    {
      ExFreePool(Adapter->NdisMiniportBlock.AllocatedResources);
      Adapter->NdisMiniportBlock.AllocatedResources = NULL;
    }
  if (Adapter->NdisMiniportBlock.AllocatedResourcesTranslated)
    {
      ExFreePool(Adapter->NdisMiniportBlock.AllocatedResourcesTranslated);
      Adapter->NdisMiniportBlock.AllocatedResourcesTranslated = NULL;
    }

    if (Adapter->BusInterface.SetBusData != NULL)
    {
      if (Adapter->BusInterface.InterfaceDereference)
        Adapter->BusInterface.InterfaceDereference(Adapter->BusInterface.Context);

      Adapter->BusInterface.SetBusData = NULL;
    }

  if (Adapter->NdisMiniportBlock.Resources)
    {
      ExFreePool(Adapter->NdisMiniportBlock.Resources);
      Adapter->NdisMiniportBlock.Resources = NULL;
    }

  if (Adapter->NdisMiniportBlock.EthDB)
    {
      EthDeleteFilter(Adapter->NdisMiniportBlock.EthDB);
      Adapter->NdisMiniportBlock.EthDB = NULL;
    }

  return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NdisIShutdown(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
  PLOGICAL_ADAPTER Adapter = DeviceObject->DeviceExtension;
  PMINIPORT_BUGCHECK_CONTEXT Context = Adapter->BugcheckContext;
  ADAPTER_SHUTDOWN_HANDLER ShutdownHandler = Context->ShutdownHandler;

  ASSERT(ShutdownHandler);

  ShutdownHandler(Context->DriverContext);

  Irp->IoStatus.Status = STATUS_SUCCESS;
  Irp->IoStatus.Information = 0;

  IoCompleteRequest(Irp, IO_NO_INCREMENT);

  return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NdisIDeviceIoControl(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
  PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
  NDIS_STATUS Status = STATUS_NOT_SUPPORTED;
  ULONG ControlCode;
  ULONG Written;

  Irp->IoStatus.Information = 0;

  ASSERT(Adapter);

  ControlCode = Stack->Parameters.DeviceIoControl.IoControlCode;
  switch (ControlCode)
  {
    case IOCTL_NDIS_QUERY_GLOBAL_STATS:
      Status = MiniQueryInformation(Adapter,
                                    *(PNDIS_OID)Irp->AssociatedIrp.SystemBuffer,
                                    Stack->Parameters.DeviceIoControl.OutputBufferLength,
                                    MmGetSystemAddressForMdl(Irp->MdlAddress),
                                    &Written);
      Irp->IoStatus.Information = Written;
      break;

    case IOCTL_NDIS_RESERVED7:
      NDIS_DbgPrint(MIN_TRACE, ("NdisIDeviceIoControl: IOCTL_NDIS_RESERVED7 UNIMPLEMENTED (CORE-13831)\n"));
      Status = STATUS_NOT_IMPLEMENTED;
      break;

    default:
      NDIS_DbgPrint(MIN_TRACE, ("NdisIDeviceIoControl: unsupported control code 0x%lx\n", ControlCode));
      break;
  }

  if (Status != NDIS_STATUS_PENDING)
  {
      Irp->IoStatus.Status = Status;
      IoCompleteRequest(Irp, IO_NO_INCREMENT);
  }
  else
      IoMarkIrpPending(Irp);

  return Status;
}

static
NTSTATUS
NdisIPnPRemoveDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    NTSTATUS Status;
    PLOGICAL_ADAPTER Adapter = DeviceObject->DeviceExtension;

    /* dev-nt6-1: Ndis6DispatchPnp handles IRP_MN_REMOVE_DEVICE itself
     * (calls Ndis6CallMiniportHaltEx then Ndis6DestroyLogicalAdapter).
     * This legacy path must never run for NDIS 6 adapters. */
    ASSERT(!Adapter->IsNdis6);

    if (Adapter->NdisMiniportBlock.SymbolicLinkName.Buffer)
    {
        IoSetDeviceInterfaceState(&Adapter->NdisMiniportBlock.SymbolicLinkName, FALSE);
        RtlFreeUnicodeString(&Adapter->NdisMiniportBlock.SymbolicLinkName);
    }

    if (Adapter->NdisMiniportBlock.PnPDeviceState == NdisPnPDeviceStarted)
    {
        extern VOID Ndis6UnbindProtocolsFromAdapter(PLOGICAL_ADAPTER);

        /* Remove adapter from adapter list for this miniport */
        ExInterlockedRemoveEntryList(&Adapter->MiniportListEntry, &Adapter->NdisMiniportBlock.DriverHandle->Lock);

        /* Remove adapter from global adapter list */
        ExInterlockedRemoveEntryList(&Adapter->ListEntry, &AdapterListLock);

        /*
         * The protocols unbind while the miniport still runs: none of them
         * may keep a binding to the adapter that is freed below, and a
         * protocol closes its binding with requests to the miniport.
         */
        Ndis6UnbindProtocolsFromAdapter(Adapter);

        /* Halt the miniport before its bus driver sees the removal */
        MiniHalt(Adapter);
    }

    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoSkipCurrentIrpStackLocation(Irp);
    Status = IoCallDriver(Adapter->NdisMiniportBlock.NextDeviceObject, Irp);

    IoDetachDevice(Adapter->NdisMiniportBlock.NextDeviceObject);

    RtlFreeUnicodeString(&Adapter->NdisMiniportBlock.MiniportName);

    if (Adapter->NdisMiniportBlock.EthDB)
    {
        EthDeleteFilter(Adapter->NdisMiniportBlock.EthDB);
        Adapter->NdisMiniportBlock.EthDB = NULL;
    }

    if (Adapter->NdisMiniportBlock.Resources)
    {
        ExFreePool(Adapter->NdisMiniportBlock.Resources);
        Adapter->NdisMiniportBlock.Resources = NULL;
    }

    if (Adapter->NdisMiniportBlock.AllocatedResources)
    {
        ExFreePool(Adapter->NdisMiniportBlock.AllocatedResources);
        Adapter->NdisMiniportBlock.AllocatedResources = NULL;
    }

    if (Adapter->NdisMiniportBlock.AllocatedResourcesTranslated)
    {
        ExFreePool(Adapter->NdisMiniportBlock.AllocatedResourcesTranslated);
        Adapter->NdisMiniportBlock.AllocatedResourcesTranslated = NULL;
    }

    /* No sends without bindings: nothing kicks the worker any more */
    ASSERT(!Adapter->WorkerQueued);
    IoFreeWorkItem(Adapter->WorkerItem);

    IoDeleteDevice(DeviceObject);

    return Status;
}

NTSTATUS
NTAPI
NdisIDispatchPnp(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
  PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
  PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  NTSTATUS Status;

  switch (Stack->MinorFunction)
    {
      case IRP_MN_START_DEVICE:
        Status = NdisIForwardIrpAndWait(Adapter, Irp);
        if (NT_SUCCESS(Status) && NT_SUCCESS(Irp->IoStatus.Status))
          {
	      Status = NdisIPnPStartDevice(DeviceObject, Irp);
          }
          else
              NDIS_DbgPrint(MIN_TRACE, ("Lower driver failed device start\n"));
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;

      case IRP_MN_STOP_DEVICE:
        Status = NdisIPnPStopDevice(DeviceObject, Irp);
        if (!NT_SUCCESS(Status))
            NDIS_DbgPrint(MIN_TRACE, ("WARNING: Ignoring halt device failure! Passing the IRP down anyway\n"));
        Irp->IoStatus.Status = STATUS_SUCCESS;
        break;

      case IRP_MN_QUERY_REMOVE_DEVICE:
      case IRP_MN_QUERY_STOP_DEVICE:
        Status = NdisIPnPQueryStopDevice(DeviceObject, Irp);
        Irp->IoStatus.Status = Status;
        if (Status != STATUS_SUCCESS)
        {
            IoCompleteRequest(Irp, IO_NO_INCREMENT);
            NDIS_DbgPrint(MIN_TRACE, ("Failing miniport halt request\n"));
            return Status;
        }
        break;

      case IRP_MN_CANCEL_REMOVE_DEVICE:
      case IRP_MN_CANCEL_STOP_DEVICE:
        Status = NdisIForwardIrpAndWait(Adapter, Irp);
        if (NT_SUCCESS(Status) && NT_SUCCESS(Irp->IoStatus.Status))
        {
            Status = NdisIPnPCancelStopDevice(DeviceObject, Irp);
        }
        else
        {
            NDIS_DbgPrint(MIN_TRACE, ("Lower driver failed cancel stop/remove request\n"));
        }
        Irp->IoStatus.Status = Status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return Status;

      case IRP_MN_QUERY_PNP_DEVICE_STATE:
        Status = NDIS_STATUS_SUCCESS;
        Irp->IoStatus.Status = Status;
        Irp->IoStatus.Information |= Adapter->NdisMiniportBlock.PnPFlags;
        break;

      case IRP_MN_REMOVE_DEVICE:
        return NdisIPnPRemoveDevice(DeviceObject, Irp);

      default:
        NDIS_DbgPrint(MIN_TRACE, ("Unhandled minor function: 0x%X\n", Stack->MinorFunction));
        break;
    }

  IoSkipCurrentIrpStackLocation(Irp);
  return IoCallDriver(Adapter->NdisMiniportBlock.NextDeviceObject, Irp);
}

NTSTATUS
NTAPI
NdisIPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
  PLOGICAL_ADAPTER Adapter = DeviceObject->DeviceExtension;

  PoStartNextPowerIrp(Irp);
  IoSkipCurrentIrpStackLocation(Irp);
  return PoCallDriver(Adapter->NdisMiniportBlock.NextDeviceObject, Irp);
}

NTSTATUS
NTAPI
NdisIAddDevice(
    IN PDRIVER_OBJECT DriverObject,
    IN PDEVICE_OBJECT PhysicalDeviceObject)
/*
 * FUNCTION: Create a device for an adapter found using PnP
 * ARGUMENTS:
 *     DriverObject         = Pointer to the miniport driver object
 *     PhysicalDeviceObject = Pointer to the PDO for our adapter
 */
{
  static const WCHAR ClassKeyName[] = {'C','l','a','s','s','\\'};
  static const WCHAR LinkageKeyName[] = {'\\','L','i','n','k','a','g','e',0};
  PNDIS_M_DRIVER_BLOCK Miniport;
  PNDIS_M_DRIVER_BLOCK *MiniportPtr;
  WCHAR *LinkageKeyBuffer;
  ULONG DriverKeyLength;
  RTL_QUERY_REGISTRY_TABLE QueryTable[2];
  UNICODE_STRING ExportName;
  PDEVICE_OBJECT DeviceObject;
  PLOGICAL_ADAPTER Adapter;
  NTSTATUS Status;

  /*
   * Gain the access to the miniport data structure first.
   */

  MiniportPtr = IoGetDriverObjectExtension(DriverObject, (PVOID)'NMID');
  if (MiniportPtr == NULL)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Can't get driver object extension.\n"));
      return NDIS_STATUS_FAILURE;
    }
  Miniport = *MiniportPtr;

  /*
   * Get name of the Linkage registry key for our adapter. It's located under
   * the driver key for our driver and so we have basicly two ways to do it.
   * Either we can use IoOpenDriverRegistryKey or compose it using information
   * gathered by IoGetDeviceProperty. I chose the second because
   * IoOpenDriverRegistryKey wasn't implemented at the time of writing.
   */

  Status = IoGetDeviceProperty(PhysicalDeviceObject, DevicePropertyDriverKeyName,
                               0, NULL, &DriverKeyLength);
  if (Status != STATUS_BUFFER_TOO_SMALL && Status != STATUS_BUFFER_OVERFLOW && Status != STATUS_SUCCESS)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Can't get miniport driver key length.\n"));
      return Status;
    }

  LinkageKeyBuffer = ExAllocatePool(PagedPool, DriverKeyLength +
                                    sizeof(ClassKeyName) + sizeof(LinkageKeyName));
  if (LinkageKeyBuffer == NULL)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Can't allocate memory for driver key name.\n"));
      return STATUS_INSUFFICIENT_RESOURCES;
    }

  Status = IoGetDeviceProperty(PhysicalDeviceObject, DevicePropertyDriverKeyName,
                               DriverKeyLength, LinkageKeyBuffer +
                               (sizeof(ClassKeyName) / sizeof(WCHAR)),
                               &DriverKeyLength);
  if (!NT_SUCCESS(Status))
    {
      NDIS_DbgPrint(MIN_TRACE, ("Can't get miniport driver key.\n"));
      ExFreePool(LinkageKeyBuffer);
      return Status;
    }

  /* Compose the linkage key name. */
  RtlCopyMemory(LinkageKeyBuffer, ClassKeyName, sizeof(ClassKeyName));
  RtlCopyMemory(LinkageKeyBuffer + ((sizeof(ClassKeyName) + DriverKeyLength) /
                sizeof(WCHAR)) - 1, LinkageKeyName, sizeof(LinkageKeyName));

  NDIS_DbgPrint(DEBUG_MINIPORT, ("LinkageKey: %S.\n", LinkageKeyBuffer));

  /*
   * Now open the linkage key and read the "Export" and "RootDevice" values
   * which contains device name and root service respectively.
   */

  RtlZeroMemory(QueryTable, sizeof(QueryTable));
  RtlInitUnicodeString(&ExportName, NULL);
  QueryTable[0].Flags = RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_DIRECT;
  QueryTable[0].Name = L"Export";
  QueryTable[0].EntryContext = &ExportName;

  Status = RtlQueryRegistryValues(RTL_REGISTRY_CONTROL, LinkageKeyBuffer,
                                  QueryTable, NULL, NULL);
  ExFreePool(LinkageKeyBuffer);
  if (!NT_SUCCESS(Status))
    {
      NDIS_DbgPrint(MIN_TRACE, ("Can't get miniport device name. (%x)\n", Status));
      return Status;
    }

  /*
   * Create the device object.
   */

  NDIS_DbgPrint(MAX_TRACE, ("creating device %wZ\n", &ExportName));

  Status = IoCreateDevice(Miniport->DriverObject, sizeof(LOGICAL_ADAPTER),
    &ExportName, FILE_DEVICE_PHYSICAL_NETCARD,
    0, FALSE, &DeviceObject);
  if (!NT_SUCCESS(Status))
    {
      NDIS_DbgPrint(MIN_TRACE, ("Could not create device object.\n"));
      RtlFreeUnicodeString(&ExportName);
      return Status;
    }

  /*
   * Initialize the adapter structure.
   */

  Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  KeInitializeSpinLock(&Adapter->NdisMiniportBlock.Lock);
  KeInitializeSpinLock(&Adapter->SerialLock);
  Adapter->SerialOwnerCpu = MAXULONG;
  InitializeListHead(&Adapter->ProtocolListHead);

  /* One MiniportWorker run at a time (MiniKickWorker) */
  KeInitializeEvent(&Adapter->WorkerIdleEvent, NotificationEvent, TRUE);
  Adapter->WorkerItem = IoAllocateWorkItem(DeviceObject);
  if (!Adapter->WorkerItem)
  {
      IoDeleteDevice(DeviceObject);
      RtlFreeUnicodeString(&ExportName);
      return STATUS_INSUFFICIENT_RESOURCES;
  }

  Status = IoRegisterDeviceInterface(PhysicalDeviceObject,
                                     &GUID_DEVINTERFACE_NET,
                                     NULL,
                                     &Adapter->NdisMiniportBlock.SymbolicLinkName);

  if (!NT_SUCCESS(Status))
  {
      NDIS_DbgPrint(MIN_TRACE, ("Could not create device interface.\n"));
      IoFreeWorkItem(Adapter->WorkerItem);
      IoDeleteDevice(DeviceObject);
      RtlFreeUnicodeString(&ExportName);
      return Status;
  }

  Adapter->NdisMiniportBlock.DriverHandle = Miniport;
  Adapter->NdisMiniportBlock.MiniportName = ExportName;
  Adapter->NdisMiniportBlock.DeviceObject = DeviceObject;
  Adapter->NdisMiniportBlock.PhysicalDeviceObject = PhysicalDeviceObject;
  Adapter->NdisMiniportBlock.NextDeviceObject =
    IoAttachDeviceToDeviceStack(Adapter->NdisMiniportBlock.DeviceObject,
                                PhysicalDeviceObject);

  Adapter->NdisMiniportBlock.OldPnPDeviceState = 0;
  Adapter->NdisMiniportBlock.PnPDeviceState = NdisPnPDeviceAdded;

  KeInitializeTimer(&Adapter->NdisMiniportBlock.WakeUpDpcTimer.Timer);
  KeInitializeDpc(&Adapter->NdisMiniportBlock.WakeUpDpcTimer.Dpc, MiniportHangDpc, Adapter);

  DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

  return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NdisGenericIrpHandler(
    IN PDEVICE_OBJECT DeviceObject,
    IN PIRP Irp)
{
    PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);

    /* Use the characteristics to classify the device */
    if (DeviceObject->DeviceType == FILE_DEVICE_PHYSICAL_NETCARD)
    {
        if ((IrpSp->MajorFunction == IRP_MJ_CREATE) ||
            (IrpSp->MajorFunction == IRP_MJ_CLOSE) ||
            (IrpSp->MajorFunction == IRP_MJ_CLEANUP))
        {
            return NdisICreateClose(DeviceObject, Irp);
        }
        else if (IrpSp->MajorFunction == IRP_MJ_PNP)
        {
            return NdisIDispatchPnp(DeviceObject, Irp);
        }
        else if (IrpSp->MajorFunction == IRP_MJ_SHUTDOWN)
        {
            return NdisIShutdown(DeviceObject, Irp);
        }
        else if (IrpSp->MajorFunction == IRP_MJ_DEVICE_CONTROL)
        {
            return NdisIDeviceIoControl(DeviceObject, Irp);
        }
        else if (IrpSp->MajorFunction == IRP_MJ_POWER)
        {
            return NdisIPower(DeviceObject, Irp);
        }
        NDIS_DbgPrint(MIN_TRACE, ("Unexpected IRP MajorFunction 0x%x\n", IrpSp->MajorFunction));
        ASSERT(FALSE);
    }
    else if (DeviceObject->DeviceType == FILE_DEVICE_NETWORK)
    {
        PNDIS_M_DEVICE_BLOCK DeviceBlock = DeviceObject->DeviceExtension;

        ASSERT(DeviceBlock->DeviceObject == DeviceObject);

        if (DeviceBlock->MajorFunction[IrpSp->MajorFunction] != NULL)
        {
            return DeviceBlock->MajorFunction[IrpSp->MajorFunction](DeviceObject, Irp);
        }
    }
    else
    {
        ASSERT(FALSE);
    }

    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;

    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_INVALID_DEVICE_REQUEST;
}

/*
 * @implemented
 */
NDIS_STATUS
EXPORT
NdisMRegisterMiniport(
    IN  NDIS_HANDLE                     NdisWrapperHandle,
    IN  PNDIS_MINIPORT_CHARACTERISTICS  MiniportCharacteristics,
    IN  UINT                            CharacteristicsLength)
/*
 * FUNCTION: Registers a miniport's MiniportXxx entry points with the NDIS library
 * ARGUMENTS:
 *     NdisWrapperHandle       = Pointer to handle returned by NdisMInitializeWrapper
 *     MiniportCharacteristics = Pointer to a buffer with miniport characteristics
 *     CharacteristicsLength   = Number of bytes in characteristics buffer
 * RETURNS:
 *     Status of operation
 */
{
  UINT MinSize;
  PNDIS_M_DRIVER_BLOCK Miniport = GET_MINIPORT_DRIVER(NdisWrapperHandle);
  PNDIS_M_DRIVER_BLOCK *MiniportPtr;
  NTSTATUS Status;
  ULONG i;

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  switch (MiniportCharacteristics->MajorNdisVersion)
    {
      case 0x03:
        MinSize = sizeof(NDIS30_MINIPORT_CHARACTERISTICS);
        break;

      case 0x04:
        MinSize = sizeof(NDIS40_MINIPORT_CHARACTERISTICS);
        break;

      case 0x05:
        switch (MiniportCharacteristics->MinorNdisVersion)
        {
            case 0x00:
                MinSize = sizeof(NDIS50_MINIPORT_CHARACTERISTICS);
                break;

            case 0x01:
                MinSize = sizeof(NDIS51_MINIPORT_CHARACTERISTICS);
                break;

            default:
                NDIS_DbgPrint(MIN_TRACE, ("Bad 5.x minor characteristics version.\n"));
                return NDIS_STATUS_BAD_VERSION;
        }
        break;

      default:
        NDIS_DbgPrint(MIN_TRACE, ("Bad miniport characteristics version.\n"));
        return NDIS_STATUS_BAD_VERSION;
    }

   NDIS_DbgPrint(MID_TRACE, ("Initializing an NDIS %u.%u miniport\n",
                              MiniportCharacteristics->MajorNdisVersion,
                              MiniportCharacteristics->MinorNdisVersion));

  if (CharacteristicsLength < MinSize)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Bad miniport characteristics length.\n"));
        return NDIS_STATUS_BAD_CHARACTERISTICS;
    }

  /* Check if mandatory MiniportXxx functions are specified */
  if ((!MiniportCharacteristics->HaltHandler) ||
       (!MiniportCharacteristics->InitializeHandler)||
       (!MiniportCharacteristics->ResetHandler))
    {
      NDIS_DbgPrint(MIN_TRACE, ("Bad miniport characteristics.\n"));
      return NDIS_STATUS_BAD_CHARACTERISTICS;
    }

  if (MiniportCharacteristics->MajorNdisVersion < 0x05)
  {
      if ((!MiniportCharacteristics->QueryInformationHandler) ||
          (!MiniportCharacteristics->SetInformationHandler))
      {
           NDIS_DbgPrint(MIN_TRACE, ("Bad miniport characteristics. (Set/Query)\n"));
           return NDIS_STATUS_BAD_CHARACTERISTICS;
      }
  }
  else
  {
      if (((!MiniportCharacteristics->QueryInformationHandler) ||
           (!MiniportCharacteristics->SetInformationHandler)) &&
           (!MiniportCharacteristics->CoRequestHandler))
      {
           NDIS_DbgPrint(MIN_TRACE, ("Bad miniport characteristics. (Set/Query)\n"));
           return NDIS_STATUS_BAD_CHARACTERISTICS;
      }
  }

  if (MiniportCharacteristics->MajorNdisVersion == 0x03)
    {
      if (!MiniportCharacteristics->SendHandler)
        {
          NDIS_DbgPrint(MIN_TRACE, ("Bad miniport characteristics. (NDIS 3.0)\n"));
          return NDIS_STATUS_BAD_CHARACTERISTICS;
        }
    }
  else if (MiniportCharacteristics->MajorNdisVersion == 0x04)
    {
      /* NDIS 4.0 */
      if ((!MiniportCharacteristics->SendHandler) &&
          (!MiniportCharacteristics->SendPacketsHandler))
        {
          NDIS_DbgPrint(MIN_TRACE, ("Bad miniport characteristics. (NDIS 4.0)\n"));
          return NDIS_STATUS_BAD_CHARACTERISTICS;
        }
    }
  else if (MiniportCharacteristics->MajorNdisVersion == 0x05)
    {
      /* TODO: Add more checks here */

      if ((!MiniportCharacteristics->SendHandler) &&
          (!MiniportCharacteristics->SendPacketsHandler) &&
          (!MiniportCharacteristics->CoSendPacketsHandler))
        {
          NDIS_DbgPrint(MIN_TRACE, ("Bad miniport characteristics. (NDIS 5.0)\n"));
          return NDIS_STATUS_BAD_CHARACTERISTICS;
        }
    }

  RtlCopyMemory(&Miniport->MiniportCharacteristics, MiniportCharacteristics, MinSize);

  /*
   * NOTE: This is VERY unoptimal! Should we store the NDIS_M_DRIVER_BLOCK
   * structure in the driver extension or what?
   */

  Status = IoAllocateDriverObjectExtension(Miniport->DriverObject, (PVOID)'NMID',
                                           sizeof(PNDIS_M_DRIVER_BLOCK), (PVOID*)&MiniportPtr);
  if (!NT_SUCCESS(Status))
    {
      NDIS_DbgPrint(MIN_TRACE, ("Can't allocate driver object extension.\n"));
      return NDIS_STATUS_RESOURCES;
    }

  *MiniportPtr = Miniport;

  /* We have to register for all of these so handler registered in NdisMRegisterDevice work */
  for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
  {
       Miniport->DriverObject->MajorFunction[i] = NdisGenericIrpHandler;
  }

  Miniport->DriverObject->DriverExtension->AddDevice = NdisIAddDevice;

  return NDIS_STATUS_SUCCESS;
}

/*
 * @implemented
 */
#undef NdisMResetComplete
VOID
EXPORT
NdisMResetComplete(
    IN NDIS_HANDLE MiniportAdapterHandle,
    IN NDIS_STATUS Status,
    IN BOOLEAN     AddressingReset)
{
  MiniResetComplete(MiniportAdapterHandle, Status, AddressingReset);
}

/*
 * @implemented
 */
#undef NdisMSendComplete
VOID
EXPORT
NdisMSendComplete(
    IN  NDIS_HANDLE     MiniportAdapterHandle,
    IN  PNDIS_PACKET    Packet,
    IN  NDIS_STATUS     Status)
/*
 * FUNCTION: Forwards a message to the initiating protocol saying
 *           that a packet was handled
 * ARGUMENTS:
 *     NdisAdapterHandle = Handle input to MiniportInitialize
 *     Packet            = Pointer to NDIS packet that was sent
 *     Status            = Status of send operation
 */
{
  MiniSendComplete(MiniportAdapterHandle, Packet, Status);
}

/*
 * @implemented
 */
#undef NdisMSendResourcesAvailable
VOID
EXPORT
NdisMSendResourcesAvailable(
    IN  NDIS_HANDLE MiniportAdapterHandle)
{
  MiniSendResourcesAvailable(MiniportAdapterHandle);
}

/*
 * @implemented
 */
#undef NdisMTransferDataComplete
VOID
EXPORT
NdisMTransferDataComplete(
    IN  NDIS_HANDLE     MiniportAdapterHandle,
    IN  PNDIS_PACKET    Packet,
    IN  NDIS_STATUS     Status,
    IN  UINT            BytesTransferred)
{
  MiniTransferDataComplete(MiniportAdapterHandle, Packet, Status, BytesTransferred);
}

/*
 * @implemented
 */
#undef NdisMSetAttributes
VOID
EXPORT
NdisMSetAttributes(
    IN  NDIS_HANDLE         MiniportAdapterHandle,
    IN  NDIS_HANDLE         MiniportAdapterContext,
    IN  BOOLEAN             BusMaster,
    IN  NDIS_INTERFACE_TYPE AdapterType)
/*
 * FUNCTION: Informs the NDIS library of significant features of the caller's NIC
 * ARGUMENTS:
 *     MiniportAdapterHandle  = Handle input to MiniportInitialize
 *     MiniportAdapterContext = Pointer to context information
 *     BusMaster              = Specifies TRUE if the caller's NIC is a busmaster DMA device
 *     AdapterType            = Specifies the I/O bus interface of the caller's NIC
 */
{
  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));
  NdisMSetAttributesEx(MiniportAdapterHandle, MiniportAdapterContext, 0,
                       BusMaster ? NDIS_ATTRIBUTE_BUS_MASTER : 0,
                       AdapterType);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisMSetAttributesEx(
    IN  NDIS_HANDLE         MiniportAdapterHandle,
    IN  NDIS_HANDLE         MiniportAdapterContext,
    IN  UINT                CheckForHangTimeInSeconds   OPTIONAL,
    IN  ULONG               AttributeFlags,
    IN  NDIS_INTERFACE_TYPE	AdapterType)
/*
 * FUNCTION: Informs the NDIS library of significant features of the caller's NIC
 * ARGUMENTS:
 *     MiniportAdapterHandle     = Handle input to MiniportInitialize
 *     MiniportAdapterContext    = Pointer to context information
 *     CheckForHangTimeInSeconds = Specifies interval in seconds at which
 *                                 MiniportCheckForHang should be called
 *     AttributeFlags            = Bitmask that indicates specific attributes
 *     AdapterType               = Specifies the I/O bus interface of the caller's NIC
 */
{
  PLOGICAL_ADAPTER Adapter = GET_LOGICAL_ADAPTER(MiniportAdapterHandle);

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  Adapter->NdisMiniportBlock.MiniportAdapterContext = MiniportAdapterContext;
  Adapter->NdisMiniportBlock.Flags = AttributeFlags;
  Adapter->NdisMiniportBlock.AdapterType = AdapterType;
  if (CheckForHangTimeInSeconds > 0)
      Adapter->NdisMiniportBlock.CheckForHangSeconds = CheckForHangTimeInSeconds;
  if (AttributeFlags & NDIS_ATTRIBUTE_INTERMEDIATE_DRIVER)
    NDIS_DbgPrint(MIN_TRACE, ("Intermediate drivers not supported yet.\n"));

  NDIS_DbgPrint(MID_TRACE, ("Miniport attribute flags: 0x%x\n", AttributeFlags));

  if (Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.AdapterShutdownHandler)
  {
      NDIS_DbgPrint(MAX_TRACE, ("Miniport set AdapterShutdownHandler in MiniportCharacteristics\n"));
      NdisMRegisterAdapterShutdownHandler(Adapter,
                      Adapter->NdisMiniportBlock.MiniportAdapterContext,
                      Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.AdapterShutdownHandler);
  }
}

/*
 * @implemented
 */
VOID
EXPORT
NdisMSleep(
    IN  ULONG   MicrosecondsToSleep)
/*
 * FUNCTION: delay the thread's execution for MicrosecondsToSleep
 * ARGUMENTS:
 *     MicrosecondsToSleep: duh...
 * NOTES:
 *     - Because this is a blocking call, current IRQL must be < DISPATCH_LEVEL
 */
{
  KTIMER Timer;
  LARGE_INTEGER DueTime;

  PAGED_CODE();

  /* Cast before negating.  MicrosecondsToSleep is unsigned; the old
   * expression wrapped to a positive absolute time in 1601, so waits such as
   * Native Wi-Fi channel dwell expired immediately instead of being relative
   * to the current time. */
  DueTime.QuadPart = -((LONGLONG)MicrosecondsToSleep * 10);

  KeInitializeTimer(&Timer);
  KeSetTimer(&Timer, DueTime, 0);
  KeWaitForSingleObject(&Timer, Executive, KernelMode, FALSE, 0);
}

/*
 * @implemented
 */
BOOLEAN
EXPORT
NdisMSynchronizeWithInterrupt(
    IN  PNDIS_MINIPORT_INTERRUPT    Interrupt,
    IN  PVOID                       SynchronizeFunction,
    IN  PVOID                       SynchronizeContext)
{
  return(KeSynchronizeExecution(Interrupt->InterruptObject,
				(PKSYNCHRONIZE_ROUTINE)SynchronizeFunction,
				SynchronizeContext));
}

/*
 * @unimplemented
 */
NDIS_STATUS
EXPORT
NdisMWriteLogData(
    IN  NDIS_HANDLE LogHandle,
    IN  PVOID       LogBuffer,
    IN  UINT        LogBufferSize)
{
    PUCHAR Buffer = LogBuffer;
    UINT i, j, idx;

    UNIMPLEMENTED;
    for (i = 0; i < LogBufferSize; i += 16)
    {
        DbgPrint("%08x |", i);
        for (j = 0; j < 16; j++)
        {
            idx = i + j;
            if (idx < LogBufferSize)
                DbgPrint(" %02x", Buffer[idx]);
            else
                DbgPrint("   ");
        }
        DbgPrint(" | ");
        for (j = 0; j < 16; j++)
        {
            idx = i + j;
            if (idx == LogBufferSize)
                break;
            if (Buffer[idx] >= ' ') /* FIXME: not portable! replace by if (isprint(Buffer[idx])) ? */
                DbgPrint("%c", Buffer[idx]);
            else
                DbgPrint(".");
        }
        DbgPrint("\n");
    }

    return NDIS_STATUS_FAILURE;
}

/*
 * @implemented
 */
VOID
EXPORT
NdisTerminateWrapper(
    IN  NDIS_HANDLE NdisWrapperHandle,
    IN  PVOID       SystemSpecific)
/*
 * FUNCTION: Releases resources allocated by a call to NdisInitializeWrapper
 * ARGUMENTS:
 *     NdisWrapperHandle = Handle returned by NdisInitializeWrapper (NDIS_M_DRIVER_BLOCK)
 *     SystemSpecific    = Always NULL
 */
{
  PNDIS_M_DRIVER_BLOCK Miniport = GET_MINIPORT_DRIVER(NdisWrapperHandle);

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  ExFreePool(Miniport->RegistryPath->Buffer);
  ExFreePool(Miniport->RegistryPath);
  ExInterlockedRemoveEntryList(&Miniport->ListEntry, &MiniportListLock);
  ExFreePool(Miniport);
}


/*
 * @implemented
 */
NDIS_STATUS
EXPORT
NdisMQueryAdapterInstanceName(
    OUT PNDIS_STRING    AdapterInstanceName,
    IN  NDIS_HANDLE     MiniportAdapterHandle)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)MiniportAdapterHandle;
    UNICODE_STRING AdapterName;

    NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

    AdapterName.Length = 0;
    AdapterName.MaximumLength = Adapter->NdisMiniportBlock.MiniportName.MaximumLength;
    AdapterName.Buffer = ExAllocatePool(PagedPool, AdapterName.MaximumLength);
    if (!AdapterName.Buffer) {
        NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
        return NDIS_STATUS_RESOURCES;
    }

    RtlCopyUnicodeString(&AdapterName, &Adapter->NdisMiniportBlock.MiniportName);

    *AdapterInstanceName = AdapterName;

    return NDIS_STATUS_SUCCESS;
}

/*
 * @implemented
 */
VOID
EXPORT
NdisDeregisterAdapterShutdownHandler(
    IN  NDIS_HANDLE NdisAdapterHandle)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 4.0
 */
{
    NdisMDeregisterAdapterShutdownHandler(NdisAdapterHandle);
}


/*
 * @implemented
 */
VOID
EXPORT
NdisRegisterAdapterShutdownHandler(
    IN  NDIS_HANDLE                 NdisAdapterHandle,
    IN  PVOID                       ShutdownContext,
    IN  ADAPTER_SHUTDOWN_HANDLER    ShutdownHandler)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 4.0
 */
{
    NdisMRegisterAdapterShutdownHandler(NdisAdapterHandle,
                                        ShutdownContext,
                                        ShutdownHandler);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisMGetDeviceProperty(
    IN      NDIS_HANDLE         MiniportAdapterHandle,
    IN OUT  PDEVICE_OBJECT      *PhysicalDeviceObject           OPTIONAL,
    IN OUT  PDEVICE_OBJECT      *FunctionalDeviceObject         OPTIONAL,
    IN OUT  PDEVICE_OBJECT      *NextDeviceObject               OPTIONAL,
    IN OUT  PCM_RESOURCE_LIST   *AllocatedResources             OPTIONAL,
    IN OUT  PCM_RESOURCE_LIST   *AllocatedResourcesTranslated   OPTIONAL)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PLOGICAL_ADAPTER Adapter = MiniportAdapterHandle;

    NDIS_DbgPrint(MAX_TRACE, ("Called\n"));

    if (PhysicalDeviceObject != NULL)
        *PhysicalDeviceObject = Adapter->NdisMiniportBlock.PhysicalDeviceObject;

    if (FunctionalDeviceObject != NULL)
        *FunctionalDeviceObject = Adapter->NdisMiniportBlock.DeviceObject;

    if (NextDeviceObject != NULL)
        *NextDeviceObject = Adapter->NdisMiniportBlock.NextDeviceObject;

    if (AllocatedResources != NULL)
        *AllocatedResources = Adapter->NdisMiniportBlock.AllocatedResources;

    if (AllocatedResourcesTranslated != NULL)
        *AllocatedResourcesTranslated = Adapter->NdisMiniportBlock.AllocatedResourcesTranslated;
}

/*
 * @implemented
 */
VOID
EXPORT
NdisMRegisterUnloadHandler(
    IN  NDIS_HANDLE     NdisWrapperHandle,
    IN  PDRIVER_UNLOAD  UnloadHandler)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PNDIS_M_DRIVER_BLOCK DriverBlock = NdisWrapperHandle;

    NDIS_DbgPrint(MAX_TRACE, ("Miniport registered unload handler\n"));

    DriverBlock->DriverObject->DriverUnload = UnloadHandler;
}

/*
 * @implemented
 */
NDIS_STATUS
EXPORT
NdisMRegisterDevice(
    IN  NDIS_HANDLE         NdisWrapperHandle,
    IN  PNDIS_STRING        DeviceName,
    IN  PNDIS_STRING        SymbolicName,
    IN  PDRIVER_DISPATCH    MajorFunctions[],
    OUT PDEVICE_OBJECT      *pDeviceObject,
    OUT NDIS_HANDLE         *NdisDeviceHandle)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PNDIS_M_DRIVER_BLOCK DriverBlock = NdisWrapperHandle;
    PNDIS_M_DEVICE_BLOCK DeviceBlock;
    PDEVICE_OBJECT DeviceObject;
    NDIS_STATUS Status;
    UINT i;

    NDIS_DbgPrint(MAX_TRACE, ("Called\n"));

    Status = IoCreateDevice(DriverBlock->DriverObject,
                            sizeof(NDIS_M_DEVICE_BLOCK),
                            DeviceName,
                            FILE_DEVICE_NETWORK,
                            0,
                            FALSE,
                            &DeviceObject);

    if (!NT_SUCCESS(Status))
    {
        NDIS_DbgPrint(MIN_TRACE, ("IoCreateDevice failed (%x)\n", Status));
        return Status;
    }

    Status = IoCreateSymbolicLink(SymbolicName, DeviceName);

    if (!NT_SUCCESS(Status))
    {
        NDIS_DbgPrint(MIN_TRACE, ("IoCreateSymbolicLink failed (%x)\n", Status));
        IoDeleteDevice(DeviceObject);
        return Status;
    }

    DeviceBlock = DeviceObject->DeviceExtension;

    if (!DeviceBlock)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
        IoDeleteDevice(DeviceObject);
        IoDeleteSymbolicLink(SymbolicName);
        return NDIS_STATUS_RESOURCES;
    }

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
         DeviceBlock->MajorFunction[i] = MajorFunctions[i];

    DeviceBlock->DeviceObject = DeviceObject;
    DeviceBlock->SymbolicName = SymbolicName;

    *pDeviceObject = DeviceObject;
    *NdisDeviceHandle = DeviceBlock;

    return NDIS_STATUS_SUCCESS;
}

/*
 * @implemented
 */
NDIS_STATUS
EXPORT
NdisMDeregisterDevice(
    IN  NDIS_HANDLE NdisDeviceHandle)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PNDIS_M_DEVICE_BLOCK DeviceBlock = NdisDeviceHandle;

    /* DeviceBlock is the extension of the device */
    IoDeleteSymbolicLink(DeviceBlock->SymbolicName);

    IoDeleteDevice(DeviceBlock->DeviceObject);

    return NDIS_STATUS_SUCCESS;
}

/*
 * @implemented
 */
NDIS_STATUS
EXPORT
NdisQueryAdapterInstanceName(
    OUT PNDIS_STRING    AdapterInstanceName,
    IN  NDIS_HANDLE     NdisBindingHandle)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PADAPTER_BINDING AdapterBinding = NdisBindingHandle;
    PLOGICAL_ADAPTER Adapter = AdapterBinding->Adapter;

    return NdisMQueryAdapterInstanceName(AdapterInstanceName,
                                         Adapter);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisCompletePnPEvent(
    IN  NDIS_STATUS     Status,
    IN  NDIS_HANDLE     NdisBindingHandle,
    IN  PNET_PNP_EVENT  NetPnPEvent)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
  PIRP Irp = (PIRP)NetPnPEvent->NdisReserved[0];
  PLIST_ENTRY CurrentEntry = (PLIST_ENTRY)NetPnPEvent->NdisReserved[1];
  PADAPTER_BINDING AdapterBinding = NdisBindingHandle;
  PLOGICAL_ADAPTER Adapter = AdapterBinding->Adapter;
  NDIS_STATUS NdisStatus;

  if (Status != NDIS_STATUS_SUCCESS)
  {
      if (NetPnPEvent->Buffer) ExFreePool(NetPnPEvent->Buffer);
      ExFreePool(NetPnPEvent);
      Irp->IoStatus.Status = Status;
      IoCompleteRequest(Irp, IO_NO_INCREMENT);
      return;
  }

  while (CurrentEntry != &Adapter->ProtocolListHead)
  {
     AdapterBinding = CONTAINING_RECORD(CurrentEntry, ADAPTER_BINDING, AdapterListEntry);

     NdisStatus = (*AdapterBinding->ProtocolBinding->Chars.PnPEventHandler)(
      AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
      NetPnPEvent);

     if (NdisStatus == NDIS_STATUS_PENDING)
     {
         NetPnPEvent->NdisReserved[1] = (ULONG_PTR)CurrentEntry->Flink;
         return;
     }
     else if (NdisStatus != NDIS_STATUS_SUCCESS)
     {
         if (NetPnPEvent->Buffer) ExFreePool(NetPnPEvent->Buffer);
         ExFreePool(NetPnPEvent);
         Irp->IoStatus.Status = NdisStatus;
         IoCompleteRequest(Irp, IO_NO_INCREMENT);
         return;
     }

     CurrentEntry = CurrentEntry->Flink;
  }

  if (NetPnPEvent->Buffer) ExFreePool(NetPnPEvent->Buffer);
  ExFreePool(NetPnPEvent);

  Irp->IoStatus.Status = NDIS_STATUS_SUCCESS;
  IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisCancelSendPackets(
    IN NDIS_HANDLE  NdisBindingHandle,
    IN PVOID  CancelId)
{
    PADAPTER_BINDING AdapterBinding = NdisBindingHandle;
    PLOGICAL_ADAPTER Adapter = AdapterBinding->Adapter;

    NDIS_DbgPrint(MAX_TRACE, ("Called for ID %x.\n", CancelId));

    if (Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.CancelSendPacketsHandler)
    {
        (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.CancelSendPacketsHandler)(
          Adapter->NdisMiniportBlock.MiniportAdapterContext,
          CancelId);
    }
}


/*
 * @implemented
 */
NDIS_HANDLE
EXPORT
NdisIMGetBindingContext(
    IN  NDIS_HANDLE NdisBindingHandle)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PADAPTER_BINDING AdapterBinding = NdisBindingHandle;
    PLOGICAL_ADAPTER Adapter = AdapterBinding->Adapter;

    NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

    return Adapter->NdisMiniportBlock.DeviceContext;
}


/*
 * @implemented
 */
NDIS_HANDLE
EXPORT
NdisIMGetDeviceContext(
    IN  NDIS_HANDLE MiniportAdapterHandle)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PLOGICAL_ADAPTER Adapter = MiniportAdapterHandle;

    NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

    return Adapter->NdisMiniportBlock.DeviceContext;
}

/* EOF */
