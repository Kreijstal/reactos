/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS library
 * FILE:        ndis/miniport.h
 * PURPOSE:     Definitions for routines used by NDIS miniport drivers
 */

#pragma once

struct _ADAPTER_BINDING;

typedef struct _HARDWARE_ADDRESS {
    union {
        UCHAR Medium802_3[ETH_LENGTH_OF_ADDRESS];
    } Type;
} HARDWARE_ADDRESS, *PHARDWARE_ADDRESS;

/* Information about a miniport */
typedef struct _NDIS_M_DRIVER_BLOCK {
    LIST_ENTRY                      ListEntry;                /* Entry on global list */
    KSPIN_LOCK                      Lock;                     /* Protecting spin lock */
    NDIS_MINIPORT_CHARACTERISTICS   MiniportCharacteristics;  /* Miniport characteristics */
    WORK_QUEUE_ITEM                 WorkItem;                 /* Work item */
    PDRIVER_OBJECT                  DriverObject;             /* Driver object of miniport */
    LIST_ENTRY                      DeviceList;               /* Adapters created by miniport */
    PUNICODE_STRING                 RegistryPath;             /* SCM Registry key */
#if !defined(_MSC_VER) && defined(_NDIS_)
} NDIS_M_DRIVER_BLOCK_COMPATIBILITY_HACK_DONT_USE;
#else
} NDIS_M_DRIVER_BLOCK, *PNDIS_M_DRIVER_BLOCK;
#endif

/* There must be some defined struct to do this... */
typedef struct _NDIS_M_DEVICE_BLOCK {
    PDEVICE_OBJECT DeviceObject;
    PNDIS_STRING   SymbolicName;
    PDRIVER_DISPATCH MajorFunction[IRP_MJ_MAXIMUM_FUNCTION+1];
} NDIS_M_DEVICE_BLOCK, *PNDIS_M_DEVICE_BLOCK;

/* resources allocated on behalf on the miniport */
#define MINIPORT_RESOURCE_TYPE_REGISTRY_DATA 0
#define MINIPORT_RESOURCE_TYPE_MEMORY        1
typedef struct _MINIPORT_RESOURCE {
    LIST_ENTRY     ListEntry;
    ULONG          ResourceType;
    PVOID          Resource;
} MINIPORT_RESOURCE, *PMINIPORT_RESOURCE;

/* Configuration context */
typedef struct _MINIPORT_CONFIGURATION_CONTEXT {
    NDIS_HANDLE    Handle;
    LIST_ENTRY     ResourceListHead;
    KSPIN_LOCK     ResourceLock;
} MINIPORT_CONFIGURATION_CONTEXT, *PMINIPORT_CONFIGURATION_CONTEXT;

/* Bugcheck callback context */
typedef struct _MINIPORT_BUGCHECK_CONTEXT {
    PVOID                       DriverContext;
    ADAPTER_SHUTDOWN_HANDLER    ShutdownHandler;
    PKBUGCHECK_CALLBACK_RECORD  CallbackRecord;
} MINIPORT_BUGCHECK_CONTEXT, *PMINIPORT_BUGCHECK_CONTEXT;

/* a miniport's shared memory */
typedef struct _MINIPORT_SHARED_MEMORY {
    PDMA_ADAPTER          AdapterObject;
    ULONG                 Length;
    PHYSICAL_ADDRESS      PhysicalAddress;
    PVOID                 VirtualAddress;
    BOOLEAN               Cached;
    PNDIS_MINIPORT_BLOCK  Adapter;
    PVOID                 Context;
    PIO_WORKITEM          WorkItem;
} MINIPORT_SHARED_MEMORY, *PMINIPORT_SHARED_MEMORY;

/* A structure of WrapperConfigurationContext (not compatible with the
   Windows one). */
typedef struct _NDIS_WRAPPER_CONTEXT {
    HANDLE            RegistryHandle;
    PDEVICE_OBJECT    DeviceObject;
    ULONG             BusNumber;
    ULONG             SlotNumber;
} NDIS_WRAPPER_CONTEXT, *PNDIS_WRAPPER_CONTEXT;

#define GET_MINIPORT_DRIVER(Handle)((PNDIS_M_DRIVER_BLOCK)Handle)

