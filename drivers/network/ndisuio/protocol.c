/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS User I/O driver
 * FILE:        protocol.c
 * PURPOSE:     Protocol stuff
 * PROGRAMMERS: Cameron Gutman (cameron.gutman@reactos.org)
 */

#include "ndisuio.h"

#define NDEBUG
#include <debug.h>

VOID
NTAPI
NduOpenAdapterComplete(NDIS_HANDLE ProtocolBindingContext,
                       NDIS_STATUS Status,
                       NDIS_STATUS OpenStatus)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext = ProtocolBindingContext;

    DPRINT("Asynchronous adapter open completed\n");

    /* Store the final status and signal the event */
    AdapterContext->AsyncStatus = Status;
    KeSetEvent(&AdapterContext->AsyncEvent, IO_NO_INCREMENT, FALSE);
}

VOID
NTAPI
NduCloseAdapterComplete(NDIS_HANDLE ProtocolBindingContext,
                        NDIS_STATUS Status)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext = ProtocolBindingContext;

    DPRINT("Asynchronous adapter close completed\n");

    /* Store the final status and signal the event */
    AdapterContext->AsyncStatus = Status;
    KeSetEvent(&AdapterContext->AsyncEvent, IO_NO_INCREMENT, FALSE);
}

NDIS_STATUS
NTAPI
NduNetPnPEvent(NDIS_HANDLE ProtocolBindingContext,
               PNET_PNP_EVENT NetPnPEvent)
{
    PNDIS_DEVICE_POWER_STATE PowerState;

    DPRINT("NetPnPEvent\n");

    switch (NetPnPEvent->NetEvent)
    {
        case NetEventQueryRemoveDevice:
            /* Nothing to do */
            DPRINT1("NetPnPEvent: QueryRemoveDevice\n");
            return NDIS_STATUS_SUCCESS;

        case NetEventSetPower:
            ASSERT(NetPnPEvent->BufferLength >= sizeof(*PowerState));

            PowerState = NetPnPEvent->Buffer;
            switch (*PowerState)
            {
                case NdisDeviceStateD0:
                    DPRINT1("NetPnPEvent: SetPower D0\n");
                    return NDIS_STATUS_SUCCESS;

                default:
                    DPRINT1("NetPnPEvent: SetPower state %d not supported\n", *PowerState);
                    return NDIS_STATUS_FAILURE;
            }

        case NetEventQueryPower:
            DPRINT1("NetPnPEvent: QueryPower\n");
            return NDIS_STATUS_SUCCESS;

        case NetEventCancelRemoveDevice:
            DPRINT1("NetPnPEvent: CancelRemoveDevice\n");
            return NDIS_STATUS_SUCCESS;

        case NetEventReconfigure:
            DPRINT1("NetPnPEvent: Reconfigure\n");
            return NDIS_STATUS_SUCCESS;

        case NetEventBindList:
            DPRINT1("NetPnPEvent: BindList\n");
            return NDIS_STATUS_SUCCESS;

        case NetEventBindsComplete:
            DPRINT("NetPnPEvent: BindsComplete\n");
            return NDIS_STATUS_SUCCESS;

        case NetEventPnPCapabilities:
            DPRINT1("NetPnPEvent: PnPCapabilities\n");
            return NDIS_STATUS_SUCCESS;

        default:
            DPRINT1("NetPnPEvent unimplemented for net event 0x%x\n", NetPnPEvent->NetEvent);
            return NDIS_STATUS_FAILURE;
    }
}

VOID
NTAPI
NduSendComplete(NDIS_HANDLE ProtocolBindingContext,
                PNDIS_PACKET Packet,
                NDIS_STATUS Status)
{
    PNDISUIO_COMPLETION Completion = PACKET_CONTEXT(Packet);

    DPRINT("Asynchronous adapter send completed\n");

    /* Store the final status and signal the event */
    Completion->Status = Status;
    KeSetEvent(&Completion->Event, IO_NO_INCREMENT, FALSE);
}

