/*
 * PROJECT:     ReactOS Intel I225/I226 Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Buffers, transmit and receive
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Frames to send are copied into buffers of the driver. Received ones are handed
 * to NDIS in the buffer the device wrote them to, and another one takes its place.
 */

#include "igc.h"

#define NDEBUG
#include <debug.h>

/* The NET_BUFFERs of a list that are not sent yet, and the next one to send */
#define IGC_NBL_LEFT(Nbl)   (*(ULONG_PTR *)&NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0])
#define IGC_NBL_NEXT(Nbl)   (*(PNET_BUFFER *)&NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[1])

static VOID
IgcQueueNbl(
    _Inout_ PIGC_NBL_QUEUE Queue,
    _In_ PNET_BUFFER_LIST Nbl)
{
    NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;
    if (Queue->Head == NULL)
        Queue->Head = Nbl;
    else
        NET_BUFFER_LIST_NEXT_NBL(Queue->Tail) = Nbl;
    Queue->Tail = Nbl;
}

static ULONG
IgcFrameKind(
    _In_reads_(IGC_MAC_LENGTH) const UCHAR *Address)
{
    if (!(Address[0] & 1))
        return IGC_DIRECTED;
    if ((Address[0] & Address[1] & Address[2] & Address[3] & Address[4] & Address[5]) == 0xFF)
        return IGC_BROADCAST;
    return IGC_MULTICAST;
}

/* MEMORY *********************************************************************/

static BOOLEAN
IgcInitializeBuffer(
    _In_ PIGC_ADAPTER Adapter,
    _Out_ PIGC_BUFFER Buffer,
    _In_ ULONG Index)
{
    IGC_BLOCK *Block = &Adapter->Blocks[Index / IGC_BLOCK_BUFFERS];
    ULONG Offset = (Index % IGC_BLOCK_BUFFERS) * IGC_BUFFER_SIZE;

    Buffer->Data = (PUCHAR)Block->Data + Offset;
    Buffer->Address.QuadPart = Block->Address.QuadPart + Offset;
    Buffer->Mdl = NdisAllocateMdl(Adapter->MiniportHandle, Buffer->Data, IGC_BUFFER_SIZE);
    return Buffer->Mdl != NULL;
}

NDIS_STATUS
IgcAllocateMemory(
    _In_ PIGC_ADAPTER Adapter)
{
    NET_BUFFER_LIST_POOL_PARAMETERS Pool;
    PIGC_BUFFER Buffer;
    ULONG i;

    NdisMAllocateSharedMemory(Adapter->MiniportHandle,
                              IGC_TX_COUNT * sizeof(IGC_DESCRIPTOR),
                              FALSE,
                              (PVOID *)&Adapter->TxRing,
                              &Adapter->TxRingAddress);
    NdisMAllocateSharedMemory(Adapter->MiniportHandle,
                              IGC_RX_COUNT * sizeof(IGC_DESCRIPTOR),
                              FALSE,
                              (PVOID *)&Adapter->RxRing,
                              &Adapter->RxRingAddress);
    if (Adapter->TxRing == NULL || Adapter->RxRing == NULL)
        return NDIS_STATUS_RESOURCES;

    for (i = 0; i < IGC_BLOCKS; i++)
    {
        NdisMAllocateSharedMemory(Adapter->MiniportHandle,
                                  IGC_BLOCK_SIZE,
                                  TRUE,
                                  &Adapter->Blocks[i].Data,
                                  &Adapter->Blocks[i].Address);
        if (Adapter->Blocks[i].Data == NULL)
            return NDIS_STATUS_RESOURCES;
    }

    RtlZeroMemory(&Pool, sizeof(Pool));
    Pool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Pool.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Pool.Header.Size = sizeof(Pool);
    Pool.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    Pool.fAllocateNetBuffer = TRUE;
    Pool.PoolTag = IGC_TAG;
    Adapter->RxPool = NdisAllocateNetBufferListPool(Adapter->MiniportHandle, &Pool);
    if (Adapter->RxPool == NULL)
        return NDIS_STATUS_RESOURCES;

    for (i = 0; i < IGC_TX_COUNT; i++)
    {
        if (!IgcInitializeBuffer(Adapter, &Adapter->TxBuffers[i], i))
            return NDIS_STATUS_RESOURCES;
    }

    for (i = 0; i < IGC_RX_BUFFERS; i++)
    {
        Buffer = &Adapter->RxBuffers[i];
        if (!IgcInitializeBuffer(Adapter, Buffer, IGC_TX_COUNT + i))
            return NDIS_STATUS_RESOURCES;

        Buffer->NetBufferList = NdisAllocateNetBufferAndNetBufferList(Adapter->RxPool,
                                                                      0,
                                                                      0,
                                                                      Buffer->Mdl,
                                                                      0,
                                                                      0);
        if (Buffer->NetBufferList == NULL)
            return NDIS_STATUS_RESOURCES;
        Buffer->NetBufferList->SourceHandle = Adapter->MiniportHandle;
        NET_BUFFER_LIST_MINIPORT_RESERVED(Buffer->NetBufferList)[0] = Buffer;

        if (i < IGC_RX_COUNT)
        {
            Adapter->RxSlots[i] = Buffer;
        }
        else
        {
            Buffer->Next = Adapter->RxFree;
            Adapter->RxFree = Buffer;
        }
    }

    return NDIS_STATUS_SUCCESS;
}

