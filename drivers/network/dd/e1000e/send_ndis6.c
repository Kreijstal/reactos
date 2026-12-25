/*
 * PROJECT:     ReactOS Intel PRO/1000 Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     NDIS 6.x NET_BUFFER_LIST transmit path
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF (arif.ing@outlook.com)
 *              Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * Frames are copied into buffers of the driver, so a NET_BUFFER_LIST is complete
 * when its last frame is in the ring. The lists that find no room there wait.
 */

#include "e1000.h"

/* The NET_BUFFER_LISTs that are to be completed after the lock is released */
typedef struct _E1000_NBL_LIST
{
    PNET_BUFFER_LIST Head;
    PNET_BUFFER_LIST Tail;
} E1000_NBL_LIST, *PE1000_NBL_LIST;

static VOID
E1000AppendNbl(
    _Inout_ PE1000_NBL_LIST List,
    _In_ PNET_BUFFER_LIST Nbl)
{
    NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;
    if (List->Head == NULL)
        List->Head = Nbl;
    else
        NET_BUFFER_LIST_NEXT_NBL(List->Tail) = Nbl;
    List->Tail = Nbl;
}

/**
 * @brief
 * Makes the ring empty and tells the device about it. The transmitter must be off.
 */
VOID
E1000StartTxQueue(
    _In_ PE1000_TX_QUEUE TxQueue)
{
    PE1000_ADAPTER Adapter = TxQueue->Adapter;
    ULONG Size = sizeof(E1000_TRANSMIT_DESCRIPTOR) * TxQueue->Count;

    NdisAcquireSpinLock(&TxQueue->Lock);
    NdisZeroMemory((PVOID)TxQueue->Descriptors, Size);
    TxQueue->Head = 0;
    TxQueue->Tail = 0;
    /* A full ring would look like an empty one */
    TxQueue->Available = TxQueue->Count - 1;

    E1000_WRITE_REG(Adapter, E1000_REG_TDBAL, TxQueue->DescriptorsPa.LowPart);
    E1000_WRITE_REG(Adapter, E1000_REG_TDBAH, TxQueue->DescriptorsPa.HighPart);
    E1000_WRITE_REG(Adapter, E1000_REG_TDLEN, Size);
    E1000_WRITE_REG(Adapter, E1000_REG_TDH, 0);
    E1000_WRITE_REG(Adapter, E1000_REG_TDT, 0);
    NdisReleaseSpinLock(&TxQueue->Lock);
}

NDIS_STATUS
E1000InitializeTxQueue(
    _In_ PE1000_ADAPTER Adapter,
    _In_ ULONG QueueIndex)
{
    PE1000_TX_QUEUE TxQueue;
    ULONG i;

    /* One queue is used, see E1000_MAX_TX_QUEUES */
    ASSERT(QueueIndex == 0);

    TxQueue = &Adapter->TxQueues[QueueIndex];
    NdisZeroMemory(TxQueue, sizeof(*TxQueue));
    TxQueue->Adapter = Adapter;
    TxQueue->QueueIndex = QueueIndex;
    TxQueue->Count = E1000_NUM_TX_DESC;
    NdisAllocateSpinLock(&TxQueue->Lock);

    NdisMAllocateSharedMemory(Adapter->MiniportAdapterHandle,
                              sizeof(E1000_TRANSMIT_DESCRIPTOR) * TxQueue->Count,
                              FALSE,
                              (PVOID *)&TxQueue->Descriptors,
                              &TxQueue->DescriptorsPa);
    if (TxQueue->Descriptors == NULL)
        goto Failure;

    for (i = 0; i < E1000_TX_BLOCKS; i++)
    {
        NdisMAllocateSharedMemory(Adapter->MiniportAdapterHandle,
                                  E1000_BLOCK_SIZE,
                                  TRUE,
                                  &TxQueue->Blocks[i].VirtualAddress,
                                  &TxQueue->Blocks[i].PhysicalAddress);
        if (TxQueue->Blocks[i].VirtualAddress == NULL)
            goto Failure;
    }

    E1000StartTxQueue(TxQueue);
    return NDIS_STATUS_SUCCESS;

Failure:
    DPRINT1("E1000: No memory for TX queue %lu\n", QueueIndex);
    E1000FreeTxQueue(TxQueue);
    return NDIS_STATUS_RESOURCES;
}

