/*
 * PROJECT:     ReactOS Intel PRO/1000 Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     NDIS 6.x NET_BUFFER_LIST receive path
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF (arif.ing@outlook.com)
 *              Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * A received frame is handed to NDIS in the buffer the device wrote it to, and
 * a free buffer takes its place in the ring.
 */

#include "e1000.h"

/* Lets the device write into the buffer of a descriptor */
static VOID
E1000ArmDescriptor(
    _In_ PE1000_RX_QUEUE RxQueue,
    _In_ ULONG Index)
{
    volatile E1000_RECEIVE_DESCRIPTOR *Descriptor = &RxQueue->Descriptors[Index];

    Descriptor->Address = RxQueue->Slots[Index]->PhysicalAddress.QuadPart;
    Descriptor->Length = 0;
    Descriptor->Checksum = 0;
    Descriptor->Errors = 0;
    Descriptor->Special = 0;
    Descriptor->Status = 0;
}

/**
 * @brief
 * Gives all descriptors to the device. The receiver must be off.
 */
VOID
E1000StartRxQueue(
    _In_ PE1000_RX_QUEUE RxQueue)
{
    PE1000_ADAPTER Adapter = RxQueue->Adapter;
    ULONG i;

    NdisAcquireSpinLock(&RxQueue->Lock);
    for (i = 0; i < RxQueue->Count; i++)
        E1000ArmDescriptor(RxQueue, i);
    RxQueue->Head = 0;

    E1000_WRITE_REG(Adapter, E1000_REG_RDBAL, RxQueue->DescriptorsPa.LowPart);
    E1000_WRITE_REG(Adapter, E1000_REG_RDBAH, RxQueue->DescriptorsPa.HighPart);
    E1000_WRITE_REG(Adapter, E1000_REG_RDLEN, sizeof(E1000_RECEIVE_DESCRIPTOR) * RxQueue->Count);
    E1000_WRITE_REG(Adapter, E1000_REG_RDH, 0);
    /* One descriptor stays with us: head and tail are only equal in an empty ring */
    E1000_WRITE_REG(Adapter, E1000_REG_RDT, RxQueue->Count - 1);
    NdisReleaseSpinLock(&RxQueue->Lock);
}

NDIS_STATUS
E1000InitializeRxQueue(
    _In_ PE1000_ADAPTER Adapter,
    _In_ ULONG QueueIndex)
{
    PE1000_RX_QUEUE RxQueue;
    PE1000_RX_BUFFER Buffer;
    PE1000_BLOCK Block;
    ULONG i, Offset;

    /* One queue is used, see E1000_MAX_RX_QUEUES */
    ASSERT(QueueIndex == 0);

    RxQueue = &Adapter->RxQueues[QueueIndex];
    NdisZeroMemory(RxQueue, sizeof(*RxQueue));
    RxQueue->Adapter = Adapter;
    RxQueue->QueueIndex = QueueIndex;
    RxQueue->Count = E1000_NUM_RX_DESC;
    NdisAllocateSpinLock(&RxQueue->Lock);

    NdisMAllocateSharedMemory(Adapter->MiniportAdapterHandle,
                              sizeof(E1000_RECEIVE_DESCRIPTOR) * RxQueue->Count,
                              FALSE,
                              (PVOID *)&RxQueue->Descriptors,
                              &RxQueue->DescriptorsPa);
    if (RxQueue->Descriptors == NULL)
        goto Failure;

    for (i = 0; i < E1000_RX_BLOCKS; i++)
    {
        NdisMAllocateSharedMemory(Adapter->MiniportAdapterHandle,
                                  E1000_BLOCK_SIZE,
                                  TRUE,
                                  &RxQueue->Blocks[i].VirtualAddress,
                                  &RxQueue->Blocks[i].PhysicalAddress);
        if (RxQueue->Blocks[i].VirtualAddress == NULL)
            goto Failure;
    }

    for (i = 0; i < E1000_NUM_RX_BUFFERS; i++)
    {
        Buffer = &RxQueue->Buffers[i];
        Block = &RxQueue->Blocks[i / E1000_BLOCK_BUFFERS];
        Offset = (i % E1000_BLOCK_BUFFERS) * E1000_BUFFER_SIZE;
        Buffer->PhysicalAddress.QuadPart = Block->PhysicalAddress.QuadPart + Offset;

        Buffer->Mdl = NdisAllocateMdl(Adapter->MiniportAdapterHandle,
                                      (PUCHAR)Block->VirtualAddress + Offset,
                                      E1000_BUFFER_SIZE);
        if (Buffer->Mdl == NULL)
            goto Failure;
        Buffer->NetBufferList = NdisAllocateNetBufferAndNetBufferList(Adapter->RxNblPool,
                                                                      0,
                                                                      0,
                                                                      Buffer->Mdl,
                                                                      0,
                                                                      0);
        if (Buffer->NetBufferList == NULL)
            goto Failure;
        Buffer->NetBufferList->SourceHandle = Adapter->MiniportAdapterHandle;
        NET_BUFFER_LIST_MINIPORT_RESERVED(Buffer->NetBufferList)[0] = Buffer;

        if (i < RxQueue->Count)
        {
            RxQueue->Slots[i] = Buffer;
        }
        else
        {
            Buffer->Next = RxQueue->FreeBuffers;
            RxQueue->FreeBuffers = Buffer;
        }
    }

    E1000StartRxQueue(RxQueue);
    return NDIS_STATUS_SUCCESS;

Failure:
    DPRINT1("E1000: No memory for RX queue %lu\n", QueueIndex);
    E1000FreeRxQueue(RxQueue);
    return NDIS_STATUS_RESOURCES;
}

