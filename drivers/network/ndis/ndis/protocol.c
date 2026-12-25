/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS library
 * FILE:        ndis/protocol.c
 * PURPOSE:     Routines used by NDIS protocol drivers
 * PROGRAMMERS: Casper S. Hornstrup (chorns@users.sourceforge.net)
 *              Vizzini (vizzini@plasmic.com)
 * REVISIONS:
 *   CSH 01/08-2000 Created
 *   09-13-2003 Vizzini Updates for SendPackets support
 */

#include "ndissys.h"
#include "ndis6_internal.h"   /* NDIS6_ADAPTER_EXT: GeneralAttrsValid */

#define SERVICES_KEY L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\"
#define LINKAGE_KEY  L"\\Linkage"
#define PARAMETERS_KEY L"\\Parameters\\"

LIST_ENTRY ProtocolListHead;
KSPIN_LOCK ProtocolListLock;

#define WORKER_TEST 0

typedef struct _DMA_CONTEXT {
    PLOGICAL_ADAPTER Adapter;
    PNDIS_PACKET Packet;
} DMA_CONTEXT, *PDMA_CONTEXT;

PNET_PNP_EVENT
ProSetupPnPEvent(
    NET_PNP_EVENT_CODE EventCode,
    PVOID              EventBuffer,
    ULONG              EventBufferLength)
{
    PNET_PNP_EVENT PnPEvent;

    PnPEvent = ExAllocatePool(PagedPool, sizeof(NET_PNP_EVENT));
    if (!PnPEvent) {
        NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
        return NULL;
    }

    RtlZeroMemory(PnPEvent, sizeof(NET_PNP_EVENT));

    PnPEvent->NetEvent = EventCode;

    if (EventBuffer != NULL)
    {
        PnPEvent->Buffer = ExAllocatePool(PagedPool, EventBufferLength);
        if (!PnPEvent->Buffer)
        {
            NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
            ExFreePool(PnPEvent);
            return NULL;
        }

        PnPEvent->BufferLength = EventBufferLength;

        RtlCopyMemory(PnPEvent->Buffer, EventBuffer, PnPEvent->BufferLength);
    }

    return PnPEvent;
}

NDIS_STATUS
ProSendAndFreePnPEvent(
   PLOGICAL_ADAPTER Adapter,
   PNET_PNP_EVENT   PnPEvent,
   PIRP             Irp)
{
  PLIST_ENTRY CurrentEntry;
  NDIS_STATUS Status;
  PADAPTER_BINDING AdapterBinding;

  CurrentEntry = Adapter->ProtocolListHead.Flink;

  while (CurrentEntry != &Adapter->ProtocolListHead)
  {
     AdapterBinding = CONTAINING_RECORD(CurrentEntry, ADAPTER_BINDING, AdapterListEntry);

     Status = (*AdapterBinding->ProtocolBinding->Chars.PnPEventHandler)(
      AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
      PnPEvent);

     if (Status == NDIS_STATUS_PENDING)
     {
         IoMarkIrpPending(Irp);
         /* Yes, I know this is stupid */
         PnPEvent->NdisReserved[0] = (ULONG_PTR)Irp;
         PnPEvent->NdisReserved[1] = (ULONG_PTR)CurrentEntry->Flink;
         return NDIS_STATUS_PENDING;
     }
     else if (Status != NDIS_STATUS_SUCCESS)
     {
         if (PnPEvent->Buffer) ExFreePool(PnPEvent->Buffer);
         ExFreePool(PnPEvent);
         return Status;
     }

     CurrentEntry = CurrentEntry->Flink;
  }

  if (PnPEvent->Buffer) ExFreePool(PnPEvent->Buffer);
  ExFreePool(PnPEvent);

  return NDIS_STATUS_SUCCESS;
}

NTSTATUS
NTAPI
NdisIPwrSetPower(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
  PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  PNET_PNP_EVENT PnPEvent;
  PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);

  ASSERT(Stack->Parameters.Power.Type == DevicePowerState);

  PnPEvent = ProSetupPnPEvent(NetEventSetPower, &Stack->Parameters.Power.State, sizeof(NDIS_DEVICE_POWER_STATE));
  if (!PnPEvent) {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
      return NDIS_STATUS_RESOURCES;
  }

  return ProSendAndFreePnPEvent(Adapter, PnPEvent, Irp);
}

NTSTATUS
NTAPI
NdisIPwrQueryPower(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
  PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  PNET_PNP_EVENT PnPEvent;
  PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);

  ASSERT(Stack->Parameters.Power.Type == DevicePowerState);

  PnPEvent = ProSetupPnPEvent(NetEventQueryPower, &Stack->Parameters.Power.State, sizeof(NDIS_DEVICE_POWER_STATE));
  if (!PnPEvent) {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
      return NDIS_STATUS_RESOURCES;
  }

  return ProSendAndFreePnPEvent(Adapter, PnPEvent, Irp);
}


NTSTATUS
NTAPI
NdisIPnPQueryStopDevice(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
  PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  PNET_PNP_EVENT PnPEvent;

  PnPEvent = ProSetupPnPEvent(NetEventQueryRemoveDevice, NULL, 0);
  if (!PnPEvent) {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
      return NDIS_STATUS_RESOURCES;
  }

  return ProSendAndFreePnPEvent(Adapter, PnPEvent, Irp);
}