VOID
E1000FreeTxQueue(
    _In_ PE1000_TX_QUEUE TxQueue)
{
    PE1000_ADAPTER Adapter = TxQueue->Adapter;
    ULONG i;

    if (Adapter == NULL)
        return;

    E1000FlushTxQueue(TxQueue, NDIS_STATUS_PAUSED);

    for (i = 0; i < E1000_TX_BLOCKS; i++)
    {
        if (TxQueue->Blocks[i].VirtualAddress != NULL)
        {
            NdisMFreeSharedMemory(Adapter->MiniportAdapterHandle,
                                  E1000_BLOCK_SIZE,
                                  TRUE,
                                  TxQueue->Blocks[i].VirtualAddress,
                                  TxQueue->Blocks[i].PhysicalAddress);
        }
    }
    if (TxQueue->Descriptors != NULL)
    {
        NdisMFreeSharedMemory(Adapter->MiniportAdapterHandle,
                              sizeof(E1000_TRANSMIT_DESCRIPTOR) * TxQueue->Count,
                              FALSE,
                              (PVOID)TxQueue->Descriptors,
                              TxQueue->DescriptorsPa);
    }
    NdisFreeSpinLock(&TxQueue->Lock);
    NdisZeroMemory(TxQueue, sizeof(*TxQueue));
}

/* CHECKSUMS ******************************************************************/

static USHORT
E1000GetWord(
    _In_reads_(2) const UCHAR *Data)
{
    return (USHORT)((Data[0] << 8) | Data[1]);
}

static USHORT
E1000Checksum(
    _In_reads_(Length) const UCHAR *Data,
    _In_ ULONG Length)
{
    ULONG Sum = 0, i;

    for (i = 0; i + 1 < Length; i += 2)
        Sum += E1000GetWord(Data + i);
    if (Length & 1)
        Sum += Data[Length - 1] << 8;
    while (Sum >> 16)
        Sum = (Sum & 0xFFFF) + (Sum >> 16);
    return (USHORT)~Sum;
}

static VOID
E1000PutChecksum(
    _Out_writes_(2) PUCHAR Field,
    _In_ USHORT Checksum)
{
    Field[0] = (UCHAR)(Checksum >> 8);
    Field[1] = (UCHAR)Checksum;
}

/*
 * Does the checksums a protocol asked for. The frame was just copied and is short,
 * and not all of these devices can do the ones of the IP header and of TCP or UDP
 * with one descriptor of the simple kind. For TCP and UDP the protocol has put the
 * sum of the pseudo header into the field.
 */
static VOID
E1000InsertChecksums(
    _Inout_updates_(Length) PUCHAR Frame,
    _In_ ULONG Length,
    _In_ NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Info)
{
    ULONG Offset = ETH_LENGTH_OF_ADDRESS * 2;
    ULONG HeaderLength, PacketLength, Field;
    PUCHAR Packet;
    USHORT Type, Checksum;
    UCHAR Protocol;

    Type = E1000GetWord(Frame + Offset);
    if (Type == 0x8100 && Length >= Offset + 6)
    {
        Offset += 4;
        Type = E1000GetWord(Frame + Offset);
    }
    Offset += 2;
    Packet = Frame + Offset;
    Length -= Offset;

    if (Type == 0x0800 && Length >= 20)
    {
        HeaderLength = (Packet[0] & 0x0F) * 4;
        PacketLength = E1000GetWord(Packet + 2);
        Protocol = Packet[9];
        if (HeaderLength < 20 || HeaderLength > Length)
            return;
        if (Info.Transmit.IpHeaderChecksum)
        {
            E1000PutChecksum(Packet + 10, 0);
            E1000PutChecksum(Packet + 10, E1000Checksum(Packet, HeaderLength));
        }
    }
    else if (Type == 0x86DD && Length >= 40)
    {
        HeaderLength = 40;
        PacketLength = HeaderLength + E1000GetWord(Packet + 4);
        Protocol = Packet[6];
    }
    else
    {
        return;
    }

    if (Protocol == 6 && Info.Transmit.TcpChecksum)
        Field = 16;
    else if (Protocol == 17 && Info.Transmit.UdpChecksum)
        Field = 6;
    else
        return;

    if (PacketLength > Length || PacketLength < HeaderLength + Field + 2)
        return;

    Checksum = E1000Checksum(Packet + HeaderLength, PacketLength - HeaderLength);
    /* 0 means that there is none in UDP */
    if (Protocol == 17 && Checksum == 0)
        Checksum = 0xFFFF;
    E1000PutChecksum(Packet + HeaderLength + Field, Checksum);
}

/* TRANSMIT *******************************************************************/

