/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS library
 * FILE:        ndis/protocol.h
 * PURPOSE:     Definitions for routines used by NDIS protocol drivers
 */

#pragma once

typedef struct _PROTOCOL_BINDING {
    LIST_ENTRY                    ListEntry;        /* Entry on global list */
    KSPIN_LOCK                    Lock;             /* Protecting spin lock */
    NDIS_PROTOCOL_CHARACTERISTICS Chars;            /* Characteristics */
    WORK_QUEUE_ITEM               WorkItem;         /* Work item */
    LIST_ENTRY                    AdapterListHead;  /* List of adapter bindings */
} PROTOCOL_BINDING, *PPROTOCOL_BINDING;

#define GET_PROTOCOL_BINDING(Handle)((PPROTOCOL_BINDING)Handle)


typedef struct _ADAPTER_BINDING {
    NDIS_OPEN_BLOCK NdisOpenBlock;                            /* NDIS defined fields */

    LIST_ENTRY        ListEntry;                /* Entry on global list */
    LIST_ENTRY        ProtocolListEntry;        /* Entry on protocol binding adapter list */
    LIST_ENTRY        AdapterListEntry;         /* Entry on logical adapter list */
    KSPIN_LOCK        Lock;                     /* Protecting spin lock */
    PPROTOCOL_BINDING ProtocolBinding;          /* Protocol that opened adapter */
    PLOGICAL_ADAPTER  Adapter;                  /* Adapter opened by protocol */

    /*
     * NDIS calls the protocol's handlers without holding a lock: they may
     * send, issue requests or close the binding. A reference (one for the
     * open, one for each walk of the adapter's list that is at the binding,
     * see ProNextBinding, and one for each packet that the protocol sent and
     * that is not complete) keeps the binding on the adapter's list, and
     * NdisCloseAdapter from completing. Protected by the adapter's
     * NdisMiniportBlock.Lock
     */
    LONG              References;
    LONG              PendingSends;             /* Packets among the references */
    BOOLEAN           Closing;                  /* Closed: no more calls */
    BOOLEAN           Abandoned;                /* Its adapter is gone, but the protocol did not close it */
    PKEVENT           ClosedEvent;              /* Set by the last reference, instead of CloseWorkItem */
    WORK_QUEUE_ITEM   CloseWorkItem;            /* Completes a pending NdisCloseAdapter */
    KTIMER            CloseTimer;               /* Runs while the close is pending */
    KDPC              CloseDpc;
} ADAPTER_BINDING, *PADAPTER_BINDING;

typedef struct _NDIS_REQUEST_MAC_BLOCK {
    PVOID Unknown1;
    PNDIS_OPEN_BLOCK Binding;
    PVOID Unknown3;
    PVOID Unknown4;
} NDIS_REQUEST_MAC_BLOCK, *PNDIS_REQUEST_MAC_BLOCK;

#define GET_ADAPTER_BINDING(Handle)((PADAPTER_BINDING)Handle)


extern LIST_ENTRY ProtocolListHead;
extern KSPIN_LOCK ProtocolListLock;


PADAPTER_BINDING
ProNextBinding(
    PLOGICAL_ADAPTER Adapter,
    PADAPTER_BINDING Current);

VOID
ProAbandonBinding(
    PLOGICAL_ADAPTER Adapter,
    PLIST_ENTRY      Entry);

VOID
ProSendDone(
    PADAPTER_BINDING Binding);

NDIS_STATUS
ProIndicatePacket(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET Packet);

VOID NTAPI
ProSendPackets(
    IN  NDIS_HANDLE     NdisBindingHandle,
    IN  PPNDIS_PACKET   PacketArray,
    IN  UINT            NumberOfPackets);

NTSTATUS
NTAPI
NdisIPnPQueryStopDevice(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp);

NTSTATUS
NTAPI
NdisIPnPCancelStopDevice(
    IN PDEVICE_OBJECT DeviceObject,
    PIRP Irp);

NDIS_STATUS
proSendPacketToMiniport(PLOGICAL_ADAPTER Adapter, PNDIS_PACKET Packet);

VOID
NTAPI
ndisBindMiniportsToProtocol(OUT PNDIS_STATUS Status, IN PPROTOCOL_BINDING Protocol);

/* EOF */