/* Information about a logical adapter */
typedef struct _LOGICAL_ADAPTER
{
    NDIS_MINIPORT_BLOCK         NdisMiniportBlock;      /* NDIS defined fields */
    PNDIS_MINIPORT_WORK_ITEM    WorkQueueHead;          /* Head of work queue */
    PNDIS_MINIPORT_WORK_ITEM    WorkQueueTail;          /* Tail of work queue */
    LIST_ENTRY                  ListEntry;              /* Entry on global list */
    LIST_ENTRY                  MiniportListEntry;      /* Entry on miniport driver list */
    LIST_ENTRY                  ProtocolListHead;       /* List of bound protocols */
    ULONG                       MediumHeaderSize;       /* Size of medium header */
    HARDWARE_ADDRESS            Address;                /* Hardware address of adapter */
    ULONG                       AddressLength;          /* Length of hardware address */
    PMINIPORT_BUGCHECK_CONTEXT  BugcheckContext;        /* Adapter's shutdown handler */
    BUS_INTERFACE_STANDARD     BusInterface;
    BOOLEAN                    BusInterfaceQueried;

    /* dev-nt6-1 branch: NDIS 6 extension fields. The flag is FALSE for
     * legacy NDIS 5.x adapters; the void* points at a NDIS6_ADAPTER_EXT
     * (declared in ndis6_internal.h) when the adapter is bound to an
     * NDIS 6 miniport driver. */
#ifdef ENABLE_WDI
    NDIS_HANDLE                 HookAdapterHandle;
#endif
    BOOLEAN                     IsNdis6;                /* TRUE if NDIS 6 miniport */
    PVOID                       Ndis6Context;           /* PNDIS6_ADAPTER_EXT */
    PVOID                       WdfReserved[4];         /* NdisGetDeviceReservedExtension area
                                                           (NDIS-WDF miniports stash their
                                                           framework context here) */

    /* Serialization of a serialized (non-NDIS_ATTRIBUTE_DESERIALIZE) miniport:
     * NDIS never runs two of its MiniportXxx handlers (Send(Packets),
     * HandleInterrupt, Query/SetInformation, Reset, ReturnPacket,
     * CheckForHang, NDIS_MINIPORT_TIMER functions) at once. Calls that find
     * it busy are deferred to the owner (see MiniTakeSerialization /
     * MiniReleaseSerialization). Protected by SerialLock, and so is
     * NdisMiniportBlock.TimerQueue, the expired timers it runs on release */
    KSPIN_LOCK                  SerialLock;
    BOOLEAN                     SerialOwned;            /* A MiniportXxx call is in progress */
    BOOLEAN                     SerialDpcDeferred;      /* HandleInterrupt to run on release */
    BOOLEAN                     SerialSendDeferred;     /* Sends were queued, kick the worker on release */
    BOOLEAN                     SerialRequestDeferred;  /* PendingRequest to issue on release */
    BOOLEAN                     SerialResetDeferred;    /* MiniportReset to run on release */
    ULONG                       SerialOwnerCpu;         /* Processor of the owner (at DISPATCH_LEVEL) */
    PNDIS_PACKET                SerialReturnHead;       /* Packets to give back to MiniportReturnPacket */
    PNDIS_PACKET                SerialReturnTail;       /* on release, linked by MINI_RETURN_LINK */

    /* MiniportWorker services the work queue, one run at a time. Protected
     * by NdisMiniportBlock.Lock */
    PIO_WORKITEM                WorkerItem;
    BOOLEAN                     WorkerQueued;           /* Queued or running */
    BOOLEAN                     WorkerRerun;            /* Kicked while queued or running */
    KEVENT                      WorkerIdleEvent;        /* Set while !WorkerQueued */

    /* Requests waiting for the one in progress (PendingRequest) to finish,
     * oldest first. Protected by NdisMiniportBlock.Lock */
    PNDIS_MINIPORT_WORK_ITEM    RequestQueueHead;
    PNDIS_MINIPORT_WORK_ITEM    RequestQueueTail;
} LOGICAL_ADAPTER, *PLOGICAL_ADAPTER;

#define GET_LOGICAL_ADAPTER(Handle)((PLOGICAL_ADAPTER)Handle)

/*
 * WrapperReservedEx belongs to NDIS in both MiniportReserved layouts.
 *
 * While a received packet is out with the protocols it holds the packet's
 * references: one for each that a protocol kept, and MINI_INDICATION_REFS
 * that the indication holds until it is done with the packet. Whoever drops
 * the last one gives the packet back to the miniport, exactly once.
 * Afterwards, while the packet waits to be returned to a busy serialized
 * miniport, the same field links it into the adapter's return queue.
 */
#define MINI_PACKET_REFS(Packet) (*(volatile LONG *)(Packet)->WrapperReservedEx)
#define MINI_INDICATION_REFS     0x10000
#define MINI_RETURN_LINK(Packet) (*(PNDIS_PACKET *)(Packet)->WrapperReservedEx)
C_ASSERT(sizeof(((PNDIS_PACKET)NULL)->WrapperReservedEx) >= sizeof(LONG));

/*
 * Makes the caller the owner of a serialized miniport, if nobody is.
 * Called at DISPATCH_LEVEL with SerialLock held: a caller that does not get
 * the miniport leaves its work to the owner under the same lock hold.
 */