VOID
IgcFreeMemory(
    _In_ PIGC_ADAPTER Adapter)
{
    ULONG i;

    ASSERT(Adapter->RxIndicated == 0);

    for (i = 0; i < IGC_RX_BUFFERS; i++)
    {
        if (Adapter->RxBuffers[i].NetBufferList != NULL)
            NdisFreeNetBufferList(Adapter->RxBuffers[i].NetBufferList);
        if (Adapter->RxBuffers[i].Mdl != NULL)
            NdisFreeMdl(Adapter->RxBuffers[i].Mdl);
    }
    for (i = 0; i < IGC_TX_COUNT; i++)
    {
        if (Adapter->TxBuffers[i].Mdl != NULL)
            NdisFreeMdl(Adapter->TxBuffers[i].Mdl);
    }
    if (Adapter->RxPool != NULL)
        NdisFreeNetBufferListPool(Adapter->RxPool);

    for (i = 0; i < IGC_BLOCKS; i++)
    {
        if (Adapter->Blocks[i].Data != NULL)
        {
            NdisMFreeSharedMemory(Adapter->MiniportHandle,
                                  IGC_BLOCK_SIZE,
                                  TRUE,
                                  Adapter->Blocks[i].Data,
                                  Adapter->Blocks[i].Address);
        }
    }
    if (Adapter->RxRing != NULL)
    {
        NdisMFreeSharedMemory(Adapter->MiniportHandle,
                              IGC_RX_COUNT * sizeof(IGC_DESCRIPTOR),
                              FALSE,
                              Adapter->RxRing,
                              Adapter->RxRingAddress);
    }
    if (Adapter->TxRing != NULL)
    {
        NdisMFreeSharedMemory(Adapter->MiniportHandle,
                              IGC_TX_COUNT * sizeof(IGC_DESCRIPTOR),
                              FALSE,
                              Adapter->TxRing,
                              Adapter->TxRingAddress);
    }
}

/* TRANSMIT *******************************************************************/

/* Copies a frame and returns its length, or 0 if it can't be sent */
static ULONG
IgcCopyFrame(
    _In_ PNET_BUFFER NetBuffer,
    _Out_writes_(IGC_BUFFER_SIZE) PUCHAR Data)
{
    PMDL Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
    ULONG Offset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    ULONG Length = NET_BUFFER_DATA_LENGTH(NetBuffer);
    ULONG Copied, Part;
    PUCHAR Source;

    if (Length < IGC_HEADER_SIZE || Length > IGC_MTU + IGC_HEADER_SIZE + IGC_VLAN_SIZE)
        return 0;

    for (Copied = 0; Copied < Length; Copied += Part, Mdl = Mdl->Next, Offset = 0)
    {
        if (Mdl == NULL)
            return 0;
        Part = min(MmGetMdlByteCount(Mdl) - Offset, Length - Copied);
        if (Part == 0)
            continue;
        Source = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
        if (Source == NULL)
            return 0;
        RtlCopyMemory(Data + Copied, Source + Offset, Part);
    }

    /* Do not leave it to the device, which refuses the very short ones */
    if (Length < IGC_MIN_FRAME)
    {
        RtlZeroMemory(Data + Length, IGC_MIN_FRAME - Length);
        Length = IGC_MIN_FRAME;
    }
    return Length;
}

