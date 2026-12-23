/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Transmit path: NET_BUFFER_LISTs to bulk-out transfers
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Each NET_BUFFER is one Ethernet frame and one bulk-out transfer:
 * copied into a transmit context behind the room the minidriver asked for
 * (Adapter->TxHeadroom), framed by its TxFixup (a descriptor, a header, an
 * NTB) and submitted.  NBLs wait in a FIFO for free contexts, which is
 * usbnet's tx queue; an NBL completes when the last of its frames has.
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

/* NBL MiniportReserved: [0] frames still in flight, [1] its status. */
#define USBNET_NBL_PENDING(Nbl) ((volatile LONG *)&(Nbl)->MiniportReserved[0])
#define USBNET_NBL_STATUS(Nbl)  (*(NDIS_STATUS *)&(Nbl)->MiniportReserved[1])

static VOID UsbNetPumpTx(_In_ PUSBNET_ADAPTER Adapter);

static ULONG
UsbNetCompleteFlags(VOID)
{
    return KeGetCurrentIrql() == DISPATCH_LEVEL ? NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0;
}

/* One frame of Nbl is done. */
static VOID
UsbNetNblFrameDone(_In_ PUSBNET_ADAPTER Adapter, _In_ PNET_BUFFER_LIST Nbl,
                   _In_ NDIS_STATUS Status)
{
    if (Status != NDIS_STATUS_SUCCESS)
        USBNET_NBL_STATUS(Nbl) = Status;

    if (InterlockedDecrement(USBNET_NBL_PENDING(Nbl)) == 0)
    {
        NET_BUFFER_LIST_STATUS(Nbl) = USBNET_NBL_STATUS(Nbl);
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle, Nbl,
                                        UsbNetCompleteFlags());
    }
}

/* Copy one NET_BUFFER, which may span several MDLs, into a flat buffer. */
static ULONG
UsbNetCopyNetBuffer(_In_ PNET_BUFFER NetBuffer, _Out_writes_bytes_(MaxLength) PUCHAR Dest,
                    _In_ ULONG MaxLength)
{
    PMDL Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
    ULONG Offset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    ULONG Remaining = NET_BUFFER_DATA_LENGTH(NetBuffer);
    ULONG Copied = 0;

    if (Remaining > MaxLength)
        return 0;

    while (Mdl != NULL && Remaining > 0)
    {
        PUCHAR Va = MmGetSystemAddressForMdlSafe(Mdl, LowPagePriority);
        ULONG MdlLength = MmGetMdlByteCount(Mdl);
        ULONG Chunk;

        if (Va == NULL)
            return 0;
        if (Offset >= MdlLength)
        {
            Offset -= MdlLength;
            Mdl = Mdl->Next;
            continue;
        }

        Chunk = min(MdlLength - Offset, Remaining);
        NdisMoveMemory(Dest + Copied, Va + Offset, Chunk);
        Copied += Chunk;
        Remaining -= Chunk;
        Offset = 0;
        Mdl = Mdl->Next;
    }

    return Remaining == 0 ? Copied : 0;
}

/* Frame one NET_BUFFER into Tx and submit it. */
static NDIS_STATUS
UsbNetTransmit(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_TX_CONTEXT Tx,
               _In_ PNET_BUFFER Nb)
{
    ULONG Room = USBNET_TX_BUFFER_SIZE - Adapter->TxHeadroom - 64;
    ULONG Length = NET_BUFFER_DATA_LENGTH(Nb);

    if (Length < USBNET_ETH_HLEN || Length > min(Room, (ULONG)USBNET_MAX_FRAME))
        return NDIS_STATUS_INVALID_LENGTH;

    if (UsbNetCopyNetBuffer(Nb, Tx->Buffer + Adapter->TxHeadroom, Room) != Length)
        return NDIS_STATUS_RESOURCES;

    if (Adapter->Info->TxFixup != NULL)
        Length = Adapter->Info->TxFixup(Adapter, Tx->Buffer, Length);
    if (Length == 0 || Length > USBNET_TX_BUFFER_SIZE)
        return NDIS_STATUS_FAILURE;

    Tx->Length = Length;
    Adapter->TxBytes += NET_BUFFER_DATA_LENGTH(Nb);
    return UsbNetSubmitTx(Adapter, Tx);
}