NTSTATUS
NTAPI
NdisIPnPCancelStopDevice(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp)
{
  PLOGICAL_ADAPTER Adapter = (PLOGICAL_ADAPTER)DeviceObject->DeviceExtension;
  PNET_PNP_EVENT PnPEvent;

  PnPEvent = ProSetupPnPEvent(NetEventCancelRemoveDevice, NULL, 0);
  if (!PnPEvent) {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
      return NDIS_STATUS_RESOURCES;
  }

  return ProSendAndFreePnPEvent(Adapter, PnPEvent, Irp);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisCompleteBindAdapter(
    IN  NDIS_HANDLE BindAdapterContext,
    IN  NDIS_STATUS Status,
    IN  NDIS_STATUS OpenStatus)
/*
 * FUNCTION: Indicates a packet to bound protocols
 * ARGUMENTS:
 *     Adapter = Pointer to logical adapter
 *     Packet  = Pointer to packet to indicate
 * RETURNS:
 *     Status of operation
 * NOTES:
 *     - FIXME: partially-implemented
 */
{
  PROTOCOL_BINDING *Protocol = (PROTOCOL_BINDING *)BindAdapterContext;

  if (!NT_SUCCESS(Status)) {
      NDIS_DbgPrint(MIN_TRACE, ("Binding failed (%x)\n", Status));
      return;
  }

  /* Put protocol binding struct on global list */
  ExInterlockedInsertTailList(&ProtocolListHead, &Protocol->ListEntry, &ProtocolListLock);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisCompleteUnbindAdapter(
    IN  NDIS_HANDLE UnbindAdapterContext,
    IN  NDIS_STATUS Status)
{
  /* We probably need to do more here but for now we just do
   * the opposite of what NdisCompleteBindAdapter does
   */

  PROTOCOL_BINDING *Protocol = (PROTOCOL_BINDING *)UnbindAdapterContext;

  if (!NT_SUCCESS(Status)) {
      NDIS_DbgPrint(MIN_TRACE, ("Unbinding failed (%x)\n", Status));
      return;
  }

  ExInterlockedRemoveEntryList(&Protocol->ListEntry, &ProtocolListLock);
}

/* A closed binding whose sends the miniport still has is checked this often */
#define CLOSE_CHECK_SECONDS 4

static
BOOLEAN
ProDereferenceBinding(
    PADAPTER_BINDING Binding)
/*
 * FUNCTION: Drops a reference on a binding. Called with the adapter's lock
 *           held
 * RETURNS:
 *     TRUE if it was the last one: the binding is off the adapter's list,
 *     and the caller finishes its close
 */
{
    ASSERT(Binding->References > 0);
    if (--Binding->References != 0)
        return FALSE;

    /* The open's own reference goes with the close */
    ASSERT(Binding->Closing);
    ASSERT(Binding->PendingSends == 0);
    KeCancelTimer(&Binding->CloseTimer);
    RemoveEntryList(&Binding->AdapterListEntry);

    /* The protocol still has the handle of an abandoned binding */
    return !Binding->Abandoned;
}

static
VOID
NTAPI
ProCloseWorker(
    IN PVOID Context)
/*
 * FUNCTION: Completes an NdisCloseAdapter that returned NDIS_STATUS_PENDING
 */
{
    PADAPTER_BINDING Binding = Context;
    CLOSE_ADAPTER_COMPLETE_HANDLER Handler = Binding->ProtocolBinding->Chars.CloseAdapterCompleteHandler;
    NDIS_HANDLE ProtocolBindingContext = Binding->NdisOpenBlock.ProtocolBindingContext;

    /* ProCloseDpc may still run */
    KeFlushQueuedDpcs();
    ExFreePool(Binding);

    Handler(ProtocolBindingContext, NDIS_STATUS_SUCCESS);
}

static
VOID
ProFinishClose(
    PADAPTER_BINDING Binding)
/*
 * FUNCTION: Finishes the pending close of a binding that lost its last
 *           reference
 */
{
    if (Binding->ClosedEvent)
        KeSetEvent(Binding->ClosedEvent, IO_NO_INCREMENT, FALSE);
    else
        ExQueueWorkItem(&Binding->CloseWorkItem, CriticalWorkQueue);
}

static
BOOLEAN
ProReferenceSends(
    PADAPTER_BINDING Binding,
    LONG             Count)
/*
 * FUNCTION: References a binding for packets that its protocol sends
 * RETURNS:
 *     FALSE if the binding is closed: the packets must not be sent
 */
{
    PLOGICAL_ADAPTER Adapter = Binding->Adapter;
    BOOLEAN Open;
    KIRQL OldIrql;

    /* The adapter of an abandoned binding is gone */
    if (Binding->Closing)
        return FALSE;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    Open = !Binding->Closing;
    if (Open)
    {
        Binding->References += Count;
        Binding->PendingSends += Count;
    }
    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    return Open;
}

VOID
ProSendDone(
    PADAPTER_BINDING Binding)
/*
 * FUNCTION: Drops the reference of a packet that is sent, once the protocol
 *           knows. The caller must not use the binding any more.
 */
{
    PLOGICAL_ADAPTER Adapter = Binding->Adapter;
    BOOLEAN Closed;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    ASSERT(Binding->PendingSends > 0);
    Binding->PendingSends--;
    Closed = ProDereferenceBinding(Binding);
    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    if (Closed)
        ProFinishClose(Binding);
}

static
VOID
ProAbortQueuedSends(
    PLOGICAL_ADAPTER Adapter,
    PADAPTER_BINDING Binding)
/*
 * FUNCTION: Completes the packets of a closed binding that NDIS has not
 *           given to the miniport. A packet that the worker has just now is
 *           completed when it would go back to the queue.
 */
{
    PNDIS_PACKET Packet;

    while ((Packet = MiniDequeueSendOfBinding(Adapter, Binding)) != NULL)
    {
        /* The worker would give the miniport the next one */
        MiniEndSend(Adapter, Packet, NDIS_STATUS_CLOSING, FALSE);
    }

    /* Those of other bindings may wait still */
    MiniKickWorker(Adapter);
}

static
VOID
NTAPI
ProCloseDpc(
    PKDPC Dpc,
    PVOID DeferredContext,
    PVOID SystemArgument1,
    PVOID SystemArgument2)
/*
 * FUNCTION: Checks a closed binding that is still in use. The miniport has
 *           to complete the sends that it was given: if it does not, it is
 *           reset, like by the check for hang.
 * NOTES:
 *     The binding and its adapter are freed after KeFlushQueuedDpcs only
 */
{
    PADAPTER_BINDING Binding = DeferredContext;
    PLOGICAL_ADAPTER Adapter = Binding->Adapter;
    LONG PendingSends;

    KeAcquireSpinLockAtDpcLevel(&Adapter->NdisMiniportBlock.Lock);
    PendingSends = Binding->PendingSends;
    KeReleaseSpinLockFromDpcLevel(&Adapter->NdisMiniportBlock.Lock);
    if (PendingSends == 0)
        return;

    DbgPrint("NDIS: %wZ does not complete %ld sends of a closed binding%s\n",
             &Adapter->NdisMiniportBlock.MiniportName, PendingSends,
             Adapter->IsNdis6 ? "" : ", resetting it");
    if (!Adapter->IsNdis6)
        MiniReset(Adapter);
}

PADAPTER_BINDING
ProNextBinding(
    PLOGICAL_ADAPTER Adapter,
    PADAPTER_BINDING Current)
/*
 * FUNCTION: Walks the bindings of an adapter, to call a handler of each
 * ARGUMENTS:
 *     Adapter = Pointer to logical adapter
 *     Current = Binding returned by the previous call, NULL to start
 * RETURNS:
 *     The next binding, referenced, or NULL after the last one. The walk
 *     has to go on to the end: the next call drops the reference.
 * NOTES:
 *     No lock is held between the calls. The reference keeps the binding
 *     on the list even if it is closed meanwhile, by another processor or
 *     by the handler itself, and the protocol's context valid: the close
 *     completes when the walk moves on.
 */
{
    PADAPTER_BINDING Next = NULL;
    PLIST_ENTRY Entry;
    BOOLEAN Closed = FALSE;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);

    for (Entry = Current ? Current->AdapterListEntry.Flink : Adapter->ProtocolListHead.Flink;
         Entry != &Adapter->ProtocolListHead;
         Entry = Entry->Flink)
    {
        PADAPTER_BINDING Binding = CONTAINING_RECORD(Entry, ADAPTER_BINDING, AdapterListEntry);

        if (!Binding->Closing)
        {
            Next = Binding;
            Next->References++;
            break;
        }
    }

    if (Current)
        Closed = ProDereferenceBinding(Current);

    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    if (Closed)
        ProFinishClose(Current);

    return Next;
}

static
BOOLEAN
ProFinishClosing(
    PLOGICAL_ADAPTER Adapter,
    PADAPTER_BINDING Binding)
/*
 * FUNCTION: Drops the open's reference of a binding that is marked as
 *           closing
 * RETURNS:
 *     See ProDereferenceBinding
 */
{
    LARGE_INTEGER DueTime;
    BOOLEAN Closed;
    KIRQL OldIrql;

    ProAbortQueuedSends(Adapter, Binding);

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    if (Binding->References > 1)
    {
        DueTime.QuadPart = Int32x32To64(CLOSE_CHECK_SECONDS, -10000000);
        KeSetTimerEx(&Binding->CloseTimer, DueTime, CLOSE_CHECK_SECONDS * 1000, &Binding->CloseDpc);
    }
    Closed = ProDereferenceBinding(Binding);
    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    return Closed;
}

static
BOOLEAN
ProCloseBinding(
    PADAPTER_BINDING Binding,
    PKEVENT          ClosedEvent)
/*
 * FUNCTION: Closes a binding: no walk finds it any more
 * ARGUMENTS:
 *     Binding     = Binding to close
 *     ClosedEvent = Event to set once no handler of the binding runs and
 *                   its sends are complete, or NULL to call the protocol's
 *                   CloseAdapterComplete then
 * RETURNS:
 *     TRUE if that is the case already: the caller frees the binding now
 */
{
    PLOGICAL_ADAPTER Adapter = Binding->Adapter;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    ASSERT(!Binding->Closing);
    Binding->Closing = TRUE;
    Binding->ClosedEvent = ClosedEvent;
    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    return ProFinishClosing(Adapter, Binding);
}

VOID
ProAbandonBinding(
    PLOGICAL_ADAPTER Adapter,
    PLIST_ENTRY      Entry)
/*
 * FUNCTION: Takes a binding that its protocol does not close off an adapter
 *           that goes away
 * ARGUMENTS:
 *     Adapter = Pointer to logical adapter
 *     Entry   = AdapterListEntry of the binding. The protocol may have
 *               closed it: it is only used if it is still on the list
 * NOTES:
 *     The binding leaves the list once no handler of it runs and its sends
 *     are complete. It is freed if the protocol closes it after all.
 */
{
    PADAPTER_BINDING Abandoned = NULL;
    PLIST_ENTRY Current;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->NdisMiniportBlock.Lock, &OldIrql);
    for (Current = Adapter->ProtocolListHead.Flink;
         Current != &Adapter->ProtocolListHead;
         Current = Current->Flink)
    {
        PADAPTER_BINDING Binding = CONTAINING_RECORD(Current, ADAPTER_BINDING, AdapterListEntry);

        if (Current != Entry)
            continue;

        if (!Binding->Closing)
        {
            Binding->Closing = TRUE;
            Binding->Abandoned = TRUE;
            Abandoned = Binding;
        }
        break;
    }
    KeReleaseSpinLock(&Adapter->NdisMiniportBlock.Lock, OldIrql);

    if (Abandoned)
        ProFinishClosing(Adapter, Abandoned);
}