/* One NET_BUFFER of the list is done. Moves the list to Done after its last one. */
static VOID
IgcCompleteNetBuffer(
    _In_ PNET_BUFFER_LIST Nbl,
    _Inout_ PIGC_NBL_QUEUE Done)
{
    ASSERT(IGC_NBL_LEFT(Nbl) != 0);
    if (--IGC_NBL_LEFT(Nbl) == 0)
        IgcQueueNbl(Done, Nbl);
}

/* Gives waiting frames to the device while there is room. Called with TxLock held. */
static VOID
IgcTransmitPending(
    _In_ PIGC_ADAPTER Adapter,
    _Inout_ PIGC_NBL_QUEUE Done)
{
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER NetBuffer;
    PIGC_DESCRIPTOR Descriptor;
    PIGC_BUFFER Buffer;
    ULONG Length, Kind;
    BOOLEAN Kick = FALSE;

    /* A full ring would look like an empty one to the device */
    while ((Nbl = Adapter->TxPending.Head) != NULL && Adapter->TxUsed < IGC_TX_COUNT - 1)
    {
        /* Take it off the queue with its last frame: it can be completed then */
        NetBuffer = IGC_NBL_NEXT(Nbl);
        IGC_NBL_NEXT(Nbl) = NET_BUFFER_NEXT_NB(NetBuffer);
        if (IGC_NBL_NEXT(Nbl) == NULL)
            Adapter->TxPending.Head = NET_BUFFER_LIST_NEXT_NBL(Nbl);

        Buffer = &Adapter->TxBuffers[Adapter->TxHead];
        Length = IgcCopyFrame(NetBuffer, Buffer->Data);
        if (Length == 0)
        {
            NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_INVALID_PACKET;
            Adapter->TxErrors++;
            IgcCompleteNetBuffer(Nbl, Done);
            continue;
        }

        Kind = IgcFrameKind(Buffer->Data);
        Adapter->TxFrames[Kind]++;
        Adapter->TxBytes[Kind] += Length;

        KeFlushIoBuffers(Buffer->Mdl, FALSE, TRUE);
        Buffer->NetBufferList = Nbl;
        Buffer->Length = Length;

        Descriptor = &Adapter->TxRing[Adapter->TxHead];
        Descriptor->Address = Buffer->Address.QuadPart;
        Descriptor->CommandLength = IGC_TXD_COMMAND | Length;
        Descriptor->Status = Length << IGC_TXD_PAYLOAD_SHIFT;

        Adapter->TxHead = (Adapter->TxHead + 1) % IGC_TX_COUNT;
        Adapter->TxUsed++;
        Kick = TRUE;
    }

    if (Kick)
    {
        KeMemoryBarrier();
        IgcWrite(&Adapter->Hw, IGC_TDT(0), Adapter->TxHead);
    }
}

/* Takes back the descriptors that the device is done with. Called with TxLock held. */
static VOID
IgcReclaimTransmits(
    _In_ PIGC_ADAPTER Adapter,
    _Inout_ PIGC_NBL_QUEUE Done)
{
    PIGC_BUFFER Buffer;

    while (Adapter->TxUsed != 0 &&
           (*(volatile ULONG *)&Adapter->TxRing[Adapter->TxTail].Status & IGC_TXD_STATUS_DONE))
    {
        Buffer = &Adapter->TxBuffers[Adapter->TxTail];
        IgcCompleteNetBuffer(Buffer->NetBufferList, Done);
        Buffer->NetBufferList = NULL;
        Adapter->TxTail = (Adapter->TxTail + 1) % IGC_TX_COUNT;
        Adapter->TxUsed--;
    }
}