/*
 * Move queued frames into free transmit contexts.  One caller at a time,
 * so frames leave in the order NDIS gave them.
 */
static VOID
UsbNetPumpTx(_In_ PUSBNET_ADAPTER Adapter)
{
    for (;;)
    {
        if (InterlockedCompareExchange(&Adapter->TxPumping, 1, 0) != 0)
            return;

        for (;;)
        {
            PUSBNET_TX_CONTEXT Tx;
            PNET_BUFFER_LIST Nbl;
            PNET_BUFFER Nb;
            NDIS_STATUS Status;
            KIRQL OldIrql;

            KeAcquireSpinLock(&Adapter->TxQueueLock, &OldIrql);
            if (Adapter->TxQueueHead == NULL)
            {
                KeReleaseSpinLock(&Adapter->TxQueueLock, OldIrql);
                break;
            }
            Tx = UsbNetAllocateTx(Adapter);
            if (Tx == NULL)
            {
                KeReleaseSpinLock(&Adapter->TxQueueLock, OldIrql);
                break;
            }

            Nbl = Adapter->TxQueueHead;
            Nb = Adapter->TxQueueNextNb;
            Adapter->TxQueueNextNb = NET_BUFFER_NEXT_NB(Nb);
            if (Adapter->TxQueueNextNb == NULL)
            {
                Adapter->TxQueueHead = NET_BUFFER_LIST_NEXT_NBL(Nbl);
                if (Adapter->TxQueueHead == NULL)
                    Adapter->TxQueueTail = NULL;
                else
                    Adapter->TxQueueNextNb = NET_BUFFER_LIST_FIRST_NB(Adapter->TxQueueHead);
            }
            KeReleaseSpinLock(&Adapter->TxQueueLock, OldIrql);

            Tx->Nbl = Nbl;
            Status = UsbNetTransmit(Adapter, Tx, Nb);
            if (Status != NDIS_STATUS_SUCCESS)
            {
                Adapter->TxDropped++;
                UsbNetFreeTx(Adapter, Tx);
                UsbNetNblFrameDone(Adapter, Nbl, Status);
            }
        }

        InterlockedExchange(&Adapter->TxPumping, 0);

        /* A completion that came in while we held the pump found it busy:
         * look again rather than leave its frames queued. */
        if (Adapter->TxQueueHead == NULL || ExQueryDepthSList(&Adapter->TxFreeList) == 0)
            return;
    }
}

/* Bulk-out completion (usb.c), at DISPATCH_LEVEL or below. */
VOID
UsbNetTxComplete(_In_ PUSBNET_ADAPTER Adapter, _In_ PUSBNET_TX_CONTEXT Tx,
                 _In_ BOOLEAN Success)
{
    PNET_BUFFER_LIST Nbl = Tx->Nbl;

    if (Success)
        Adapter->TxFrames++;
    else
        Adapter->TxErrors++;

    UsbNetFreeTx(Adapter, Tx);
    if (Nbl != NULL)
        UsbNetNblFrameDone(Adapter, Nbl, Success ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE);

    UsbNetPumpTx(Adapter);
}

/* Fail everything still queued (pause, halt, surprise removal). */
VOID
UsbNetDrainTxQueue(_In_ PUSBNET_ADAPTER Adapter, _In_ NDIS_STATUS Status)
{
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER Nb;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->TxQueueLock, &OldIrql);
    Nbl = Adapter->TxQueueHead;
    Nb = Adapter->TxQueueNextNb;
    Adapter->TxQueueHead = NULL;
    Adapter->TxQueueTail = NULL;
    Adapter->TxQueueNextNb = NULL;
    KeReleaseSpinLock(&Adapter->TxQueueLock, OldIrql);

    while (Nbl != NULL)
    {
        PNET_BUFFER_LIST Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);

        /* The frames of this NBL that never left. */
        for (; Nb != NULL; Nb = NET_BUFFER_NEXT_NB(Nb))
            UsbNetNblFrameDone(Adapter, Nbl, Status);

        Nbl = Next;
        if (Nbl != NULL)
            Nb = NET_BUFFER_LIST_FIRST_NB(Nbl);
    }
}