FORCEINLINE
BOOLEAN
MiniTakeSerialization(
    PLOGICAL_ADAPTER Adapter)
{
    ASSERT(KeGetCurrentIrql() == DISPATCH_LEVEL);

    if (Adapter->SerialOwned)
        return FALSE;

    Adapter->SerialOwned = TRUE;
#if (NTDDI_VERSION >= NTDDI_WIN7)
    Adapter->SerialOwnerCpu = KeGetCurrentProcessorIndex();
#else
    Adapter->SerialOwnerCpu = KeGetCurrentProcessorNumber();
#endif
    return TRUE;
}

extern LIST_ENTRY MiniportListHead;
extern KSPIN_LOCK MiniportListLock;
extern LIST_ENTRY AdapterListHead;
extern KSPIN_LOCK AdapterListLock;


#if DBG
VOID
MiniDisplayPacket(
    PNDIS_PACKET Packet,
    PCSTR Reason);
#endif /* DBG */

VOID
MiniIndicateData(
    PLOGICAL_ADAPTER    Adapter,
    PNDIS_PACKET        LoopbackPacket,
    NDIS_HANDLE         MacReceiveContext,
    PVOID               HeaderBuffer,
    UINT                HeaderBufferSize,
    PVOID               LookaheadBuffer,
    UINT                LookaheadBufferSize,
    UINT                PacketSize);

BOOLEAN
MiniAdapterHasAddress(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET Packet);

PLOGICAL_ADAPTER
MiniLocateDevice(
    PNDIS_STRING AdapterName);

NDIS_STATUS
MiniQueryInformation(
    PLOGICAL_ADAPTER    Adapter,
    NDIS_OID            Oid,
    ULONG               Size,
    PVOID               Buffer,
    PULONG              BytesWritten);

NDIS_STATUS
FASTCALL
MiniQueueWorkItem(
    PLOGICAL_ADAPTER    Adapter,
    NDIS_WORK_ITEM_TYPE WorkItemType,
    PVOID               WorkItemContext,
    BOOLEAN             Top);

NDIS_STATUS
FASTCALL
MiniDequeueWorkItem(
    PLOGICAL_ADAPTER    Adapter,
    NDIS_WORK_ITEM_TYPE *WorkItemType,
    PVOID               *WorkItemContext);

NDIS_STATUS
MiniDoRequest(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_REQUEST NdisRequest);

BOOLEAN
NdisFindDevice(
    UINT   VendorID,
    UINT   DeviceID,
    PUINT  BusNumber,
    PUINT  SlotNumber);

VOID
NdisStartDevices(VOID);

VOID
NTAPI
MiniportWorker(
    IN PDEVICE_OBJECT DeviceObject,
    IN PVOID WorkItem);

VOID NTAPI
MiniSendComplete(
    IN  NDIS_HANDLE     MiniportAdapterHandle,
    IN  PNDIS_PACKET    Packet,
    IN  NDIS_STATUS     Status);

BOOLEAN
MiniQueueSendIfBusy(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET     Packet,
    PNDIS_STATUS     Status);

struct _ADAPTER_BINDING;

PNDIS_PACKET
MiniDequeueSendOfBinding(
    PLOGICAL_ADAPTER         Adapter,
    struct _ADAPTER_BINDING *Binding);

VOID
MiniEndSend(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET     Packet,
    NDIS_STATUS      Status,
    BOOLEAN          KickWorker);

NDIS_STATUS
MiniReset(
    PLOGICAL_ADAPTER Adapter);

VOID
NTAPI
MiniResetComplete(
    IN  NDIS_HANDLE MiniportAdapterHandle,
    IN  NDIS_STATUS Status,
    IN  BOOLEAN     AddressingReset);

/* 60oid.c */
BOOLEAN
Ndis6HasResetHandlerEx(
    PLOGICAL_ADAPTER Adapter);

NDIS_STATUS
Ndis6CallResetHandlerEx(
    PLOGICAL_ADAPTER Adapter,
    PBOOLEAN         AddressingReset);

VOID
Ndis6IndicateReset(
    PLOGICAL_ADAPTER Adapter,
    NDIS_STATUS      StatusCode);

VOID
MiniDoAddressingReset(
    PLOGICAL_ADAPTER Adapter);

VOID
MiniKickWorker(
    PLOGICAL_ADAPTER Adapter);

BOOLEAN
MiniIsSerialized(
    PLOGICAL_ADAPTER Adapter);

VOID
MiniRunTimer(
    PLOGICAL_ADAPTER     Adapter,
    PNDIS_MINIPORT_TIMER Timer);

VOID
MiniRunHandleInterrupt(
    PLOGICAL_ADAPTER Adapter);

VOID
MiniReleaseSerialization(
    PLOGICAL_ADAPTER Adapter);

NDIS_STATUS
MiniSendSerialized(
    PLOGICAL_ADAPTER Adapter,
    PNDIS_PACKET     Packet,
    BOOLEAN          Requeue,
    PBOOLEAN         Queued);

/* EOF */