/**
 * @brief
 * Gives all frames back that are not sent yet. The device must not use the ring
 * anymore.
 */
VOID
IgcFlushTransmits(
    _In_ PIGC_ADAPTER Adapter,
    _In_ NDIS_STATUS Status)
{
    IGC_NBL_QUEUE Done = { NULL, NULL };
    PNET_BUFFER_LIST Nbl;
    PIGC_BUFFER Buffer;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    ASSERT(!Adapter->Ready);
    while (Adapter->TxUsed != 0)
    {
        Buffer = &Adapter->TxBuffers[Adapter->TxTail];
        NET_BUFFER_LIST_STATUS(Buffer->NetBufferList) = Status;
        Adapter->TxErrors++;
        IgcCompleteNetBuffer(Buffer->NetBufferList, &Done);
        Buffer->NetBufferList = NULL;
        Adapter->TxTail = (Adapter->TxTail + 1) % IGC_TX_COUNT;
        Adapter->TxUsed--;
    }
    while ((Nbl = Adapter->TxPending.Head) != NULL)
    {
        /* Those of its frames that were in the ring are counted off already */
        Adapter->TxPending.Head = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_STATUS(Nbl) = Status;
        IGC_NBL_LEFT(Nbl) = 0;
        IgcQueueNbl(&Done, Nbl);
    }
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);

    if (Done.Head != NULL)
        NdisMSendNetBufferListsComplete(Adapter->MiniportHandle, Done.Head, 0);
}

VOID NTAPI
IgcSendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PIGC_ADAPTER Adapter = MiniportAdapterContext;
    IGC_NBL_QUEUE Done = { NULL, NULL };
    PNET_BUFFER_LIST Nbl, Next;
    PNET_BUFFER NetBuffer;
    NDIS_STATUS Refused = NDIS_STATUS_SUCCESS;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(PortNumber);

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    if (!Adapter->Running)
        Refused = NDIS_STATUS_PAUSED;
    else if (!Adapter->Ready)
        Refused = NDIS_STATUS_RESET_IN_PROGRESS;
    else if (!Adapter->Hw.LinkUp)
        Refused = NDIS_STATUS_MEDIA_DISCONNECTED;

    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_STATUS(Nbl) = Refused;
        if (Refused != NDIS_STATUS_SUCCESS)
        {
            IgcQueueNbl(&Done, Nbl);
            continue;
        }

        IGC_NBL_LEFT(Nbl) = 0;
        IGC_NBL_NEXT(Nbl) = NET_BUFFER_LIST_FIRST_NB(Nbl);
        for (NetBuffer = IGC_NBL_NEXT(Nbl); NetBuffer; NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
            IGC_NBL_LEFT(Nbl)++;
        ASSERT(IGC_NBL_LEFT(Nbl) != 0);
        IgcQueueNbl(&Adapter->TxPending, Nbl);
    }

    if (Refused == NDIS_STATUS_SUCCESS)
        IgcTransmitPending(Adapter, &Done);
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);

    if (Done.Head != NULL)
    {
        NdisMSendNetBufferListsComplete(Adapter->MiniportHandle,
                                        Done.Head,
                                        NDIS_TEST_SEND_AT_DISPATCH_LEVEL(SendFlags) ?
                                            NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
    }
}

VOID NTAPI
IgcCancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
    /* The device sends what is queued soon, or IgcFlushTransmits completes it */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(CancelId);
}

/* RECEIVE ********************************************************************/

/* Lets the device write into the buffer of a descriptor */
static VOID
IgcArmDescriptor(
    _In_ PIGC_ADAPTER Adapter,
    _In_ ULONG Index)
{
    PIGC_DESCRIPTOR Descriptor = &Adapter->RxRing[Index];

    Descriptor->CommandLength = 0;
    Descriptor->Status = 0;
    Descriptor->Address = Adapter->RxSlots[Index]->Address.QuadPart;
}