NDIS_STATUS
ProIndicatePacket(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET Packet)
/*
 * FUNCTION: Indicates a packet to bound protocols
 * ARGUMENTS:
 *     Adapter = Pointer to logical adapter
 *     Packet  = Pointer to packet to indicate
 * RETURNS:
 *     STATUS_SUCCESS in all cases
 * NOTES:
 *     - XXX ATM, this only handles loopback packets - is that its designed function?
 */
{
  UINT BufferedLength;
  UINT PacketLength;
  PUCHAR LookaheadBuffer;

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

#if DBG
  MiniDisplayPacket(Packet, "INDICATE");
#endif

  NdisQueryPacket(Packet, NULL, NULL, NULL, &PacketLength);

  LookaheadBuffer = ExAllocatePool(NonPagedPool, PacketLength);
  if (!LookaheadBuffer) {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
      return NDIS_STATUS_RESOURCES;
  }

  BufferedLength = CopyPacketToBuffer(LookaheadBuffer, Packet, 0, PacketLength);

  if (BufferedLength > Adapter->MediumHeaderSize)
    {
      /* XXX Change this to call SendPackets so we don't have to duplicate this wacky logic */
      MiniIndicateData(Adapter, Packet, NULL, LookaheadBuffer, Adapter->MediumHeaderSize,
          &LookaheadBuffer[Adapter->MediumHeaderSize], BufferedLength - Adapter->MediumHeaderSize,
          PacketLength - Adapter->MediumHeaderSize);
    }
  else
    {
      MiniIndicateData(Adapter, Packet, NULL, LookaheadBuffer, Adapter->MediumHeaderSize, NULL, 0, 0);
    }

  ExFreePool(LookaheadBuffer);

  return NDIS_STATUS_SUCCESS;
}

NDIS_STATUS NTAPI
ProRequest(
    IN  NDIS_HANDLE     MacBindingHandle,
    IN  PNDIS_REQUEST   NdisRequest)
/*
 * FUNCTION: Forwards a request to an NDIS miniport
 * ARGUMENTS:
 *     MacBindingHandle = Adapter binding handle
 *     NdisRequest      = Pointer to request to perform
 * RETURNS:
 *     Status of operation
 */
{
  PADAPTER_BINDING AdapterBinding;
  PLOGICAL_ADAPTER Adapter;
  PNDIS_REQUEST_MAC_BLOCK MacBlock = (PNDIS_REQUEST_MAC_BLOCK)NdisRequest->MacReserved;

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  ASSERT(MacBindingHandle);
  AdapterBinding = GET_ADAPTER_BINDING(MacBindingHandle);

  ASSERT(AdapterBinding->Adapter);
  Adapter = AdapterBinding->Adapter;

  MacBlock->Binding = &AdapterBinding->NdisOpenBlock;

  /* Waits behind the request in progress, if any */
  return MiniDoRequest(Adapter, NdisRequest);
}


NDIS_STATUS NTAPI
ProReset(
    IN  NDIS_HANDLE MacBindingHandle)
{
    PADAPTER_BINDING AdapterBinding = MacBindingHandle;

    /* FIXME: Wait for all packets to be sent */

    return MiniReset(AdapterBinding->Adapter);
}

VOID NTAPI
ScatterGatherSendPacket(
   IN PDEVICE_OBJECT DeviceObject,
   IN PIRP Irp,
   IN PSCATTER_GATHER_LIST ScatterGather,
   IN PVOID Context)
{
   PDMA_CONTEXT DmaContext = Context;
   PLOGICAL_ADAPTER Adapter = DmaContext->Adapter;
   PNDIS_PACKET Packet = DmaContext->Packet;
   NDIS_STATUS Status;

   NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

   NDIS_PER_PACKET_INFO_FROM_PACKET(Packet,
                                    ScatterGatherListPacketInfo) = ScatterGather;

   Status = proSendPacketToMiniport(Adapter, Packet);

   if (Status != NDIS_STATUS_PENDING) {
       NDIS_DbgPrint(MAX_TRACE, ("Completing packet.\n"));
       MiniSendComplete(Adapter,
                        Packet,
                        Status);
   }

   ExFreePool(DmaContext);
}

NDIS_STATUS
proSendPacketToMiniport(PLOGICAL_ADAPTER Adapter, PNDIS_PACKET Packet)
{
#if WORKER_TEST
   NDIS_STATUS NdisStatus = MiniQueueWorkItem(Adapter, NdisWorkItemSend, Packet, FALSE);
   return (NdisStatus == NDIS_STATUS_SUCCESS) ? NDIS_STATUS_PENDING : NdisStatus;
#else
   KIRQL RaiseOldIrql;
   NDIS_STATUS NdisStatus;
   BOOLEAN Queued;

   NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

   /* dev-nt6-1: NDIS 6 adapters get the real Phase 3 TX thunk in
    * 60thunk_tx.c. Ndis6TxSendPacket wraps the legacy NDIS_PACKET in
    * an NBL and calls the miniport's SendNetBufferListsHandler. */
   if (Adapter->IsNdis6)
   {
       extern NDIS_STATUS Ndis6TxSendPacket(PLOGICAL_ADAPTER, PNDIS_PACKET);
       return Ndis6TxSendPacket(Adapter, Packet);
   }

   /* Behind the sends that wait already. If it cannot be queued, the send
    * fails (the caller completes it) */
   if (MiniQueueSendIfBusy(Adapter, Packet, &NdisStatus)) {
      NDIS_DbgPrint(MID_TRACE, ("Busy: NdisWorkItemSend.\n"));
      return NdisStatus;
   }

#if DBG
   MiniDisplayPacket(Packet, "SEND");
#endif

   if (MiniIsSerialized(Adapter))
   {
        /* Serialized miniports are called at DISPATCH_LEVEL, one call at a time */
        KeRaiseIrql(DISPATCH_LEVEL, &RaiseOldIrql);
        NdisStatus = MiniSendSerialized(Adapter, Packet, FALSE, &Queued);
        KeLowerIrql(RaiseOldIrql);
   }
   else if(Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendPacketsHandler)
   {
        NDIS_DbgPrint(MAX_TRACE, ("Calling miniport's SendPackets handler\n"));
        (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendPacketsHandler)(
         Adapter->NdisMiniportBlock.MiniportAdapterContext, &Packet, 1);
        NdisStatus = NDIS_STATUS_PENDING;
   }
   else
   {
        NDIS_DbgPrint(MAX_TRACE, ("Calling miniport's Send handler\n"));
        NdisStatus = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendHandler)(
                      Adapter->NdisMiniportBlock.MiniportAdapterContext, Packet, Packet->Private.Flags);
        NDIS_DbgPrint(MAX_TRACE, ("back from miniport's send handler\n"));
   }

   if (NdisStatus != NDIS_STATUS_PENDING) {
       MiniKickWorker(Adapter);
   }

   return NdisStatus;
#endif
}

static
NDIS_STATUS
ProSendPacket(
    IN  NDIS_HANDLE     MacBindingHandle,
    IN  PNDIS_PACKET    Packet)
