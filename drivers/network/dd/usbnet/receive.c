/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Receive path: bulk-in transfers to NDIS indications
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * A completed bulk-in transfer goes to the minidriver's RxFixup, which
 * finds the frames in it (an aggregate of descriptors and frames for the
 * chips, an NTB for NCM) and hands each to UsbNetRxFrame(); for ECM the
 * transfer is the frame.  Each frame is copied into one of a fixed set of
 * receive packets, so the bulk-in buffer can go straight back to the
 * device, and indicated to NDIS, which returns the packet through
 * MiniportReturnNetBufferLists.  This is usbnet's skb_return().
 *
 * The chips filter in hardware with what SetRxMode programmed; the same
 * filter is applied here too, because a class device need not filter at
 * all (QEMU's usb-net passes everything its network gives it).
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

#define USBNET_FRAMES_LOGGED 4

NDIS_STATUS
UsbNetInitializeReceive(_In_ PUSBNET_ADAPTER Adapter)
{
    NET_BUFFER_LIST_POOL_PARAMETERS PoolParams;
    ULONG i;

    InitializeSListHead(&Adapter->RxFreeList);
    KeInitializeSpinLock(&Adapter->RxFreeLock);
    KeInitializeEvent(&Adapter->RxReturnedEvent, NotificationEvent, TRUE);

    NdisZeroMemory(&PoolParams, sizeof(PoolParams));
    PoolParams.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    PoolParams.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParams.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    PoolParams.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    PoolParams.fAllocateNetBuffer = TRUE;
    PoolParams.PoolTag = USBNET_TAG;

    Adapter->RxNblPool = NdisAllocateNetBufferListPool(Adapter->MiniportAdapterHandle,
                                                       &PoolParams);
    if (Adapter->RxNblPool == NULL)
        return NDIS_STATUS_RESOURCES;

    for (i = 0; i < USBNET_RX_PACKET_COUNT; ++i)
    {
        PUSBNET_RX_PACKET Packet = &Adapter->RxPackets[i];

        Packet->Buffer = NdisAllocateMemoryWithTagPriority(Adapter->MiniportAdapterHandle,
                                                           USBNET_RX_PACKET_SIZE,
                                                           USBNET_TAG,
                                                           NormalPoolPriority);
        if (Packet->Buffer == NULL)
            return NDIS_STATUS_RESOURCES;

        Packet->Mdl = NdisAllocateMdl(Adapter->MiniportAdapterHandle, Packet->Buffer,
                                      USBNET_RX_PACKET_SIZE);
        if (Packet->Mdl == NULL)
            return NDIS_STATUS_RESOURCES;

        Packet->Nbl = NdisAllocateNetBufferAndNetBufferList(Adapter->RxNblPool, 0, 0,
                                                            Packet->Mdl, 0,
                                                            USBNET_RX_PACKET_SIZE);
        if (Packet->Nbl == NULL)
            return NDIS_STATUS_RESOURCES;

        Packet->Nbl->MiniportReserved[0] = Packet;
        ExInterlockedPushEntrySList(&Adapter->RxFreeList, &Packet->Link,
                                    &Adapter->RxFreeLock);
    }

    return NDIS_STATUS_SUCCESS;
}

VOID
UsbNetFreeReceive(_In_ PUSBNET_ADAPTER Adapter)
{
    LARGE_INTEGER Timeout;
    ULONG i;

    /* Everything indicated must have come back before it is freed. */
    Timeout.QuadPart = -10000LL * 5000;
    if (Adapter->RxIndicated != 0 &&
        KeWaitForSingleObject(&Adapter->RxReturnedEvent, Executive, KernelMode, FALSE,
                              &Timeout) == STATUS_TIMEOUT)
    {
        DPRINT1("usbnet: %ld receive packets still held by NDIS\n", Adapter->RxIndicated);
    }

    for (i = 0; i < USBNET_RX_PACKET_COUNT; ++i)
    {
        PUSBNET_RX_PACKET Packet = &Adapter->RxPackets[i];

        if (Packet->Nbl)
            NdisFreeNetBufferList(Packet->Nbl);
        if (Packet->Mdl)
            NdisFreeMdl(Packet->Mdl);
        if (Packet->Buffer)
            NdisFreeMemory(Packet->Buffer, USBNET_RX_PACKET_SIZE, 0);
        RtlZeroMemory(Packet, sizeof(*Packet));
    }

    if (Adapter->RxNblPool)
        NdisFreeNetBufferListPool(Adapter->RxNblPool);
    Adapter->RxNblPool = NULL;
}

VOID
UsbNetRxError(_In_ PUSBNET_ADAPTER Adapter)
{
    Adapter->RxErrors++;
}

/* Would the packet filter let this frame in? */
static BOOLEAN
UsbNetRxAccept(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(6) const UCHAR *Dest)
{
    ULONG Filter = Adapter->PacketFilter;
    ULONG i;

    if (Filter & NDIS_PACKET_TYPE_PROMISCUOUS)
        return TRUE;

    if (!(Dest[0] & 1))
    {
        Adapter->RxDirected++;
        return (Filter & NDIS_PACKET_TYPE_DIRECTED) &&
               RtlCompareMemory(Dest, Adapter->CurrentMacAddress, USBNET_ETH_ALEN) ==
               USBNET_ETH_ALEN;
    }

    if (Dest[0] == 0xff && Dest[1] == 0xff && Dest[2] == 0xff &&
        Dest[3] == 0xff && Dest[4] == 0xff && Dest[5] == 0xff)
    {
        Adapter->RxBroadcast++;
        return (Filter & NDIS_PACKET_TYPE_BROADCAST) != 0;
    }

    Adapter->RxMulticast++;
    if (Filter & NDIS_PACKET_TYPE_ALL_MULTICAST)
        return TRUE;
    if (!(Filter & NDIS_PACKET_TYPE_MULTICAST))
        return FALSE;
    for (i = 0; i < Adapter->MulticastCount; ++i)
        if (RtlCompareMemory(Dest, Adapter->MulticastList[i], USBNET_ETH_ALEN) ==
            USBNET_ETH_ALEN)
            return TRUE;
    return FALSE;
}

VOID
UsbNetRxFrame(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Frame,
              _In_ ULONG Length)
{
    PSLIST_ENTRY Entry;
    PUSBNET_RX_PACKET Packet;
    PNET_BUFFER Nb;
    ULONG Flags = 0;

    if (Length < USBNET_ETH_HLEN || Length > USBNET_RX_PACKET_SIZE)
    {
        Adapter->RxErrors++;
        return;
    }

    if (Adapter->FirstFramesLogged < USBNET_FRAMES_LOGGED)
    {
        Adapter->FirstFramesLogged++;
        DPRINT1("usbnet: rx frame %lu bytes, " USBNET_MAC_FMT " <- " USBNET_MAC_FMT
                " type %02x%02x\n", Length, USBNET_MAC_ARG(Frame),
                USBNET_MAC_ARG(Frame + 6), Frame[12], Frame[13]);
    }

    if (Adapter->Flags & (USBNET_STATE_PAUSED | USBNET_STATE_HALTING))
        return;
    if (!UsbNetRxAccept(Adapter, Frame))
        return;

    Entry = ExInterlockedPopEntrySList(&Adapter->RxFreeList, &Adapter->RxFreeLock);
    if (Entry == NULL)
    {
        Adapter->RxNoBuffer++;
        return;
    }
    Packet = CONTAINING_RECORD(Entry, USBNET_RX_PACKET, Link);

    NdisMoveMemory(Packet->Buffer, Frame, Length);
    Nb = NET_BUFFER_LIST_FIRST_NB(Packet->Nbl);
    NET_BUFFER_DATA_LENGTH(Nb) = Length;
    NET_BUFFER_DATA_OFFSET(Nb) = 0;
    NET_BUFFER_CURRENT_MDL(Nb) = Packet->Mdl;
    NET_BUFFER_CURRENT_MDL_OFFSET(Nb) = 0;
    NET_BUFFER_LIST_NEXT_NBL(Packet->Nbl) = NULL;
    NET_BUFFER_LIST_STATUS(Packet->Nbl) = NDIS_STATUS_SUCCESS;
    Packet->Nbl->SourceHandle = Adapter->MiniportAdapterHandle;

    Adapter->RxFrames++;
    Adapter->RxBytes += Length;

    if (InterlockedIncrement(&Adapter->RxIndicated) == 1)
        KeClearEvent(&Adapter->RxReturnedEvent);

    if (KeGetCurrentIrql() == DISPATCH_LEVEL)
        Flags |= NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL;
    NdisMIndicateReceiveNetBufferLists(Adapter->MiniportAdapterHandle, Packet->Nbl,
                                       NDIS_DEFAULT_PORT_NUMBER, 1, Flags);
}

/* One completed bulk-in transfer. */
VOID
UsbNetProcessRx(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
                _In_ ULONG Length)
{
    if (Adapter->Info->RxFixup != NULL)
        Adapter->Info->RxFixup(Adapter, Data, Length);
    else
        UsbNetRxFrame(Adapter, Data, Length);
}

VOID
NTAPI
UsbNetReturnNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReturnFlags)
{
    PUSBNET_ADAPTER Adapter = (PUSBNET_ADAPTER)MiniportAdapterContext;
    PNET_BUFFER_LIST Nbl, Next;

    UNREFERENCED_PARAMETER(ReturnFlags);

    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = Next)
    {
        PUSBNET_RX_PACKET Packet = (PUSBNET_RX_PACKET)Nbl->MiniportReserved[0];

        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;

        if (Packet == NULL || Packet->Nbl != Nbl)
        {
            DPRINT1("usbnet: NDIS returned an NBL that is not ours: %p\n", Nbl);
            continue;
        }

        ExInterlockedPushEntrySList(&Adapter->RxFreeList, &Packet->Link,
                                    &Adapter->RxFreeLock);
        if (InterlockedDecrement(&Adapter->RxIndicated) == 0)
            KeSetEvent(&Adapter->RxReturnedEvent, IO_NO_INCREMENT, FALSE);
    }
}