/* Hands up to Budget received frames to NDIS. Returns TRUE if there may be more. */
static BOOLEAN
IgcReceive(
    _In_ PIGC_ADAPTER Adapter,
    _In_ ULONG Budget)
{
    IGC_NBL_QUEUE Received = { NULL, NULL };
    PIGC_DESCRIPTOR Descriptor;
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER NetBuffer;
    PIGC_BUFFER Buffer;
    ULONG Status, Length, Kind, Count = 0, Done = 0;

    KeAcquireSpinLockAtDpcLevel(&Adapter->RxLock);
    while (Adapter->Ready && Done < Budget)
    {
        Descriptor = &Adapter->RxRing[Adapter->RxNext];
        Status = *(volatile ULONG *)&Descriptor->CommandLength;
        if (!(Status & IGC_RXD_STATUS_DONE))
            break;

        /* The rest of the descriptor is only valid after that */
        KeMemoryBarrier();
        Length = Descriptor->Status & 0xFFFF;
        Buffer = Adapter->RxSlots[Adapter->RxNext];
        Done++;

        if (!(Status & IGC_RXD_STATUS_END) || (Status & IGC_RXD_ERROR_RXE) ||
            Length < IGC_HEADER_SIZE || Length > IGC_BUFFER_SIZE)
        {
            Adapter->RxErrors++;
        }
        else if (Adapter->PacketFilter == 0)
        {
            /* Nobody wants it */
        }
        else if (Adapter->RxFree == NULL)
        {
            /* The protocols have all others: drop it, to keep the ring full */
            Adapter->RxNoBuffer++;
        }
        else
        {
            Adapter->RxSlots[Adapter->RxNext] = Adapter->RxFree;
            Adapter->RxFree = Adapter->RxFree->Next;
            Adapter->RxIndicated++;

            KeFlushIoBuffers(Buffer->Mdl, TRUE, TRUE);
            Kind = IgcFrameKind(Buffer->Data);
            Adapter->RxFrames[Kind]++;
            Adapter->RxBytes[Kind] += Length;

            Nbl = Buffer->NetBufferList;
            NetBuffer = NET_BUFFER_LIST_FIRST_NB(Nbl);
            NET_BUFFER_CURRENT_MDL(NetBuffer) = Buffer->Mdl;
            NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer) = 0;
            NET_BUFFER_DATA_OFFSET(NetBuffer) = 0;
            NET_BUFFER_DATA_LENGTH(NetBuffer) = Length;
            NdisAdjustMdlLength(Buffer->Mdl, Length);
            RtlZeroMemory(Nbl->NetBufferListInfo, sizeof(Nbl->NetBufferListInfo));
            NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS;
            IgcQueueNbl(&Received, Nbl);
            Count++;
        }

        IgcArmDescriptor(Adapter, Adapter->RxNext);
        Adapter->RxNext = (Adapter->RxNext + 1) % IGC_RX_COUNT;
    }

    if (Done != 0)
    {
        /* One descriptor stays with us: head and tail are only equal in an empty ring */
        KeMemoryBarrier();
        IgcWrite(&Adapter->Hw, IGC_RDT(0), (Adapter->RxNext + IGC_RX_COUNT - 1) % IGC_RX_COUNT);
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->RxLock);

    if (Received.Head != NULL)
    {
        NdisMIndicateReceiveNetBufferLists(Adapter->MiniportHandle,
                                           Received.Head,
                                           NDIS_DEFAULT_PORT_NUMBER,
                                           Count,
                                           NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL);
    }
    return Done == Budget;
}

VOID NTAPI
IgcReturnNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReturnFlags)
{
    PIGC_ADAPTER Adapter = MiniportAdapterContext;
    PNET_BUFFER_LIST Nbl, Next;
    PIGC_BUFFER Buffer;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(ReturnFlags);

    KeAcquireSpinLock(&Adapter->RxLock, &OldIrql);
    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;

        Buffer = NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0];
        NdisAdjustMdlLength(Buffer->Mdl, IGC_BUFFER_SIZE);
        Buffer->Next = Adapter->RxFree;
        Adapter->RxFree = Buffer;
        ASSERT(Adapter->RxIndicated != 0);
        Adapter->RxIndicated--;
    }
    KeReleaseSpinLock(&Adapter->RxLock, OldIrql);
}