/* Copies a frame and returns its length, or 0 if it can't be sent */
static ULONG
E1000CopyFrame(
    _In_ PNET_BUFFER NetBuffer,
    _Out_writes_(E1000_BUFFER_SIZE) PUCHAR Data)
{
    PMDL Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
    ULONG Offset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    ULONG Length = NET_BUFFER_DATA_LENGTH(NetBuffer);
    ULONG Copied, Part;
    PUCHAR Source;

    if (Length < E1000_HEADER_SIZE || Length > E1000_MAX_FRAME_SIZE)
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
        NdisMoveMemory(Data + Copied, Source + Offset, Part);
    }

    if (Length < E1000_MIN_FRAME_SIZE)
    {
        NdisZeroMemory(Data + Length, E1000_MIN_FRAME_SIZE - Length);
        Length = E1000_MIN_FRAME_SIZE;
    }
    return Length;
}

/* Gives waiting frames to the device while there is room. Called with the lock held. */
static VOID
E1000TransmitPending(
    _In_ PE1000_TX_QUEUE TxQueue,
    _Inout_ PE1000_NBL_LIST Done)
{
    PE1000_ADAPTER Adapter = TxQueue->Adapter;
    volatile E1000_TRANSMIT_DESCRIPTOR *Descriptor;
    NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Info;
    PE1000_BLOCK Block;
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER NetBuffer;
    ULONG Length, Offset;
    BOOLEAN Kick = FALSE;

    while ((Nbl = TxQueue->PendingHead) != NULL)
    {
        NetBuffer = TxQueue->PendingBuffer;
        if (NetBuffer == NULL)
        {
            /* That was the last frame of the list */
            TxQueue->PendingHead = NET_BUFFER_LIST_NEXT_NBL(Nbl);
            if (TxQueue->PendingHead != NULL)
                TxQueue->PendingBuffer = NET_BUFFER_LIST_FIRST_NB(TxQueue->PendingHead);
            E1000AppendNbl(Done, Nbl);
            continue;
        }
        if (TxQueue->Available == 0)
            break;
        TxQueue->PendingBuffer = NET_BUFFER_NEXT_NB(NetBuffer);

        Block = &TxQueue->Blocks[TxQueue->Tail / E1000_BLOCK_BUFFERS];
        Offset = (TxQueue->Tail % E1000_BLOCK_BUFFERS) * E1000_BUFFER_SIZE;
        Length = E1000CopyFrame(NetBuffer, (PUCHAR)Block->VirtualAddress + Offset);
        if (Length == 0)
        {
            NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_INVALID_PACKET;
            Adapter->Statistics.TxErrors++;
            continue;
        }

        Info.Value = NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo);
        if (Info.Value != NULL)
            E1000InsertChecksums((PUCHAR)Block->VirtualAddress + Offset, Length, Info);

        /* The time a stuck transmitter is measured from */
        if (TxQueue->Head == TxQueue->Tail)
            KeQuerySystemTime(&TxQueue->LastCompletionTime);

        Descriptor = &TxQueue->Descriptors[TxQueue->Tail];
        Descriptor->Address = Block->PhysicalAddress.QuadPart + Offset;
        Descriptor->Length = (USHORT)Length;
        Descriptor->ChecksumOffset = 0;
        Descriptor->ChecksumStartField = 0;
        Descriptor->Special = 0;
        Descriptor->Status = 0;
        Descriptor->Command = E1000_TXDESC_EOP | E1000_TXDESC_IFCS | E1000_TXDESC_RS;

        TxQueue->Tail = (TxQueue->Tail + 1) % TxQueue->Count;
        TxQueue->Available--;
        Adapter->Statistics.TxPackets++;
        Adapter->Statistics.TxBytes += Length;
        Kick = TRUE;
    }

    if (Kick)
    {
        /* The device must see the descriptors first */
        KeMemoryBarrier();
        E1000_WRITE_REG(Adapter, E1000_REG_TDT, TxQueue->Tail);
    }
}

/* Takes back the descriptors the device is done with. Called with the lock held. */
static ULONG
E1000ReclaimDescriptors(
    _In_ PE1000_TX_QUEUE TxQueue)
{
    ULONG Count = 0;

    while (TxQueue->Head != TxQueue->Tail &&
           (TxQueue->Descriptors[TxQueue->Head].Status & E1000_TXDESC_DD))
    {
        TxQueue->Head = (TxQueue->Head + 1) % TxQueue->Count;
        TxQueue->Available++;
        Count++;
    }
    if (Count != 0)
        KeQuerySystemTime(&TxQueue->LastCompletionTime);
    return Count;
}

/**
 * @brief
 * Makes room for the frames that wait, and sends them. For the DPC.
 *
 * @return
 * The number of frames that the device has sent.
 */