/*
 * FUNCTION: Forwards a request to send a packet to an NDIS miniport
 * ARGUMENTS:
 *     MacBindingHandle = Adapter binding handle
 *     Packet           = Pointer to NDIS packet descriptor, for which the
 *                        binding is referenced (ProReferenceSends)
 * RETURNS:
 *     NDIS_STATUS_SUCCESS if the packet was successfully sent
 *     NDIS_STATUS_PENDING if the miniport was busy or a serialized miniport returned NDIS_STATUS_RESOURCES
 */
{
  PADAPTER_BINDING AdapterBinding;
  PLOGICAL_ADAPTER Adapter;
  PNDIS_BUFFER NdisBuffer;
  PDMA_CONTEXT Context;
  NDIS_STATUS NdisStatus;
  UINT PacketLength;
  KIRQL OldIrql;

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  ASSERT(MacBindingHandle);
  AdapterBinding = GET_ADAPTER_BINDING(MacBindingHandle);

  ASSERT(AdapterBinding);
  Adapter = AdapterBinding->Adapter;

  ASSERT(Adapter);

  /* if the following is not true, KeRaiseIrql() below will break */
  ASSERT(KeGetCurrentIrql() <= DISPATCH_LEVEL);

  /* XXX what is this crazy black magic? */
  Packet->Reserved[1] = (ULONG_PTR)MacBindingHandle;

  /*
   * Test the packet to see if it is a MAC loopback.
   *
   * We may have to loop this packet if miniport cannot.
   * If dest MAC address of packet == MAC address of adapter,
   * this is a loopback frame.
   */

  if ((Adapter->NdisMiniportBlock.MacOptions & NDIS_MAC_OPTION_NO_LOOPBACK) &&
      MiniAdapterHasAddress(Adapter, Packet))
    {
#if WORKER_TEST
        NdisStatus = MiniQueueWorkItem(Adapter, NdisWorkItemSendLoopback, Packet, FALSE);
        return (NdisStatus == NDIS_STATUS_SUCCESS) ? NDIS_STATUS_PENDING : NdisStatus;
#else
        return ProIndicatePacket(Adapter, Packet);
#endif
    } else {
        /* dev-nt6-1: NDIS 6 adapters do their own DMA via the bridge.
         * The legacy SystemAdapterObject is NULL, so the SG-DMA path
         * below would crash. Skip directly to proSendPacketToMiniport
         * (which has its own NDIS 6 placeholder until the Phase 3 thunk
         * lands). */
        if (Adapter->IsNdis6)
        {
            return proSendPacketToMiniport(Adapter, Packet);
        }

        if (Adapter->NdisMiniportBlock.ScatterGatherListSize != 0)
        {
            NDIS_DbgPrint(MID_TRACE, ("Using Scatter/Gather DMA\n"));

            NdisQueryPacket(Packet,
                            NULL,
                            NULL,
                            &NdisBuffer,
                            &PacketLength);

            Context = ExAllocatePool(NonPagedPool, sizeof(DMA_CONTEXT));
            if (!Context) {
                NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources\n"));
                return NDIS_STATUS_RESOURCES;
            }

            Context->Adapter = Adapter;
            Context->Packet = Packet;

            KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);

            KeFlushIoBuffers(NdisBuffer, FALSE, TRUE);

            NdisStatus = Adapter->NdisMiniportBlock.SystemAdapterObject->DmaOperations->GetScatterGatherList(
                          Adapter->NdisMiniportBlock.SystemAdapterObject,
                          Adapter->NdisMiniportBlock.PhysicalDeviceObject,
                          NdisBuffer,
                          MmGetMdlVirtualAddress(NdisBuffer),
                          PacketLength,
                          ScatterGatherSendPacket,
                          Context,
                          TRUE);

            KeLowerIrql(OldIrql);

            if (!NT_SUCCESS(NdisStatus)) {
                NDIS_DbgPrint(MIN_TRACE, ("GetScatterGatherList failed! (%x)\n", NdisStatus));
                return NdisStatus;
            }

            return NDIS_STATUS_PENDING;
        }


        return proSendPacketToMiniport(Adapter, Packet);
    }
}

NDIS_STATUS NTAPI
ProSend(
    IN  NDIS_HANDLE     MacBindingHandle,
    IN  PNDIS_PACKET    Packet)
/*
 * FUNCTION: NdisSend
 * NOTES:
 *     The binding is referenced until the packet is complete: here, or in
 *     MiniSendComplete if it is pending
 */
{
    PADAPTER_BINDING AdapterBinding = GET_ADAPTER_BINDING(MacBindingHandle);
    NDIS_STATUS NdisStatus;

    if (!ProReferenceSends(AdapterBinding, 1))
        return NDIS_STATUS_CLOSING;

    NdisStatus = ProSendPacket(MacBindingHandle, Packet);
    if (NdisStatus != NDIS_STATUS_PENDING)
        ProSendDone(AdapterBinding);

    return NdisStatus;
}

VOID NTAPI
ProSendPackets(
    IN  NDIS_HANDLE     NdisBindingHandle,
    IN  PPNDIS_PACKET   PacketArray,
    IN  UINT            NumberOfPackets)
{
    PADAPTER_BINDING AdapterBinding = NdisBindingHandle;
    PLOGICAL_ADAPTER Adapter = AdapterBinding->Adapter;
    NDIS_STATUS NdisStatus;
    LONG Count = 0;
    KIRQL OldIrql;
    UINT i;

    for (i = 0; i < NumberOfPackets; i++)
    {
        if (PacketArray[i] != NULL)
            Count++;
    }
    if (!ProReferenceSends(AdapterBinding, Count))
    {
        KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);
        for (i = 0; i < NumberOfPackets; i++)
        {
            if (PacketArray[i] != NULL)
                (*AdapterBinding->ProtocolBinding->Chars.SendCompleteHandler)(
                    AdapterBinding->NdisOpenBlock.ProtocolBindingContext,
                    PacketArray[i],
                    NDIS_STATUS_CLOSING);
        }
        KeLowerIrql(OldIrql);
        return;
    }

    /* dev-nt6-1: NDIS 6 adapters get the Phase 3 TX thunk. B1: use the
     * batched Ndis6TxSendPackets entry which wraps each NDIS_PACKET in
     * an NBL, chains them via NET_BUFFER_LIST_NEXT_NBL, and hands the
     * whole chain to the miniport's SendNetBufferListsHandler in ONE
     * call. Failed wraps are completed synchronously inside the thunk. */
    if (Adapter->IsNdis6)
    {
        extern ULONG Ndis6TxSendPackets(PLOGICAL_ADAPTER, PPNDIS_PACKET, UINT);
        for (i = 0; i < NumberOfPackets; i++)
        {
            if (PacketArray[i] != NULL)
                PacketArray[i]->Reserved[1] = (ULONG_PTR)NdisBindingHandle;
        }
        Ndis6TxSendPackets(Adapter, PacketArray, NumberOfPackets);
        return;
    }

    for (i = 0; i < NumberOfPackets; i++)
        PacketArray[i]->Reserved[1] = (ULONG_PTR)NdisBindingHandle;

    if (Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendPacketsHandler &&
        (Adapter->NdisMiniportBlock.Flags & NDIS_ATTRIBUTE_DESERIALIZE) &&
        Adapter->NdisMiniportBlock.ScatterGatherListSize == 0 &&
        !(Adapter->NdisMiniportBlock.MacOptions & NDIS_MAC_OPTION_NO_LOOPBACK))
    {
        /* A deserialized miniport takes the whole array at once, as is */
        (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.SendPacketsHandler)(
         Adapter->NdisMiniportBlock.MiniportAdapterContext, PacketArray, NumberOfPackets);
        return;
    }

    /* Otherwise every packet takes the NdisSend path: NDIS loops it back if
     * the miniport cannot, maps it for a scatter/gather DMA miniport, and
     * hands it to a serialized miniport one call at a time. NdisSendPackets
     * has no return status: every packet is completed */
    for (i = 0; i < NumberOfPackets; i++)
    {
        NdisStatus = ProSendPacket(NdisBindingHandle, PacketArray[i]);
        if (NdisStatus != NDIS_STATUS_PENDING)
            MiniSendComplete(Adapter, PacketArray[i], NdisStatus);
    }
}