/* BOTH ***********************************************************************/

/**
 * @brief
 * The work of the interrupt's DPC: completes what was sent, sends what waited, and
 * hands received frames to NDIS. The interrupt is masked until the end of it.
 */
VOID
IgcProcessQueues(
    _In_ PIGC_ADAPTER Adapter)
{
    IGC_NBL_QUEUE Done = { NULL, NULL };
    BOOLEAN More;

    KeAcquireSpinLockAtDpcLevel(&Adapter->TxLock);
    if (Adapter->Ready)
    {
        IgcReclaimTransmits(Adapter, &Done);
        IgcTransmitPending(Adapter, &Done);
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->TxLock);

    if (Done.Head != NULL)
    {
        NdisMSendNetBufferListsComplete(Adapter->MiniportHandle,
                                        Done.Head,
                                        NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL);
    }

    More = IgcReceive(Adapter, IGC_RX_BUDGET);

    /* IgcStartDevice does it otherwise */
    KeAcquireSpinLockAtDpcLevel(&Adapter->RxLock);
    if (Adapter->Ready)
    {
        IgcHwUnmaskQueues(&Adapter->Hw);
        if (More)
            IgcHwTriggerInterrupt(&Adapter->Hw);
    }
    KeReleaseSpinLockFromDpcLevel(&Adapter->RxLock);
}

/* Applies what the protocols want to receive. Called with RxLock held. */
VOID
IgcSetFilter(
    _In_ PIGC_ADAPTER Adapter)
{
    ULONG Filter = Adapter->PacketFilter;

    IgcHwSetFilter(&Adapter->Hw,
                   (Filter & NDIS_PACKET_TYPE_PROMISCUOUS) != 0,
                   (Filter & NDIS_PACKET_TYPE_ALL_MULTICAST) != 0,
                   (Filter & NDIS_PACKET_TYPE_BROADCAST) != 0,
                   Adapter->MulticastList[0],
                   (Filter & NDIS_PACKET_TYPE_MULTICAST) ? Adapter->MulticastCount : 0);
}

/* Keeps the DPC and senders away from the rings and the hardware */
VOID
IgcStopDataPath(
    _In_ PIGC_ADAPTER Adapter)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&Adapter->RxLock);
    Adapter->Ready = FALSE;
    KeReleaseSpinLockFromDpcLevel(&Adapter->RxLock);
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);
}

/**
 * @brief
 * Resets the device and starts it with empty rings. Frames that were being sent are
 * given back. Called with HwMutex held, at PASSIVE_LEVEL.
 */
VOID
IgcStartDevice(
    _In_ PIGC_ADAPTER Adapter)
{
    KIRQL OldIrql;
    ULONG i;

    IgcStopDataPath(Adapter);
    IgcHwStop(&Adapter->Hw);
    IgcFlushTransmits(Adapter, NDIS_STATUS_RESET_IN_PROGRESS);

    /* While the adapter is not ready, nobody else uses these */
    Adapter->TxHead = 0;
    Adapter->TxTail = 0;
    Adapter->RxNext = 0;
    RtlZeroMemory(Adapter->TxRing, IGC_TX_COUNT * sizeof(IGC_DESCRIPTOR));
    for (i = 0; i < IGC_RX_COUNT; i++)
        IgcArmDescriptor(Adapter, i);
    KeMemoryBarrier();

    IgcHwStart(&Adapter->Hw);

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&Adapter->RxLock);
    Adapter->StuckTicks = 0;
    Adapter->Ready = TRUE;
    IgcSetFilter(Adapter);
    IgcHwEnableInterrupts(&Adapter->Hw);
    KeReleaseSpinLockFromDpcLevel(&Adapter->RxLock);
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);
}