/* Queues a packet whose data was transferred, and frees the packet descriptor */
static
NDIS_STATUS
FinishTransfer(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
               PNDISUIO_PACKET_ENTRY PacketEntry,
               PNDIS_PACKET Packet,
               NDIS_STATUS Status,
               UINT BytesTransferred)
{
    CleanupAndFreePacket(Packet);

    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("Failed to transfer data with status 0x%x\n", Status);
        ExFreePool(PacketEntry);
        return NDIS_STATUS_NOT_ACCEPTED;
    }

    PacketEntry->PacketLength = PacketEntry->HeaderLength + BytesTransferred;
    QueueReceivedPacket(AdapterContext, PacketEntry);
    return NDIS_STATUS_SUCCESS;
}

VOID
NTAPI
NduTransferDataComplete(NDIS_HANDLE ProtocolBindingContext,
                        PNDIS_PACKET Packet,
                        NDIS_STATUS Status,
                        UINT BytesTransferred)
{
    PNDISUIO_PACKET_ENTRY PacketEntry = PACKET_CONTEXT(Packet);

    DPRINT("Asynchronous adapter transfer completed\n");

    FinishTransfer(ProtocolBindingContext, PacketEntry, Packet, Status, BytesTransferred);
}

VOID
NTAPI
NduResetComplete(NDIS_HANDLE ProtocolBindingContext,
                 NDIS_STATUS Status)
{
    /* We never reset an adapter */
}

VOID
NTAPI
NduRequestComplete(NDIS_HANDLE ProtocolBindingContext,
                   PNDIS_REQUEST NdisRequest,
                   NDIS_STATUS Status)
{
    PNDISUIO_REQUEST Request = CONTAINING_RECORD(NdisRequest, NDISUIO_REQUEST, Request);

    DPRINT("Asynchronous adapter request completed\n");

    /* Store the final status and signal the event */
    Request->Completion.Status = Status;
    KeSetEvent(&Request->Completion.Event, IO_NO_INCREMENT, FALSE);
}

NDIS_STATUS
NTAPI
NduReceive(NDIS_HANDLE ProtocolBindingContext,
           NDIS_HANDLE MacReceiveContext,
           PVOID HeaderBuffer,
           UINT HeaderBufferSize,
           PVOID LookAheadBuffer,
           UINT LookaheadBufferSize,
           UINT PacketSize)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext = ProtocolBindingContext;
    PNDISUIO_PACKET_ENTRY PacketEntry;
    PNDIS_PACKET Packet;
    NDIS_STATUS Status;
    UINT BytesTransferred = 0;

    DPRINT("Received a %d byte packet\n", PacketSize);

    /* Discard if nobody is waiting for it. This is only a shortcut,
     * QueueReceivedPacket checks it again */
    if (AdapterContext->OpenEntry == NULL)
        return NDIS_STATUS_NOT_ACCEPTED;

    /* Allocate a packet entry to hold the packet data and header */
    PacketEntry = ExAllocatePool(NonPagedPool,
                                 FIELD_OFFSET(NDISUIO_PACKET_ENTRY, PacketData) +
                                 HeaderBufferSize + PacketSize);
    if (!PacketEntry)
        return NDIS_STATUS_NOT_ACCEPTED;

    /* Copy the header data */
    PacketEntry->HeaderLength = HeaderBufferSize;
    RtlCopyMemory(PacketEntry->PacketData, HeaderBuffer, HeaderBufferSize);

    if (LookaheadBufferSize >= PacketSize)
    {
        /* All of the packet is here already */
        NdisCopyLookaheadData(PacketEntry->PacketData + HeaderBufferSize,
                              LookAheadBuffer,
                              PacketSize,
                              AdapterContext->MacOptions);
        PacketEntry->PacketLength = HeaderBufferSize + PacketSize;
        QueueReceivedPacket(AdapterContext, PacketEntry);
        return NDIS_STATUS_SUCCESS;
    }

    /* Allocate the packet descriptor and buffer */
    Packet = CreatePacketFromPoolBuffer(AdapterContext,
                                        PacketEntry->PacketData + HeaderBufferSize,
                                        PacketSize);
    if (!Packet)
    {
        ExFreePool(PacketEntry);
        return NDIS_STATUS_NOT_ACCEPTED;
    }
    PACKET_CONTEXT(Packet) = PacketEntry;

    /* Transfer the packet data into our data buffer */
    NdisTransferData(&Status,
                     AdapterContext->BindingHandle,
                     MacReceiveContext,
                     0,
                     PacketSize,
                     Packet,
                     &BytesTransferred);
    if (Status == NDIS_STATUS_PENDING)
    {
        /* NduTransferDataComplete does the rest. We cannot wait here */
        return NDIS_STATUS_SUCCESS;
    }

    return FinishTransfer(AdapterContext, PacketEntry, Packet, Status, BytesTransferred);
}