VOID
E1000FreeRxQueue(
    _In_ PE1000_RX_QUEUE RxQueue)
{
    PE1000_ADAPTER Adapter = RxQueue->Adapter;
    ULONG i;

    if (Adapter == NULL)
        return;

    ASSERT(RxQueue->Indicated == 0);

    for (i = 0; i < E1000_NUM_RX_BUFFERS; i++)
    {
        if (RxQueue->Buffers[i].NetBufferList != NULL)
            NdisFreeNetBufferList(RxQueue->Buffers[i].NetBufferList);
        if (RxQueue->Buffers[i].Mdl != NULL)
            NdisFreeMdl(RxQueue->Buffers[i].Mdl);
    }
    for (i = 0; i < E1000_RX_BLOCKS; i++)
    {
        if (RxQueue->Blocks[i].VirtualAddress != NULL)
        {
            NdisMFreeSharedMemory(Adapter->MiniportAdapterHandle,
                                  E1000_BLOCK_SIZE,
                                  TRUE,
                                  RxQueue->Blocks[i].VirtualAddress,
                                  RxQueue->Blocks[i].PhysicalAddress);
        }
    }
    if (RxQueue->Descriptors != NULL)
    {
        NdisMFreeSharedMemory(Adapter->MiniportAdapterHandle,
                              sizeof(E1000_RECEIVE_DESCRIPTOR) * RxQueue->Count,
                              FALSE,
                              (PVOID)RxQueue->Descriptors,
                              RxQueue->DescriptorsPa);
    }
    NdisFreeSpinLock(&RxQueue->Lock);
    NdisZeroMemory(RxQueue, sizeof(*RxQueue));
}

/* What the device found out about the checksums of a frame */
static PVOID
E1000GetChecksumInfo(
    _In_ UCHAR Status,
    _In_ UCHAR Errors)
{
    NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Info;

    Info.Value = NULL;
    if (Status & E1000_RDESC_STATUS_IXSM)
        return Info.Value;

    if (Status & E1000_RXDESC_STAT_IPCS)
    {
        if (Errors & E1000_RXDESC_ERR_IPE)
            Info.Receive.IpChecksumFailed = 1;
        else
            Info.Receive.IpChecksumSucceeded = 1;
    }
    if (Status & E1000_RXDESC_STAT_TCPCS)
    {
        if (Errors & E1000_RXDESC_ERR_TCPE)
            Info.Receive.TcpChecksumFailed = 1;
        else
            Info.Receive.TcpChecksumSucceeded = 1;
    }
    return Info.Value;
}

/**
 * @brief
 * Hands up to Budget received frames to NDIS. For the DPC.
 *
 * @return
 * The number of descriptors that were used. There may be more if that is Budget.
 */