VOID
NTAPI
UsbNetSendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;
    PNET_BUFFER_LIST Nbl, Next, Failed = NULL;
    NDIS_STATUS Reject = NDIS_STATUS_SUCCESS;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(PortNumber);

    if (Adapter->Flags & USBNET_STATE_REMOVED)
        Reject = NDIS_STATUS_ADAPTER_REMOVED;
    else if (Adapter->Flags & USBNET_STATE_HALTING)
        Reject = NDIS_STATUS_FAILURE;
    else if (Adapter->Flags & USBNET_STATE_PAUSED)
        Reject = NDIS_STATUS_PAUSED;
    else if (Adapter->LinkKnown && !Adapter->LinkUp)
        Reject = NDIS_STATUS_MEDIA_DISCONNECTED;

    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = Next)
    {
        PNET_BUFFER Nb;
        LONG Frames = 0;

        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;

        for (Nb = NET_BUFFER_LIST_FIRST_NB(Nbl); Nb != NULL; Nb = NET_BUFFER_NEXT_NB(Nb))
            Frames++;

        if (Reject != NDIS_STATUS_SUCCESS || Frames == 0)
        {
            NET_BUFFER_LIST_STATUS(Nbl) = Reject != NDIS_STATUS_SUCCESS ? Reject
                                                                         : NDIS_STATUS_SUCCESS;
            NET_BUFFER_LIST_NEXT_NBL(Nbl) = Failed;
            Failed = Nbl;
            continue;
        }

        *USBNET_NBL_PENDING(Nbl) = Frames;
        USBNET_NBL_STATUS(Nbl) = NDIS_STATUS_SUCCESS;

        KeAcquireSpinLock(&Adapter->TxQueueLock, &OldIrql);
        if (Adapter->TxQueueTail != NULL)
        {
            NET_BUFFER_LIST_NEXT_NBL(Adapter->TxQueueTail) = Nbl;
        }
        else
        {
            Adapter->TxQueueHead = Nbl;
            Adapter->TxQueueNextNb = NET_BUFFER_LIST_FIRST_NB(Nbl);
        }
        Adapter->TxQueueTail = Nbl;
        KeReleaseSpinLock(&Adapter->TxQueueLock, OldIrql);
    }

    if (Failed != NULL)
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle, Failed,
                                        (SendFlags & NDIS_SEND_FLAGS_DISPATCH_LEVEL) ?
                                        NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);

    UsbNetPumpTx(Adapter);
}

VOID
NTAPI
UsbNetCancelSend(_In_ NDIS_HANDLE MiniportAdapterContext, _In_ PVOID CancelId)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;
    PNET_BUFFER_LIST Nbl, Prev = NULL, Next, Cancelled = NULL;
    KIRQL OldIrql;

    /* Only NBLs none of whose frames has left can be cancelled; the head
     * of the queue may be partly sent, so it stays. */
    KeAcquireSpinLock(&Adapter->TxQueueLock, &OldIrql);
    for (Nbl = Adapter->TxQueueHead; Nbl != NULL; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        if (Nbl != Adapter->TxQueueHead && NDIS_GET_NET_BUFFER_LIST_CANCEL_ID(Nbl) == CancelId)
        {
            NET_BUFFER_LIST_NEXT_NBL(Prev) = Next;
            if (Adapter->TxQueueTail == Nbl)
                Adapter->TxQueueTail = Prev;
            NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SEND_ABORTED;
            NET_BUFFER_LIST_NEXT_NBL(Nbl) = Cancelled;
            Cancelled = Nbl;
            continue;
        }
        Prev = Nbl;
    }
    KeReleaseSpinLock(&Adapter->TxQueueLock, OldIrql);

    if (Cancelled != NULL)
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle, Cancelled,
                                        UsbNetCompleteFlags());
}