VOID
NTAPI
NduReceiveComplete(NDIS_HANDLE ProtocolBindingContext)
{
    /* No op */
}

VOID
NTAPI
NduStatus(NDIS_HANDLE ProtocolBindingContext,
          NDIS_STATUS GeneralStatus,
          PVOID StatusBuffer,
          UINT StatusBufferSize)
{
    /* FIXME: Implement status tracking */
}

VOID
NTAPI
NduStatusComplete(NDIS_HANDLE ProtocolBindingContext)
{
    /* FIXME: Implement status tracking */
}

/* Frees an adapter context that NDIS and the handles do not use (anymore) */
static
VOID
FreeAdapterContext(PNDISUIO_ADAPTER_CONTEXT AdapterContext)
{
    if (AdapterContext->PacketPoolHandle != NULL)
        NdisFreePacketPool(AdapterContext->PacketPoolHandle);
    if (AdapterContext->BufferPoolHandle != NULL)
        NdisFreeBufferPool(AdapterContext->BufferPoolHandle);
    RtlFreeUnicodeString(&AdapterContext->DeviceName);
    RtlFreeUnicodeString(&AdapterContext->DeviceDesc);
    ExFreePool(AdapterContext);
}

static
NDIS_STATUS
CloseAdapterBinding(PNDISUIO_ADAPTER_CONTEXT AdapterContext)
{
    NDIS_STATUS Status;

    /* Send the close request */
    KeClearEvent(&AdapterContext->AsyncEvent);
    NdisCloseAdapter(&Status,
                     AdapterContext->BindingHandle);

    /* Wait for a pending close */
    if (Status == NDIS_STATUS_PENDING)
    {
        KeWaitForSingleObject(&AdapterContext->AsyncEvent,
                              Executive,
                              KernelMode,
                              FALSE,
                              NULL);
        Status = AdapterContext->AsyncStatus;
    }

    return Status;
}

/* Ends the use of an adapter that was taken out of the list */
static
NDIS_STATUS
ReleaseAdapter(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
               PLIST_ENTRY Reads)
{
    NDIS_STATUS Status;

    DPRINT("Unbinding adapter %wZ\n", &AdapterContext->DeviceName);

    /* Nobody finds the adapter anymore. End the reads that wait for a packet,
     * and wait for the requests and sends: NDIS still completes them */
    FailReads(Reads, STATUS_DEVICE_REMOVED);
    ExWaitForRundownProtectionRelease(&AdapterContext->Rundown);

    Status = CloseAdapterBinding(AdapterContext);

    /* The timer is not set anymore, but its DPC may still run */
    KeCancelTimer(&AdapterContext->ReadTimer);
    KeFlushQueuedDpcs();

    FreeAdapterContext(AdapterContext);

    return Status;
}