NDIS_STATUS NTAPI
ProTransferData(
    IN  NDIS_HANDLE         MacBindingHandle,
    IN  NDIS_HANDLE         MacReceiveContext,
    IN  UINT                ByteOffset,
    IN  UINT                BytesToTransfer,
    IN  OUT PNDIS_PACKET    Packet,
    OUT PUINT               BytesTransferred)
/*
 * FUNCTION: Forwards a request to copy received data into a protocol-supplied packet
 * ARGUMENTS:
 *     MacBindingHandle  = Adapter binding handle
 *     MacReceiveContext = MAC receive context
 *     ByteOffset        = Offset in the received data, after the header, to copy from
 *     BytesToTransfer   = Number of bytes to copy into packet
 *     Packet            = Pointer to NDIS packet descriptor
 *     BytesTransferred  = Address of buffer to place number of bytes copied
 */
{
    PADAPTER_BINDING AdapterBinding = GET_ADAPTER_BINDING(MacBindingHandle);
    PLOGICAL_ADAPTER Adapter        = AdapterBinding->Adapter;
    NDIS_STATUS Status;
    KIRQL OldIrql;

    NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

    /* dev-nt6-1: NDIS 6 miniports never get TransferDataHandler calls —
     * the NDIS 6 receive path always delivers the full payload in the
     * NB chain, so the lookahead-mismatch path that legacy protocols
     * would take is unused. Return NOT_SUPPORTED defensively. */
    if (Adapter->IsNdis6)
    {
        *BytesTransferred = 0;
        return NDIS_STATUS_NOT_SUPPORTED;
    }

    /* FIXME: Interrupts must be disabled for adapter */
    /* XXX sd - why is that true? */

    if (Adapter->NdisMiniportBlock.IndicatedPacket[NdisCurrentProcessorIndex()]) {
	NDIS_DbgPrint(MAX_TRACE, ("LoopPacket\n"));
        /* We indicate this packet ourselves: it is looped back, or the miniport
         * indicated it as a packet. The offset counts from the end of the header,
         * and the protocol wants the data at the start of its own packet. */
        NdisCopyFromPacketToPacket(Packet,
                                   0,
                                   BytesToTransfer,
                                   Adapter->NdisMiniportBlock.IndicatedPacket[NdisCurrentProcessorIndex()],
                                   Adapter->MediumHeaderSize + ByteOffset,
                                   BytesTransferred);
        return NDIS_STATUS_SUCCESS;
    }

    ASSERT(Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.TransferDataHandler);

    KeRaiseIrql(DISPATCH_LEVEL, &OldIrql);

    /* The receive context is only valid during the indication, and a
     * serialized miniport indicates from one of its serialized handlers:
     * this processor owns the miniport already */
    ASSERT(!MiniIsSerialized(Adapter) ||
           (Adapter->SerialOwned && Adapter->SerialOwnerCpu == NdisCurrentProcessorIndex()));

    Status = (*Adapter->NdisMiniportBlock.DriverHandle->MiniportCharacteristics.TransferDataHandler)(
        Packet,
        BytesTransferred,
        Adapter->NdisMiniportBlock.MiniportAdapterContext,
        MacReceiveContext,
        ByteOffset,
        BytesToTransfer);

    KeLowerIrql(OldIrql);

    return Status;
}



/*
 * @implemented
 */
VOID
EXPORT
NdisCloseAdapter(
    OUT PNDIS_STATUS    Status,
    IN  NDIS_HANDLE     NdisBindingHandle)
/*
 * FUNCTION: Closes an adapter opened with NdisOpenAdapter
 * ARGUMENTS:
 *     Status            = Address of buffer for status information
 *     NdisBindingHandle = Handle returned by NdisOpenAdapter
 * NOTES:
 *     Like Windows, the close is pending while NDIS calls a handler of the
 *     protocol for this binding, on another processor or because the
 *     protocol closes it from inside that handler, and while the miniport
 *     has packets that the protocol sent on it. Packets that NDIS did not
 *     give to the miniport yet are completed here. Afterwards the protocol's
 *     CloseAdapterComplete handler is called.
 */
{
    PADAPTER_BINDING AdapterBinding = GET_ADAPTER_BINDING(NdisBindingHandle);

    NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

    /* Remove from protocol's bound adapters list */
    ExInterlockedRemoveEntryList(&AdapterBinding->ProtocolListEntry, &AdapterBinding->ProtocolBinding->Lock);

    /* Remove protocol from adapter's bound protocols list. The adapter of an
     * abandoned binding is gone, and so is its ProCloseDpc
     * (Ndis6UnbindProtocolsFromAdapter) */
    if (!AdapterBinding->Abandoned && !ProCloseBinding(AdapterBinding, NULL))
    {
        *Status = NDIS_STATUS_PENDING;
        return;
    }

    ExFreePool(AdapterBinding);

    *Status = NDIS_STATUS_SUCCESS;
}


/*
 * @implemented
 */
VOID
EXPORT
NdisDeregisterProtocol(
    OUT PNDIS_STATUS    Status,
    IN NDIS_HANDLE      NdisProtocolHandle)
/*
 * FUNCTION: Releases the resources allocated by NdisRegisterProtocol
 * ARGUMENTS:
 *     Status             = Address of buffer for status information
 *     NdisProtocolHandle = Handle returned by NdisRegisterProtocol
 */
{
    PPROTOCOL_BINDING Protocol = GET_PROTOCOL_BINDING(NdisProtocolHandle);

    NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

    if (!IsListEmpty(&Protocol->AdapterListHead))
    {
        NDIS_DbgPrint(MIN_TRACE, ("Protocol still has adapter bindings; not freeing\n"));
        *Status = NDIS_STATUS_SUCCESS;
        return;
    }

    /* Remove protocol from global list */
    ExInterlockedRemoveEntryList(&Protocol->ListEntry, &ProtocolListLock);

    ExFreePool(Protocol);

    *Status = NDIS_STATUS_SUCCESS;
}


/*
 * @implemented
 */
VOID
EXPORT
NdisOpenAdapter(
    OUT PNDIS_STATUS    Status,
    OUT PNDIS_STATUS    OpenErrorStatus,
    OUT PNDIS_HANDLE    NdisBindingHandle,
    OUT PUINT           SelectedMediumIndex,
    IN  PNDIS_MEDIUM    MediumArray,
    IN  UINT            MediumArraySize,
    IN  NDIS_HANDLE     NdisProtocolHandle,
    IN  NDIS_HANDLE     ProtocolBindingContext,
    IN  PNDIS_STRING    AdapterName,
    IN  UINT            OpenOptions,
    IN  PSTRING         AddressingInformation   OPTIONAL)