ULONG
E1000ProcessTxCompletions(
    _In_ PE1000_TX_QUEUE TxQueue)
{
    PE1000_ADAPTER Adapter = TxQueue->Adapter;
    E1000_NBL_LIST Done = { NULL, NULL };
    ULONG Count;

    NdisDprAcquireSpinLock(&TxQueue->Lock);
    Count = E1000ReclaimDescriptors(TxQueue);
    if (E1000IsAdapterStarted(Adapter) && !E1000IsAdapterResetting(Adapter))
        E1000TransmitPending(TxQueue, &Done);
    NdisDprReleaseSpinLock(&TxQueue->Lock);

    if (Done.Head != NULL)
    {
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle,
                                        Done.Head,
                                        NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL);
    }
    return Count;
}

/* Gives the lists back that still wait */
VOID
E1000FlushTxQueue(
    _In_ PE1000_TX_QUEUE TxQueue,
    _In_ NDIS_STATUS Status)
{
    PNET_BUFFER_LIST Head, Nbl;

    NdisAcquireSpinLock(&TxQueue->Lock);
    Head = TxQueue->PendingHead;
    TxQueue->PendingHead = NULL;
    TxQueue->PendingBuffer = NULL;
    NdisReleaseSpinLock(&TxQueue->Lock);

    for (Nbl = Head; Nbl != NULL; Nbl = NET_BUFFER_LIST_NEXT_NBL(Nbl))
        NET_BUFFER_LIST_STATUS(Nbl) = Status;
    if (Head != NULL)
        NdisMSendNetBufferListsComplete(TxQueue->Adapter->MiniportAdapterHandle, Head, 0);
}

/* Nothing waits, and the device has sent everything */
BOOLEAN
E1000IsTxQueueIdle(
    _In_ PE1000_TX_QUEUE TxQueue)
{
    BOOLEAN Idle;

    NdisAcquireSpinLock(&TxQueue->Lock);
    E1000ReclaimDescriptors(TxQueue);
    Idle = (TxQueue->Head == TxQueue->Tail && TxQueue->PendingHead == NULL);
    NdisReleaseSpinLock(&TxQueue->Lock);
    return Idle;
}

VOID
NTAPI
E1000SendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PE1000_ADAPTER Adapter = MiniportAdapterContext;
    PE1000_TX_QUEUE TxQueue = &Adapter->TxQueues[0];
    E1000_NBL_LIST Done = { NULL, NULL };
    NDIS_STATUS Refused = NDIS_STATUS_SUCCESS;
    PNET_BUFFER_LIST Nbl, Next;

    UNREFERENCED_PARAMETER(PortNumber);

    NdisAcquireSpinLock(&TxQueue->Lock);
    if (!E1000IsAdapterStarted(Adapter) || E1000IsAdapterPaused(Adapter))
        Refused = NDIS_STATUS_PAUSED;
    else if (E1000IsAdapterResetting(Adapter))
        Refused = NDIS_STATUS_RESET_IN_PROGRESS;
    else if (Adapter->MediaState != MediaConnectStateConnected)
        Refused = NDIS_STATUS_MEDIA_DISCONNECTED;

    for (Nbl = NetBufferList; Nbl != NULL; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_STATUS(Nbl) = Refused;
        if (Refused != NDIS_STATUS_SUCCESS)
        {
            E1000AppendNbl(&Done, Nbl);
            continue;
        }

        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;
        if (TxQueue->PendingHead == NULL)
        {
            TxQueue->PendingHead = Nbl;
            TxQueue->PendingBuffer = NET_BUFFER_LIST_FIRST_NB(Nbl);
        }
        else
        {
            NET_BUFFER_LIST_NEXT_NBL(TxQueue->PendingTail) = Nbl;
        }
        TxQueue->PendingTail = Nbl;
    }

    if (Refused == NDIS_STATUS_SUCCESS)
    {
        E1000ReclaimDescriptors(TxQueue);
        E1000TransmitPending(TxQueue, &Done);
    }
    NdisReleaseSpinLock(&TxQueue->Lock);

    if (Done.Head != NULL)
    {
        NdisMSendNetBufferListsComplete(Adapter->MiniportAdapterHandle,
                                        Done.Head,
                                        NDIS_TEST_SEND_AT_DISPATCH_LEVEL(SendFlags) ?
                                            NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL : 0);
    }
}

VOID
NTAPI
E1000CancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
    /* What waits is sent soon, or E1000FlushTxQueue completes it */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(CancelId);
}