ULONG
E1000IndicateReceive(
    _In_ PE1000_RX_QUEUE RxQueue,
    _In_ ULONG Budget)
{
    PE1000_ADAPTER Adapter = RxQueue->Adapter;
    volatile E1000_RECEIVE_DESCRIPTOR *Descriptor;
    PNET_BUFFER_LIST First = NULL, Last = NULL, Nbl;
    PNET_BUFFER NetBuffer;
    PE1000_RX_BUFFER Buffer;
    ULONG Length, Count = 0, Done = 0;
    UCHAR Status, Errors;

    NdisDprAcquireSpinLock(&RxQueue->Lock);
    while (Done < Budget && E1000IsAdapterStarted(Adapter) &&
           !E1000IsAdapterPaused(Adapter) && !E1000IsAdapterResetting(Adapter))
    {
        Descriptor = &RxQueue->Descriptors[RxQueue->Head];
        Status = Descriptor->Status;
        if (!(Status & E1000_RXDESC_STAT_DD))
            break;

        /* The rest of the descriptor is only valid after that */
        KeMemoryBarrier();
        Length = Descriptor->Length;
        Errors = Descriptor->Errors;
        Buffer = RxQueue->Slots[RxQueue->Head];
        Done++;

        if (!(Status & E1000_RXDESC_STAT_EOP) ||
            (Errors & (E1000_RXDESC_ERR_CE | E1000_RXDESC_ERR_SE | E1000_RXDESC_ERR_SEQ |
                       E1000_RXDESC_ERR_CXE | E1000_RXDESC_ERR_RXE)) ||
            Length < E1000_HEADER_SIZE || Length > E1000_BUFFER_SIZE)
        {
            Adapter->Statistics.RxErrors++;
        }
        else if (RxQueue->FreeBuffers == NULL)
        {
            /* The protocols have all others: drop it, to keep the ring full */
            Adapter->Statistics.RxNoBuffer++;
        }
        else
        {
            RxQueue->Slots[RxQueue->Head] = RxQueue->FreeBuffers;
            RxQueue->FreeBuffers = RxQueue->FreeBuffers->Next;
            RxQueue->Indicated++;
            Adapter->Statistics.RxPackets++;
            Adapter->Statistics.RxBytes += Length;

            Nbl = Buffer->NetBufferList;
            NetBuffer = NET_BUFFER_LIST_FIRST_NB(Nbl);
            NET_BUFFER_CURRENT_MDL(NetBuffer) = Buffer->Mdl;
            NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer) = 0;
            NET_BUFFER_DATA_OFFSET(NetBuffer) = 0;
            NET_BUFFER_DATA_LENGTH(NetBuffer) = Length;
            NdisAdjustMdlLength(Buffer->Mdl, Length);
            NdisZeroMemory(Nbl->NetBufferListInfo, sizeof(Nbl->NetBufferListInfo));
            NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo) =
                E1000GetChecksumInfo(Status, Errors);
            NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS;
            NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;
            if (First == NULL)
                First = Nbl;
            else
                NET_BUFFER_LIST_NEXT_NBL(Last) = Nbl;
            Last = Nbl;
            Count++;
        }

        E1000ArmDescriptor(RxQueue, RxQueue->Head);
        RxQueue->Head = (RxQueue->Head + 1) % RxQueue->Count;
    }

    if (Done != 0)
    {
        /* The device must see the descriptors first */
        KeMemoryBarrier();
        E1000_WRITE_REG(Adapter,
                        E1000_REG_RDT,
                        (RxQueue->Head + RxQueue->Count - 1) % RxQueue->Count);
    }
    NdisDprReleaseSpinLock(&RxQueue->Lock);

    if (First != NULL)
    {
        NdisMIndicateReceiveNetBufferLists(Adapter->MiniportAdapterHandle,
                                           First,
                                           NDIS_DEFAULT_PORT_NUMBER,
                                           Count,
                                           NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL);
    }
    return Done;
}

VOID
NTAPI
E1000ReturnNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReturnFlags)
{
    PE1000_ADAPTER Adapter = MiniportAdapterContext;
    PE1000_RX_QUEUE RxQueue = &Adapter->RxQueues[0];
    PNET_BUFFER_LIST Nbl, Next;
    PE1000_RX_BUFFER Buffer;

    UNREFERENCED_PARAMETER(ReturnFlags);

    NdisAcquireSpinLock(&RxQueue->Lock);
    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;

        Buffer = NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0];
        NdisAdjustMdlLength(Buffer->Mdl, E1000_BUFFER_SIZE);
        Buffer->Next = RxQueue->FreeBuffers;
        RxQueue->FreeBuffers = Buffer;
        ASSERT(RxQueue->Indicated != 0);
        RxQueue->Indicated--;
    }
    NdisReleaseSpinLock(&RxQueue->Lock);
}

/* The protocols have returned all buffers */
BOOLEAN
E1000IsRxQueueIdle(
    _In_ PE1000_RX_QUEUE RxQueue)
{
    BOOLEAN Idle;

    NdisAcquireSpinLock(&RxQueue->Lock);
    Idle = (RxQueue->Indicated == 0);
    NdisReleaseSpinLock(&RxQueue->Lock);
    return Idle;
}