/*
 * FUNCTION: Opens an adapter for communication
 * ARGUMENTS:
 *     Status                 = Address of buffer for status information
 *     OpenErrorStatus        = Address of buffer for secondary error code
 *     NdisBindingHandle      = Address of buffer for adapter binding handle
 *     SelectedMediumIndex    = Address of buffer for selected medium
 *     MediumArray            = Pointer to an array of NDIS_MEDIUMs called can support
 *     MediumArraySize        = Number of elements in MediumArray
 *     NdisProtocolHandle     = Handle returned by NdisRegisterProtocol
 *     ProtocolBindingContext = Pointer to caller supplied context area
 *     AdapterName            = Pointer to buffer with name of adapter
 *     OpenOptions            = Bitmask with flags passed to next-lower driver
 *     AddressingInformation  = Optional pointer to buffer with NIC specific information
 */
{
  UINT i;
  BOOLEAN Found;
  PLOGICAL_ADAPTER Adapter;
  PADAPTER_BINDING AdapterBinding;
  PPROTOCOL_BINDING Protocol = GET_PROTOCOL_BINDING(NdisProtocolHandle);

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  if(!NdisProtocolHandle)
    {
      NDIS_DbgPrint(MIN_TRACE, ("NdisProtocolHandle is NULL\n"));
      *OpenErrorStatus = *Status = NDIS_STATUS_FAILURE;
      return;
    }

  Adapter = MiniLocateDevice(AdapterName);
  if (!Adapter)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Adapter not found.\n"));
      *Status = NDIS_STATUS_ADAPTER_NOT_FOUND;
      return;
    }

  /* An NDIS 6 miniport has no medium until its MiniportInitializeEx has
   * set the general attributes: until then MediaType reads 0, which is
   * NdisMedium802_3, and a legacy protocol opening the adapter early (Tcpip
   * from a Linkage\Bind list seeded on an earlier boot) would bind to
   * whatever the miniport turns out to be -- a native 802.11 one included,
   * whose first media-connect then sends Tcpip's reconfigure worker into an
   * interface it never set up.  Refuse until the medium is known; every
   * protocol is offered the adapter again once it has started
   * (ndisRebindAllProtocols). */
  if (Adapter->Ndis6Context != NULL &&
      !((PNDIS6_ADAPTER_EXT)Adapter->Ndis6Context)->GeneralAttrsValid)
    {
      NDIS_DbgPrint(MIN_TRACE, ("NDIS 6 adapter %wZ not initialized yet.\n", AdapterName));
      *Status = NDIS_STATUS_ADAPTER_NOT_READY;
      return;
    }

  /* Find the media type in the list provided by the protocol driver */
  Found = FALSE;
  for (i = 0; i < MediumArraySize; i++)
    {
      if (Adapter->NdisMiniportBlock.MediaType == MediumArray[i])
        {
          *SelectedMediumIndex = i;
          Found = TRUE;
          break;
        }
    }

  if (!Found)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Medium is not supported.\n"));
      *Status = NDIS_STATUS_UNSUPPORTED_MEDIA;
      return;
    }

  /* Now that we have confirmed that the adapter can be opened, create a binding */

  AdapterBinding = ExAllocatePool(NonPagedPool, sizeof(ADAPTER_BINDING));
  if (!AdapterBinding)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
      *Status = NDIS_STATUS_RESOURCES;
      return;
    }

  RtlZeroMemory(AdapterBinding, sizeof(ADAPTER_BINDING));

  AdapterBinding->ProtocolBinding        = Protocol;
  AdapterBinding->Adapter                = Adapter;
  AdapterBinding->NdisOpenBlock.ProtocolBindingContext = ProtocolBindingContext;
  AdapterBinding->References             = 1;
  ExInitializeWorkItem(&AdapterBinding->CloseWorkItem, ProCloseWorker, AdapterBinding);
  KeInitializeTimer(&AdapterBinding->CloseTimer);
  KeInitializeDpc(&AdapterBinding->CloseDpc, ProCloseDpc, AdapterBinding);

  /* Set fields required by some NDIS macros */
  AdapterBinding->NdisOpenBlock.BindingHandle = (NDIS_HANDLE)AdapterBinding;

  /* Set handlers (some NDIS macros require these) */

  AdapterBinding->NdisOpenBlock.RequestHandler      = ProRequest;
  AdapterBinding->NdisOpenBlock.ResetHandler        = ProReset;
  AdapterBinding->NdisOpenBlock.SendHandler         = ProSend;
  AdapterBinding->NdisOpenBlock.SendPacketsHandler  = ProSendPackets;
  AdapterBinding->NdisOpenBlock.TransferDataHandler = ProTransferData;

  AdapterBinding->NdisOpenBlock.RequestCompleteHandler =
    Protocol->Chars.RequestCompleteHandler;

  /* Put on protocol's bound adapters list */
  ExInterlockedInsertTailList(&Protocol->AdapterListHead, &AdapterBinding->ProtocolListEntry, &Protocol->Lock);

  /* Put protocol on adapter's bound protocols list */
  NDIS_DbgPrint(MAX_TRACE, ("acquiring miniport block lock\n"));
  ExInterlockedInsertTailList(&Adapter->ProtocolListHead, &AdapterBinding->AdapterListEntry, &Adapter->NdisMiniportBlock.Lock);

  if (Adapter->IsNdis6)
    {
      extern NDIS_STATUS Ndis6CallMiniportRestartEx(PLOGICAL_ADAPTER Adapter);
      NDIS_STATUS RestartStatus;

      RestartStatus = Ndis6CallMiniportRestartEx(Adapter);
      if (!NT_SUCCESS(RestartStatus))
        {
          KEVENT ClosedEvent;

          ExInterlockedRemoveEntryList(&AdapterBinding->ProtocolListEntry, &Protocol->Lock);

          /* The protocol frees its context once we fail the open */
          KeInitializeEvent(&ClosedEvent, NotificationEvent, FALSE);
          if (!ProCloseBinding(AdapterBinding, &ClosedEvent))
              KeWaitForSingleObject(&ClosedEvent, Executive, KernelMode, FALSE, NULL);
          KeFlushQueuedDpcs();
          ExFreePool(AdapterBinding);
          *Status = RestartStatus;
          return;
        }
    }

  *NdisBindingHandle = (NDIS_HANDLE)AdapterBinding;

  *Status = NDIS_STATUS_SUCCESS;
}

PADAPTER_BINDING
NTAPI
LocateAdapterBindingByName(IN PPROTOCOL_BINDING ProtocolBinding, IN PNDIS_STRING AdapterName)
{
    PLIST_ENTRY CurrentEntry;
    PADAPTER_BINDING AdapterBinding;
    KIRQL OldIrql;

    KeAcquireSpinLock(&ProtocolBinding->Lock, &OldIrql);

    CurrentEntry = ProtocolBinding->AdapterListHead.Flink;

    while (CurrentEntry != &ProtocolBinding->AdapterListHead)
    {
         AdapterBinding = CONTAINING_RECORD(CurrentEntry, ADAPTER_BINDING, ProtocolListEntry);

         if (RtlCompareUnicodeString(AdapterName, &AdapterBinding->Adapter->NdisMiniportBlock.MiniportName, TRUE) == 0)
         {
             KeReleaseSpinLock(&ProtocolBinding->Lock, OldIrql);
             return AdapterBinding;
         }

         CurrentEntry = CurrentEntry->Flink;
    }

    KeReleaseSpinLock(&ProtocolBinding->Lock, OldIrql);

    return NULL;
}

