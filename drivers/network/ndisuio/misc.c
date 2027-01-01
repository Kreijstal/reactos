/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS NDIS User I/O driver
 * FILE:        misc.c
 * PURPOSE:     Helper functions
 * PROGRAMMERS: Cameron Gutman (cameron.gutman@reactos.org)
 */

#include "ndisuio.h"

#define NDEBUG
#include <debug.h>

PNDIS_PACKET
CreatePacketFromPoolBuffer(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                           PVOID Buffer,
                           ULONG BufferSize)
{
    PNDIS_PACKET Packet;
    PNDIS_BUFFER NdisBuffer;
    NDIS_STATUS Status;

    /* Allocate a packet descriptor */
    NdisAllocatePacket(&Status,
                       &Packet,
                       AdapterContext->PacketPoolHandle);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("No free packet descriptors\n");
        return NULL;
    }

    /* Allocate the NDIS buffer mapping the pool */
    NdisAllocateBuffer(&Status,
                       &NdisBuffer,
                       AdapterContext->BufferPoolHandle,
                       Buffer,
                       BufferSize);
    if (Status != NDIS_STATUS_SUCCESS)
    {
        DPRINT1("No free buffer descriptors\n");
        NdisFreePacket(Packet);
        return NULL;
    }
    NdisChainBufferAtFront(Packet, NdisBuffer);

    /* Return the packet */
    return Packet;
}

VOID
CleanupAndFreePacket(PNDIS_PACKET Packet)
{
    PNDIS_BUFFER Buffer;

    /* Free each buffer, the memory behind it belongs to the caller */
    while (TRUE)
    {
        /* Unchain each buffer */
        NdisUnchainBufferAtFront(Packet, &Buffer);
        if (!Buffer)
            break;

        /* Free the buffer */
        NdisFreeBuffer(Buffer);
    }

    /* Free the packet descriptor */
    NdisFreePacket(Packet);
}

/* Returns the adapter of a handle, or NULL. It stays valid until
 * ReleaseAdapterContext is called */
PNDISUIO_ADAPTER_CONTEXT
AcquireAdapterContext(PFILE_OBJECT FileObject)
{
    PNDISUIO_OPEN_ENTRY OpenEntry = FileObject->FsContext;
    PNDISUIO_ADAPTER_CONTEXT AdapterContext;

    ExAcquireFastMutex(&GlobalAdapterListLock);
    AdapterContext = OpenEntry->AdapterContext;
    if (AdapterContext != NULL && !ExAcquireRundownProtection(&AdapterContext->Rundown))
        AdapterContext = NULL;
    ExReleaseFastMutex(&GlobalAdapterListLock);

    return AdapterContext;
}

VOID
ReleaseAdapterContext(PNDISUIO_ADAPTER_CONTEXT AdapterContext)
{
    ExReleaseRundownProtection(&AdapterContext->Rundown);
}

NTSTATUS
OpenAdapterContext(PNDISUIO_OPEN_ENTRY OpenEntry,
                   PUNICODE_STRING DeviceName)
{
    PNDISUIO_ADAPTER_CONTEXT AdapterContext;
    PLIST_ENTRY CurrentEntry;
    /* No such device, or somebody has it open */
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    KIRQL OldIrql;

    ExAcquireFastMutex(&GlobalAdapterListLock);

    /* A handle has one adapter */
    CurrentEntry = OpenEntry->AdapterContext ? &GlobalAdapterList : GlobalAdapterList.Flink;
    while (CurrentEntry != &GlobalAdapterList)
    {
        AdapterContext = CONTAINING_RECORD(CurrentEntry, NDISUIO_ADAPTER_CONTEXT, ListEntry);

        /* Check if the device name matches */
        if (RtlEqualUnicodeString(&AdapterContext->DeviceName, DeviceName, TRUE))
        {
            /* An open for read-write is exclusive */
            KeAcquireSpinLock(&AdapterContext->Spinlock, &OldIrql);
            if (AdapterContext->OpenEntry == NULL)
            {
                AdapterContext->OpenEntry = OpenEntry;
                OpenEntry->AdapterContext = AdapterContext;
                Status = STATUS_SUCCESS;
            }
            KeReleaseSpinLock(&AdapterContext->Spinlock, OldIrql);
            break;
        }

        CurrentEntry = CurrentEntry->Flink;
    }

    ExReleaseFastMutex(&GlobalAdapterListLock);

    return Status;
}

VOID
CloseAdapterContext(PNDISUIO_OPEN_ENTRY OpenEntry)
{
    LIST_ENTRY Reads;

    InitializeListHead(&Reads);

    ExAcquireFastMutex(&GlobalAdapterListLock);
    if (OpenEntry->AdapterContext != NULL)
        DetachOpenEntry(OpenEntry->AdapterContext, &Reads);
    ExReleaseFastMutex(&GlobalAdapterListLock);

    FailReads(&Reads, STATUS_CANCELLED);
}

/* Sends an OID request to the adapter and waits for its end */
NDIS_STATUS
SendAdapterRequest(PNDISUIO_ADAPTER_CONTEXT AdapterContext,
                   PNDISUIO_REQUEST Request)
{
    NDIS_STATUS Status;

    KeInitializeEvent(&Request->Completion.Event, NotificationEvent, FALSE);

    NdisRequest(&Status,
                AdapterContext->BindingHandle,
                &Request->Request);
    if (Status == NDIS_STATUS_PENDING)
    {
        KeWaitForSingleObject(&Request->Completion.Event,
                              Executive,
                              KernelMode,
                              FALSE,
                              NULL);
        Status = Request->Completion.Status;
    }

    return Status;
}