static
NDIS_STATUS
UnbindAdapterByContext(PNDISUIO_ADAPTER_CONTEXT AdapterContext)
{
    LIST_ENTRY Reads;

    InitializeListHead(&Reads);

    /* Remove the adapter context from the global list, and from its handle */
    ExAcquireFastMutex(&GlobalAdapterListLock);
    RemoveEntryList(&AdapterContext->ListEntry);
    DetachOpenEntry(AdapterContext, &Reads);
    ExReleaseFastMutex(&GlobalAdapterListLock);

    return ReleaseAdapter(AdapterContext, &Reads);
}

/* For the unload: NdisDeregisterProtocol does not unbind */
VOID
UnbindAllAdapters(VOID)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext;
    LIST_ENTRY Reads;

    for (;;)
    {
        InitializeListHead(&Reads);
        AdapterContext = NULL;

        ExAcquireFastMutex(&GlobalAdapterListLock);
        if (!IsListEmpty(&GlobalAdapterList))
        {
            AdapterContext = CONTAINING_RECORD(RemoveHeadList(&GlobalAdapterList),
                                               NDISUIO_ADAPTER_CONTEXT, ListEntry);
            DetachOpenEntry(AdapterContext, &Reads);
        }
        ExReleaseFastMutex(&GlobalAdapterListLock);

        if (AdapterContext == NULL)
            break;
        ReleaseAdapter(AdapterContext, &Reads);
    }
}

/* Queries a ULONG while the adapter is bound */
static
NDIS_STATUS
QueryAdapterValue(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                  NDIS_OID Oid,
                  PULONG Value)
{
    NDISUIO_REQUEST Request;

    RtlZeroMemory(&Request, sizeof(Request));
    Request.Request.RequestType = NdisRequestQueryInformation;
    Request.Request.DATA.QUERY_INFORMATION.Oid = Oid;
    Request.Request.DATA.QUERY_INFORMATION.InformationBuffer = Value;
    Request.Request.DATA.QUERY_INFORMATION.InformationBufferLength = sizeof(*Value);
    return SendAdapterRequest(AdapterContext, &Request);
}