VOID
NTAPI
ndisBindMiniportsToProtocol(OUT PNDIS_STATUS Status, IN PPROTOCOL_BINDING Protocol)
{
  /*
   * bind the protocol to all of its miniports
   *
   * open registry path
   * get list of devices from Bind key
   * call BindAdapterHandler for each
   */
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING RegistryPath;
    WCHAR *RegistryPathStr, *DataPtr = NULL;
    NTSTATUS NtStatus;
    HANDLE DriverKeyHandle = NULL;
    PKEY_VALUE_PARTIAL_INFORMATION KeyInformation = NULL;
    PNDIS_PROTOCOL_CHARACTERISTICS ProtocolCharacteristics = &Protocol->Chars;
    UNICODE_STRING ValueName;
    ULONG ResultLength;
    PLIST_ENTRY CurrentEntry = NULL;

    RegistryPathStr = ExAllocatePoolWithTag(PagedPool, sizeof(SERVICES_KEY) + ProtocolCharacteristics->Name.Length + sizeof(LINKAGE_KEY), NDIS_TAG);
    if(!RegistryPathStr)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
        *Status = NDIS_STATUS_RESOURCES;
        return;
    }

    wcscpy(RegistryPathStr, SERVICES_KEY);
    wcsncat(RegistryPathStr, ((WCHAR *)ProtocolCharacteristics->Name.Buffer), ProtocolCharacteristics->Name.Length / sizeof(WCHAR));
    RegistryPathStr[wcslen(SERVICES_KEY)+ProtocolCharacteristics->Name.Length/sizeof(WCHAR)] = 0;
    wcscat(RegistryPathStr, LINKAGE_KEY);

    RtlInitUnicodeString(&RegistryPath, RegistryPathStr);
    NDIS_DbgPrint(MAX_TRACE, ("Opening configuration key: %wZ\n", &RegistryPath));

    InitializeObjectAttributes(&ObjectAttributes, &RegistryPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NtStatus = ZwOpenKey(&DriverKeyHandle, KEY_READ, &ObjectAttributes);

    ExFreePoolWithTag(RegistryPathStr, NDIS_TAG);

    if(NT_SUCCESS(NtStatus))
    {
        NDIS_DbgPrint(MAX_TRACE, ("Successfully opened the registry configuration\n"));

        RtlInitUnicodeString(&ValueName, L"Bind");

        NtStatus = ZwQueryValueKey(DriverKeyHandle, &ValueName, KeyValuePartialInformation, NULL, 0, &ResultLength);
        if(NtStatus != STATUS_BUFFER_OVERFLOW && NtStatus != STATUS_BUFFER_TOO_SMALL && NtStatus != STATUS_SUCCESS)
        {
            NDIS_DbgPrint(MIN_TRACE, ("Unable to query the Bind value for size\n"));
            ZwClose(DriverKeyHandle);
        }
        else
        {
            KeyInformation = ExAllocatePoolWithTag(PagedPool, sizeof(KEY_VALUE_PARTIAL_INFORMATION) + ResultLength, NDIS_TAG);
            if(!KeyInformation)
            {
                NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
                ZwClose(DriverKeyHandle);
                NtStatus = STATUS_NO_MEMORY;
            }
            else
            {
                NtStatus = ZwQueryValueKey(DriverKeyHandle, &ValueName, KeyValuePartialInformation, KeyInformation,
                                           sizeof(KEY_VALUE_PARTIAL_INFORMATION) + ResultLength, &ResultLength);

                ZwClose(DriverKeyHandle);

                if(!NT_SUCCESS(NtStatus))
                {
                    NDIS_DbgPrint(MIN_TRACE, ("Unable to query the Bind value\n"));
                    ExFreePoolWithTag(KeyInformation, NDIS_TAG);
                    KeyInformation = NULL;
                }
            }
        }
    }

    if (!NT_SUCCESS(NtStatus))
    {
        NDIS_DbgPrint(MID_TRACE, ("Performing global bind for protocol '%wZ'\n", &ProtocolCharacteristics->Name));

        CurrentEntry = AdapterListHead.Flink;
    }
    else
    {
        NDIS_DbgPrint(MID_TRACE, ("Performing standard bind for protocol '%wZ'\n", &ProtocolCharacteristics->Name));

        DataPtr = (WCHAR*)KeyInformation->Data;
    }

    /* Assume success for now */
    *Status = NDIS_STATUS_SUCCESS;

    while (TRUE)
    {
        /* BindContext is for tracking pending binding operations */
        VOID *BindContext = 0;
        NDIS_STRING DeviceName;
        NDIS_STRING RegistryPath;
        WCHAR *RegistryPathStr = NULL;
        ULONG PathLength = 0;
        PLOGICAL_ADAPTER Adapter;

        if (KeyInformation)
        {
            /* Parse the REG_MULTI_SZ entry for device names */
            if (!(*DataPtr))
                break;

            RtlInitUnicodeString(&DeviceName, DataPtr);
        }
        else
        {
            /* Use the device name from the global adapter list */
            if (CurrentEntry == &AdapterListHead)
                break;

            Adapter = CONTAINING_RECORD(CurrentEntry, LOGICAL_ADAPTER, ListEntry);

            DeviceName = Adapter->NdisMiniportBlock.MiniportName;
        }

        /* Make sure the adapter has started */
        if (!MiniLocateDevice(&DeviceName))
        {
            /* It wasn't in the global miniport list, so skip the bind entry */
            goto next;
        }

        /* Make sure this device isn't already bound to this protocol */
        if (LocateAdapterBindingByName(Protocol, &DeviceName))
        {
            /* It was already in this protocol's bound adapter list, so skip the bind entry */
            goto next;
        }

        /*
         * RegistryPath should be:
         *     \Registry\Machine\System\CurrentControlSet\Services\Nic1\Parameters\Tcpip
         *
         *  This is constructed as follows:
         *      SERVICES_KEY + extracted device name + Protocol name from characteristics
         */

        PathLength = sizeof(SERVICES_KEY) +                               /* \Registry\Machine\System\CurrentControlSet\Services\ */
        wcslen( DeviceName.Buffer + 8 ) * sizeof(WCHAR) + /* Adapter1  (extracted from \Device\Adapter1)          */
        sizeof(PARAMETERS_KEY) +                                      /* \Parameters\                                         */
        ProtocolCharacteristics->Name.Length + sizeof(WCHAR);                         /* Tcpip                                                */

        RegistryPathStr = ExAllocatePool(PagedPool, PathLength);
        if(!RegistryPathStr)
        {
            NDIS_DbgPrint(MIN_TRACE, ("insufficient resources.\n"));
            *Status = NDIS_STATUS_RESOURCES;
            break;
        }

        wcscpy(RegistryPathStr, SERVICES_KEY);
        wcscat(RegistryPathStr, DeviceName.Buffer + 8 );
        wcscat(RegistryPathStr, PARAMETERS_KEY);
        wcsncat(RegistryPathStr, ProtocolCharacteristics->Name.Buffer, ProtocolCharacteristics->Name.Length / sizeof(WCHAR) );

        RegistryPathStr[PathLength/sizeof(WCHAR) - 1] = 0;

        RtlInitUnicodeString(&RegistryPath, RegistryPathStr);

        NDIS_DbgPrint(MAX_TRACE, ("Calling protocol's BindAdapter handler with DeviceName %wZ and RegistryPath %wZ\n",
                                  &DeviceName, &RegistryPath));

        {
            BIND_HANDLER BindHandler = ProtocolCharacteristics->BindAdapterHandler;
            if(BindHandler)
            {
                BindHandler(Status, BindContext, &DeviceName, &RegistryPath, 0);
                NDIS_DbgPrint(MID_TRACE, ("%wZ's BindAdapter handler returned 0x%x for %wZ\n", &ProtocolCharacteristics->Name, *Status, &DeviceName));
            }
            else
                NDIS_DbgPrint(MID_TRACE, ("No protocol bind handler specified\n"));
        }

    next:
        if (KeyInformation)
        {
            /* Advance to the next adapter in the REG_MULTI_SZ */
            DataPtr += (DeviceName.Length / sizeof(WCHAR)) + 1;
        }
        else
        {
            /* Advance to the next adapter in the global list */
            CurrentEntry = CurrentEntry->Flink;
        }
    }

    if (KeyInformation)
    {
        ExFreePoolWithTag(KeyInformation, NDIS_TAG);
    }
}

/*
 * @implemented
 */
VOID
EXPORT
NdisRegisterProtocol(
    OUT PNDIS_STATUS                    Status,
    OUT PNDIS_HANDLE                    NdisProtocolHandle,
    IN  PNDIS_PROTOCOL_CHARACTERISTICS  ProtocolCharacteristics,
    IN  UINT                            CharacteristicsLength)
/*
 * FUNCTION: Registers an NDIS driver's ProtocolXxx entry points
 * ARGUMENTS:
 *     Status                  = Address of buffer for status information
 *     NdisProtocolHandle      = Address of buffer for handle used to identify the driver
 *     ProtocolCharacteristics = Pointer to NDIS_PROTOCOL_CHARACTERISTICS structure
 *     CharacteristicsLength   = Size of structure which ProtocolCharacteristics targets
 * NOTES:
 *     - you *must* set NdisProtocolHandle before doing anything that could wind up
 *       getting BindAdapterHandler, as it will probably call OpenAdapter with this handle
 *     - the above implies that the initialization of the protocol block must be complete
 *       by then
 * TODO:
 *     - break this function up - probably do a 'ndisRefreshProtocolBindings' function
 *     - make this thing able to handle >1 protocol
 */
{
  PPROTOCOL_BINDING Protocol;
  NTSTATUS NtStatus;
  NDIS_STATUS BindStatus;
  UINT MinSize;
  PNET_PNP_EVENT PnPEvent;

  NDIS_DbgPrint(MAX_TRACE, ("Called.\n"));

  *NdisProtocolHandle = NULL;

  /* first validate the PROTOCOL_CHARACTERISTICS */
  switch (ProtocolCharacteristics->MajorNdisVersion)
    {
    case 0x03:
      /* we don't really want to support ndis3 drivers - so we complain for now */
      NDIS_DbgPrint(MID_TRACE, ("NDIS 3 protocol attempting to register\n"));
      MinSize = sizeof(NDIS30_PROTOCOL_CHARACTERISTICS);
      break;

    case 0x04:
      MinSize = sizeof(NDIS40_PROTOCOL_CHARACTERISTICS);
      break;

    case 0x05:
      /* Identical for both NDIS50 and NDIS51 */
      MinSize = sizeof(NDIS50_PROTOCOL_CHARACTERISTICS);
      break;

    default:
      *Status = NDIS_STATUS_BAD_VERSION;
      NDIS_DbgPrint(MIN_TRACE, ("Incorrect characteristics size\n"));
      return;
    }

  if (CharacteristicsLength < MinSize)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Bad protocol characteristics.\n"));
      *Status = NDIS_STATUS_BAD_CHARACTERISTICS;
      return;
    }

  /* set up the protocol block */
  Protocol = ExAllocatePool(NonPagedPool, sizeof(PROTOCOL_BINDING));
  if (!Protocol)
    {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
      *Status = NDIS_STATUS_RESOURCES;
      return;
    }

  RtlZeroMemory(Protocol, sizeof(PROTOCOL_BINDING));
  RtlCopyMemory(&Protocol->Chars, ProtocolCharacteristics, MinSize);

  NtStatus = RtlUpcaseUnicodeString(&Protocol->Chars.Name, &ProtocolCharacteristics->Name, TRUE);
  if (!NT_SUCCESS(NtStatus))
    {
      NDIS_DbgPrint(MIN_TRACE, ("Insufficient resources.\n"));
      ExFreePool(Protocol);
      *Status = NDIS_STATUS_RESOURCES;
      return;
    }

  KeInitializeSpinLock(&Protocol->Lock);

  InitializeListHead(&Protocol->AdapterListHead);

  /* We must set this before the call to ndisBindMiniportsToProtocol because the protocol's
   * BindAdapter handler might need it */

  *NdisProtocolHandle = Protocol;

  /* The protocol is registered whatever its BindAdapter handler makes of the
   * adapters it is offered: declining all of them is a normal outcome, as on
   * Windows, and so is running out of resources while binding one */
  ndisBindMiniportsToProtocol(&BindStatus, Protocol);

  /* Should we only send this if ndisBindMiniportsToProtocol succeeds? */
  PnPEvent = ProSetupPnPEvent(NetEventBindsComplete, NULL, 0);
  if (PnPEvent)
  {
      if (Protocol->Chars.PnPEventHandler)
      {
          /* We call this with a NULL binding context because it affects all bindings */
          NtStatus = (*Protocol->Chars.PnPEventHandler)(NULL,
                                                        PnPEvent);

          /* FIXME: We don't support this yet */
          ASSERT(NtStatus != NDIS_STATUS_PENDING);
      }

      ExFreePool(PnPEvent);
  }

  ExInterlockedInsertTailList(&ProtocolListHead, &Protocol->ListEntry, &ProtocolListLock);
  *Status = NDIS_STATUS_SUCCESS;
}

/*
 * @implemented
 */
VOID
EXPORT
NdisRequest(
    OUT PNDIS_STATUS    Status,
    IN  NDIS_HANDLE     NdisBindingHandle,
    IN  PNDIS_REQUEST   NdisRequest)
/*
 * FUNCTION: Forwards a request to an NDIS driver
 * ARGUMENTS:
 *     Status            = Address of buffer for status information
 *     NdisBindingHandle = Adapter binding handle
 *     NdisRequest       = Pointer to request to perform
 */
{
    *Status = ProRequest(NdisBindingHandle, NdisRequest);
}

/*
 * @implemented
 */
VOID
EXPORT
NdisReset(
    OUT PNDIS_STATUS    Status,
    IN  NDIS_HANDLE     NdisBindingHandle)
{
    *Status = ProReset(NdisBindingHandle);
}

/*
 * @implemented
 */
#undef NdisSend
VOID
EXPORT
NdisSend(
    OUT PNDIS_STATUS    Status,
    IN  NDIS_HANDLE     NdisBindingHandle,
    IN  PNDIS_PACKET    Packet)
/*
 * FUNCTION: Forwards a request to send a packet
 * ARGUMENTS:
 *     Status             = Address of buffer for status information
 *     NdisBindingHandle  = Adapter binding handle
 *     Packet             = Pointer to NDIS packet descriptor
 */
{
    *Status = ProSend(NdisBindingHandle, Packet);
}

/*
 * @implemented
 */
#undef NdisSendPackets
VOID
EXPORT
NdisSendPackets(
    IN  NDIS_HANDLE     NdisBindingHandle,
    IN  PPNDIS_PACKET   PacketArray,
    IN  UINT            NumberOfPackets)
{
    ProSendPackets(NdisBindingHandle, PacketArray, NumberOfPackets);
}

/*
 * @implemented
 */
#undef NdisTransferData
VOID
EXPORT
NdisTransferData(
    OUT     PNDIS_STATUS    Status,
    IN      NDIS_HANDLE     NdisBindingHandle,
    IN      NDIS_HANDLE     MacReceiveContext,
    IN      UINT            ByteOffset,
    IN      UINT            BytesToTransfer,
    IN OUT	PNDIS_PACKET    Packet,
    OUT     PUINT           BytesTransferred)
/*
 * FUNCTION: Forwards a request to copy received data into a protocol-supplied packet
 * ARGUMENTS:
 *     Status            = Address of buffer for status information
 *     NdisBindingHandle = Adapter binding handle
 *     MacReceiveContext = MAC receive context
 *     ByteOffset        = Offset in the received data, after the header, to copy from
 *     BytesToTransfer   = Number of bytes to copy into packet
 *     Packet            = Pointer to NDIS packet descriptor
 *     BytesTransferred  = Address of buffer to place number of bytes copied
 */
{
    *Status = ProTransferData(NdisBindingHandle,
                              MacReceiveContext,
                              ByteOffset,
                              BytesToTransfer,
                              Packet,
                              BytesTransferred);
}

/*
 * @implemented
 */
VOID
NTAPI
NdisReEnumerateProtocolBindings(IN NDIS_HANDLE NdisProtocolHandle)
{
    NDIS_STATUS NdisStatus;

    ndisBindMiniportsToProtocol(&NdisStatus, NdisProtocolHandle);
}

VOID
ndisRebindAllProtocols(VOID)
{
    PLIST_ENTRY CurrentEntry;
    PPROTOCOL_BINDING ProtocolBinding;
    NDIS_STATUS NdisStatus;

    CurrentEntry = ProtocolListHead.Flink;
    while (CurrentEntry != &ProtocolListHead)
    {
        ProtocolBinding = CONTAINING_RECORD(CurrentEntry, PROTOCOL_BINDING, ListEntry);
        ndisBindMiniportsToProtocol(&NdisStatus, ProtocolBinding);
        CurrentEntry = CurrentEntry->Flink;
    }
}


/*
 * @implemented
 */
VOID
EXPORT
NdisGetDriverHandle(
    IN  PNDIS_HANDLE    NdisBindingHandle,
    OUT PNDIS_HANDLE    NdisDriverHandle)
/*
 * FUNCTION:
 * ARGUMENTS:
 * NOTES:
 *    NDIS 5.0
 */
{
    PADAPTER_BINDING Binding = (PADAPTER_BINDING)NdisBindingHandle;

    if (!Binding)
    {
        NDIS_DbgPrint(MIN_TRACE, ("Bad binding handle\n"));
        *NdisDriverHandle = NULL;
        return;
    }

    *NdisDriverHandle = Binding->Adapter->NdisMiniportBlock.DriverHandle;
}

/* EOF */