static
NDIS_STATUS
BindAdapterByName(PNDIS_STRING DeviceName)
{
    NDIS_STATUS OpenErrorStatus;
    PNDISUIO_ADAPTER_CONTEXT AdapterContext;
    NDIS_MEDIUM SupportedMedia[1] = {NdisMedium802_3};
    UINT SelectedMedium;
    NDIS_STATUS Status;
    ULONG NameLength;

    /* Allocate the adapter context */
    AdapterContext = ExAllocatePool(NonPagedPool, sizeof(*AdapterContext));
    if (!AdapterContext)
    {
        return NDIS_STATUS_RESOURCES;
    }

    /* Set up the adapter context */
    RtlZeroMemory(AdapterContext, sizeof(*AdapterContext));
    KeInitializeEvent(&AdapterContext->AsyncEvent, SynchronizationEvent, FALSE);
    KeInitializeSpinLock(&AdapterContext->Spinlock);
    ExInitializeRundownProtection(&AdapterContext->Rundown);
    InitializeReads(AdapterContext);

    /* Store the name without a terminator, so an open matches
     * whether or not the caller passes one */
    NameLength = DeviceName->Length;
    if (NameLength >= sizeof(WCHAR) &&
        DeviceName->Buffer[NameLength / sizeof(WCHAR) - 1] == UNICODE_NULL)
    {
        NameLength -= sizeof(WCHAR);
    }

    AdapterContext->DeviceName.Length =
    AdapterContext->DeviceName.MaximumLength = (USHORT)NameLength;
    AdapterContext->DeviceName.Buffer = ExAllocatePool(NonPagedPool, NameLength);
    if (!AdapterContext->DeviceName.Buffer)
    {
        FreeAdapterContext(AdapterContext);
        return NDIS_STATUS_RESOURCES;
    }

    /* Copy the device name into the adapter context */
    RtlCopyMemory(AdapterContext->DeviceName.Buffer, DeviceName->Buffer, NameLength);

    DPRINT("Binding adapter %wZ\n", &AdapterContext->DeviceName);

    /* Create the buffer pool */
    NdisAllocateBufferPool(&Status,
                           &AdapterContext->BufferPoolHandle,
                           50);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("Failed to allocate buffer pool with status 0x%x\n", Status);
        FreeAdapterContext(AdapterContext);
        return Status;
    }

    /* Create the packet pool */
    NdisAllocatePacketPool(&Status,
                           &AdapterContext->PacketPoolHandle,
                           25,
                           PROTOCOL_RESERVED_SIZE_IN_PACKET);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("Failed to allocate packet pool with status 0x%x\n", Status);
        FreeAdapterContext(AdapterContext);
        return Status;
    }

    /* Send the open request */
    NdisOpenAdapter(&Status,
                    &OpenErrorStatus,
                    &AdapterContext->BindingHandle,
                    &SelectedMedium,
                    SupportedMedia,
                    1,
                    GlobalProtocolHandle,
                    AdapterContext,
                    DeviceName,
                    0,
                    NULL);

    /* Wait for a pending open */
    if (Status == NDIS_STATUS_PENDING)
    {
        KeWaitForSingleObject(&AdapterContext->AsyncEvent,
                              Executive,
                              KernelMode,
                              FALSE,
                              NULL);
        Status = AdapterContext->AsyncStatus;
    }

    /* Check the final status */
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("Failed to open adapter for bind with status 0x%x\n", Status);
        FreeAdapterContext(AdapterContext);
        return Status;
    }

    /* Get the MAC options */
    Status = QueryAdapterValue(AdapterContext, OID_GEN_MAC_OPTIONS, &AdapterContext->MacOptions);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("Failed to get MAC options with status 0x%x\n", Status);
        CloseAdapterBinding(AdapterContext);
        FreeAdapterContext(AdapterContext);
        return Status;
    }

    /* And how much can be sent at once */
    Status = QueryAdapterValue(AdapterContext, OID_GEN_MAXIMUM_TOTAL_SIZE, &AdapterContext->MaximumTotalSize);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("Failed to get the maximum packet size with status 0x%x\n", Status);
        CloseAdapterBinding(AdapterContext);
        FreeAdapterContext(AdapterContext);
        return Status;
    }

    /* Cache the adapter description for binding enumeration (non-fatal) */
    Status = NdisQueryAdapterInstanceName(&AdapterContext->DeviceDesc,
                                          AdapterContext->BindingHandle);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        /* Leave the description empty; it is only used for display purposes */
        RtlInitUnicodeString(&AdapterContext->DeviceDesc, NULL);
    }

    /* Add the adapter context to the global list */
    ExAcquireFastMutex(&GlobalAdapterListLock);
    InsertTailList(&GlobalAdapterList, &AdapterContext->ListEntry);
    ExReleaseFastMutex(&GlobalAdapterListLock);

    return STATUS_SUCCESS;
}

VOID
NTAPI
NduBindAdapter(PNDIS_STATUS Status,
               NDIS_HANDLE BindContext,
               PNDIS_STRING DeviceName,
               PVOID SystemSpecific1,
               PVOID SystemSpecific2)
{
    /* Use our helper function to create a context for this adapter */
    *Status = BindAdapterByName(DeviceName);
}

VOID
NTAPI
NduUnbindAdapter(PNDIS_STATUS Status,
                 NDIS_HANDLE ProtocolBindingContext,
                 NDIS_HANDLE UnbindContext)
{
    /* This is forced unbind. UnbindAdapterByContext() will take care of
     * invalidating file handles pointer to this adapter for us */
    *Status = UnbindAdapterByContext(ProtocolBindingContext);
}
