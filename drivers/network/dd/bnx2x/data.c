/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Memory, transmit and receive
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Frames to send are copied into buffers of the driver, one BD each, after the
 * parsing BD the firmware wants. Received ones are handed to NDIS in the
 * buffer the firmware placed them in, and another one takes its place in the
 * BD ring. Ring handling follows Linux bnx2x_start_xmit, bnx2x_tx_int and
 * bnx2x_rx_int.
 */

#include "nic.h"

#define NDEBUG
#include <debug.h>

/* The NET_BUFFERs of a list that are not sent yet, and the next one to send */
#define BNX2X_NBL_LEFT(Nbl)   (*(ULONG_PTR *)&NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0])
#define BNX2X_NBL_NEXT(Nbl)   (*(PNET_BUFFER *)&NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[1])

/* Linux ETH_RX_ERROR_FALGS */
#define BNX2X_RX_ERROR_FLAGS  ETH_FAST_PATH_RX_CQE_PHY_DECODE_ERR_FLG

static VOID
Bnx2xQueueNbl(
    _Inout_ PBNX2X_NBL_QUEUE Queue,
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
Bnx2xFrameKind(
    _In_reads_(ETH_ALEN) const UCHAR *Address)
{
    if (!(Address[0] & 1))
        return BNX2X_DIRECTED;
    if ((Address[0] & Address[1] & Address[2] & Address[3] & Address[4] & Address[5]) == 0xFF)
        return BNX2X_BROADCAST;
    return BNX2X_MULTICAST;
}

/* MEMORY *********************************************************************/

static BOOLEAN
Bnx2xAllocateDma(
    _In_ PBNX2X_ADAPTER Adapter,
    _Out_ PBNX2X_DMA Dma,
    _In_ ULONG Length,
    _In_ BOOLEAN Cached)
{
    Dma->Length = Length;
    NdisMAllocateSharedMemory(Adapter->MiniportHandle, Length, Cached, &Dma->Data, &Dma->Address);
    if (Dma->Data == NULL)
        return FALSE;
    RtlZeroMemory(Dma->Data, Length);
    return TRUE;
}

static VOID
Bnx2xFreeDma(
    _In_ PBNX2X_ADAPTER Adapter,
    _Inout_ PBNX2X_DMA Dma,
    _In_ BOOLEAN Cached)
{
    if (Dma->Data != NULL)
        NdisMFreeSharedMemory(Adapter->MiniportHandle, Dma->Length, Cached, Dma->Data, Dma->Address);
    Dma->Data = NULL;
}

static BOOLEAN
Bnx2xInitializeBuffer(
    _In_ PBNX2X_ADAPTER Adapter,
    _Out_ PBNX2X_BUFFER Buffer,
    _In_ ULONG Index)
{
    PBNX2X_DMA Block = &Adapter->Blocks[Index / BNX2X_BLOCK_BUFFERS];
    ULONG Offset = (Index % BNX2X_BLOCK_BUFFERS) * BNX2X_BUFFER_SIZE;

    Buffer->Data = (PUCHAR)Block->Data + Offset;
    Buffer->Address.QuadPart = Block->Address.QuadPart + Offset;
    Buffer->Mdl = NdisAllocateMdl(Adapter->MiniportHandle, Buffer->Data, BNX2X_BUFFER_SIZE);
    return Buffer->Mdl != NULL;
}

/* All memory of the device: what the chip and the firmware use, and the buffers */
NDIS_STATUS
Bnx2xAllocateMemory(
    _In_ PBNX2X_ADAPTER Adapter)
{
    struct bnx2x *bp = &Adapter->Bp;
    NET_BUFFER_LIST_POOL_PARAMETERS Pool;
    PBNX2X_BUFFER Buffer;
    ULONG i;

    C_ASSERT(sizeof(struct bnx2x_slowpath) <= PAGE_SIZE);
    C_ASSERT(sizeof(struct host_sp_status_block) <= PAGE_SIZE);
    C_ASSERT(sizeof(struct host_hc_status_block_e2) <= PAGE_SIZE);
    C_ASSERT(BNX2X_TX_COUNT * 2 <= MAX_TX_DESC_CNT * NUM_TX_RINGS + 1);
    C_ASSERT(BNX2X_RX_POSTED <= MAX_RX_DESC_CNT * NUM_RX_RINGS - 2);
    C_ASSERT(BNX2X_RX_POSTED <= MAX_RCQ_DESC_CNT * NUM_RCQ_RINGS - 2);

    if (!Bnx2xAllocateDma(Adapter, &Adapter->Slowpath, PAGE_SIZE, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->DefaultStatusBlock, PAGE_SIZE, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->Spq, BCM_PAGE_SIZE, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->EventQueue, BCM_PAGE_SIZE * NUM_EQ_PAGES, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->Context, BNX2X_CONTEXT_SIZE, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->QmPages, QM_ILT_PAGE_SZ * BNX2X_QM_LINES, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->Gunzip, FW_BUF_SIZE, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->StatusBlock, PAGE_SIZE, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->RxRing, BCM_PAGE_SIZE * NUM_RX_RINGS, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->RcqRing, BCM_PAGE_SIZE * NUM_RCQ_RINGS, FALSE) ||
        !Bnx2xAllocateDma(Adapter, &Adapter->TxRing, BCM_PAGE_SIZE * NUM_TX_RINGS, FALSE))
    {
        return NDIS_STATUS_RESOURCES;
    }

    bp->slowpath = Adapter->Slowpath.Data;
    bp->slowpath_mapping = Adapter->Slowpath.Address.QuadPart;
    bp->def_status_blk = Adapter->DefaultStatusBlock.Data;
    bp->def_status_blk_mapping = Adapter->DefaultStatusBlock.Address.QuadPart;
    bp->spq = Adapter->Spq.Data;
    bp->spq_mapping = Adapter->Spq.Address.QuadPart;
    bp->eq_ring = Adapter->EventQueue.Data;
    bp->eq_mapping = Adapter->EventQueue.Address.QuadPart;
    bp->context = Adapter->Context.Data;
    bp->context_mapping = Adapter->Context.Address.QuadPart;
    bp->gunzip_buf = Adapter->Gunzip.Data;
    bp->gunzip_mapping = Adapter->Gunzip.Address.QuadPart;
    bp->fp.status_blk = Adapter->StatusBlock.Data;
    bp->fp.status_blk_mapping = Adapter->StatusBlock.Address.QuadPart;
    bp->fp.rx_desc_ring = Adapter->RxRing.Data;
    bp->fp.rx_desc_mapping = Adapter->RxRing.Address.QuadPart;
    bp->fp.rx_comp_ring = Adapter->RcqRing.Data;
    bp->fp.rx_comp_mapping = Adapter->RcqRing.Address.QuadPart;
    bp->fp.tx_desc_ring = Adapter->TxRing.Data;
    bp->fp.tx_desc_mapping = Adapter->TxRing.Address.QuadPart;
    bp->fp.rx_buf_size = BNX2X_BUFFER_SIZE;

    /* The ILT: the CDU line is the context page, the QM ones its pages */
    bp->ilt_lines[0].page = bp->context;
    bp->ilt_lines[0].page_mapping = bp->context_mapping;
    bp->ilt_lines[0].size = BNX2X_CONTEXT_SIZE;
    for (i = 0; i < BNX2X_QM_LINES; i++)
    {
        bp->ilt_lines[1 + i].page = (PUCHAR)Adapter->QmPages.Data + i * QM_ILT_PAGE_SZ;
        bp->ilt_lines[1 + i].page_mapping = Adapter->QmPages.Address.QuadPart + i * QM_ILT_PAGE_SZ;
        bp->ilt_lines[1 + i].size = QM_ILT_PAGE_SZ;
    }

    bp->strm = ExAllocatePoolWithTag(NonPagedPool, sizeof(*bp->strm), BNX2X_TAG);
    if (bp->strm == NULL)
        return NDIS_STATUS_RESOURCES;

    for (i = 0; i < BNX2X_BLOCKS; i++)
    {
        if (!Bnx2xAllocateDma(Adapter, &Adapter->Blocks[i], BNX2X_BLOCK_SIZE, TRUE))
            return NDIS_STATUS_RESOURCES;
    }

    RtlZeroMemory(&Pool, sizeof(Pool));
    Pool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    Pool.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    Pool.Header.Size = sizeof(Pool);
    Pool.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    Pool.fAllocateNetBuffer = TRUE;
    Pool.PoolTag = BNX2X_TAG;
    Adapter->RxPool = NdisAllocateNetBufferListPool(Adapter->MiniportHandle, &Pool);
    if (Adapter->RxPool == NULL)
        return NDIS_STATUS_RESOURCES;

    for (i = 0; i < BNX2X_TX_COUNT; i++)
    {
        if (!Bnx2xInitializeBuffer(Adapter, &Adapter->TxBuffers[i], i))
            return NDIS_STATUS_RESOURCES;
    }

    for (i = 0; i < BNX2X_RX_BUFFERS; i++)
    {
        Buffer = &Adapter->RxBuffers[i];
        if (!Bnx2xInitializeBuffer(Adapter, Buffer, BNX2X_TX_COUNT + i))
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

        Buffer->Next = Adapter->RxFree;
        Adapter->RxFree = Buffer;
    }

    return NDIS_STATUS_SUCCESS;
}

VOID
Bnx2xFreeMemory(
    _In_ PBNX2X_ADAPTER Adapter)
{
    ULONG i;

    ASSERT(Adapter->RxIndicated == 0);

    for (i = 0; i < BNX2X_RX_BUFFERS; i++)
    {
        if (Adapter->RxBuffers[i].NetBufferList != NULL)
            NdisFreeNetBufferList(Adapter->RxBuffers[i].NetBufferList);
        if (Adapter->RxBuffers[i].Mdl != NULL)
            NdisFreeMdl(Adapter->RxBuffers[i].Mdl);
    }
    for (i = 0; i < BNX2X_TX_COUNT; i++)
    {
        if (Adapter->TxBuffers[i].Mdl != NULL)
            NdisFreeMdl(Adapter->TxBuffers[i].Mdl);
    }
    if (Adapter->RxPool != NULL)
        NdisFreeNetBufferListPool(Adapter->RxPool);

    for (i = 0; i < BNX2X_BLOCKS; i++)
        Bnx2xFreeDma(Adapter, &Adapter->Blocks[i], TRUE);

    if (Adapter->Bp.strm != NULL)
        ExFreePoolWithTag(Adapter->Bp.strm, BNX2X_TAG);

    Bnx2xFreeDma(Adapter, &Adapter->TxRing, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->RcqRing, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->RxRing, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->StatusBlock, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->Gunzip, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->QmPages, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->Context, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->EventQueue, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->Spq, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->DefaultStatusBlock, FALSE);
    Bnx2xFreeDma(Adapter, &Adapter->Slowpath, FALSE);
}

/* TRANSMIT *******************************************************************/

/* Copies a frame and returns its length, or 0 if it can't be sent */
static ULONG
Bnx2xCopyFrame(
    _In_ PNET_BUFFER NetBuffer,
    _Out_writes_(BNX2X_BUFFER_SIZE) PUCHAR Data)
{
    PMDL Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
    ULONG Offset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    ULONG Length = NET_BUFFER_DATA_LENGTH(NetBuffer);
    ULONG Copied, Part;
    PUCHAR Source;

    if (Length < BNX2X_HEADER_SIZE || Length > BNX2X_MTU + BNX2X_HEADER_SIZE + BNX2X_VLAN_SIZE)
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

    if (Length < BNX2X_MIN_FRAME)
    {
        RtlZeroMemory(Data + Length, BNX2X_MIN_FRAME - Length);
        Length = BNX2X_MIN_FRAME;
    }
    return Length;
}

/* One NET_BUFFER of the list is done. Moves the list to Done after its last one. */
static VOID
Bnx2xCompleteNetBuffer(
    _In_ PNET_BUFFER_LIST Nbl,
    _Inout_ PBNX2X_NBL_QUEUE Done)
{
    ASSERT(BNX2X_NBL_LEFT(Nbl) != 0);
    if (--BNX2X_NBL_LEFT(Nbl) == 0)
        Bnx2xQueueNbl(Done, Nbl);
}

/* The BDs in use, as Linux bnx2x_tx_avail counts them */
static USHORT
Bnx2xTxUsed(
    _In_ struct bnx2x_fastpath *fp)
{
    return (USHORT)(fp->tx_bd_prod - fp->tx_bd_cons);
}

/* Gives waiting frames to the device while there is room. Called with TxLock held. */
static VOID
Bnx2xTransmitPending(
    _In_ PBNX2X_ADAPTER Adapter,
    _Inout_ PBNX2X_NBL_QUEUE Done)
{
    struct bnx2x *bp = &Adapter->Bp;
    struct bnx2x_fastpath *fp = &bp->fp;
    struct eth_tx_start_bd *tx_start_bd;
    struct eth_tx_parse_bd_e2 *pbd_e2;
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER NetBuffer;
    PBNX2X_BUFFER Buffer;
    ULONG Length, Kind;
    u32 parsing_data;
    u16 bd_prod, nbd;
    BOOLEAN Kick = FALSE;

    while ((Nbl = Adapter->TxPending.Head) != NULL &&
           (USHORT)(fp->tx_pkt_prod - fp->tx_pkt_cons) < BNX2X_TX_COUNT &&
           Bnx2xTxUsed(fp) + 3 <= BNX2X_TX_MAX_USED)
    {
        /* Take it off the queue with its last frame: it can be completed then */
        NetBuffer = BNX2X_NBL_NEXT(Nbl);
        BNX2X_NBL_NEXT(Nbl) = NET_BUFFER_NEXT_NB(NetBuffer);
        if (BNX2X_NBL_NEXT(Nbl) == NULL)
            Adapter->TxPending.Head = NET_BUFFER_LIST_NEXT_NBL(Nbl);

        Buffer = &Adapter->TxBuffers[fp->tx_pkt_prod % BNX2X_TX_COUNT];
        Length = Bnx2xCopyFrame(NetBuffer, Buffer->Data);
        if (Length == 0)
        {
            NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_INVALID_PACKET;
            Adapter->TxErrors++;
            Bnx2xCompleteNetBuffer(Nbl, Done);
            continue;
        }

        Kind = Bnx2xFrameKind(Buffer->Data);
        Adapter->TxFrames[Kind]++;
        Adapter->TxBytes[Kind] += Length;
        KeFlushIoBuffers(Buffer->Mdl, FALSE, TRUE);
        Buffer->NetBufferList = Nbl;

        /* The start BD, with the frame */
        bd_prod = TX_BD(fp->tx_bd_prod);
        tx_start_bd = &fp->tx_desc_ring[bd_prod].start_bd;
        RtlZeroMemory(tx_start_bd, sizeof(*tx_start_bd));
        tx_start_bd->bd_flags.as_bitfield = ETH_TX_BD_FLAGS_START_BD;
        tx_start_bd->general_data = 1 << ETH_TX_START_BD_HDR_NBDS_SHIFT;
        tx_start_bd->vlan_or_ethertype = cpu_to_le16(fp->tx_pkt_prod);
        tx_start_bd->addr_hi = cpu_to_le32(U64_HI(Buffer->Address.QuadPart));
        tx_start_bd->addr_lo = cpu_to_le32(U64_LO(Buffer->Address.QuadPart));
        tx_start_bd->nbytes = cpu_to_le16((u16)Length);
        nbd = 2;

        /* The parsing BD: no offloads, the kind of destination */
        bd_prod = TX_BD(NEXT_TX_IDX(bd_prod));
        pbd_e2 = &fp->tx_desc_ring[bd_prod].parse_bd_e2;
        RtlZeroMemory(pbd_e2, sizeof(*pbd_e2));
        parsing_data = 0;
        SET_FLAG(parsing_data, ETH_TX_PARSE_BD_E2_ETH_ADDR_TYPE,
                 Kind == BNX2X_DIRECTED ? UNICAST_ADDRESS :
                 Kind == BNX2X_BROADCAST ? BROADCAST_ADDRESS : MULTICAST_ADDRESS);
        pbd_e2->parsing_data = cpu_to_le32(parsing_data);

        tx_start_bd->nbd = cpu_to_le16(nbd);
        bd_prod = TX_BD(NEXT_TX_IDX(bd_prod));
        if (TX_BD_POFF(bd_prod) < nbd)
            nbd++;

        fp->tx_pkt_prod++;
        fp->tx_db.data.prod += nbd;
        fp->tx_bd_prod += nbd;
        Buffer->BdAfter = fp->tx_bd_prod;
        Kick = TRUE;
    }

    if (Kick)
    {
        /* The BDs are in memory before the doorbell rings */
        KeMemoryBarrier();
        DOORBELL_RELAXED(bp, fp->cid, fp->tx_db.raw);
    }
}

/* Takes back the frames that the device has sent. Called with TxLock held. */
static VOID
Bnx2xReclaimTransmits(
    _In_ PBNX2X_ADAPTER Adapter,
    _Inout_ PBNX2X_NBL_QUEUE Done)
{
    struct bnx2x_fastpath *fp = &Adapter->Bp.fp;
    PBNX2X_BUFFER Buffer;
    u16 hw_cons;

    hw_cons = le16_to_cpu(*(volatile __le16 *)fp->tx_cons_sb);
    KeMemoryBarrier();

    while (fp->tx_pkt_cons != hw_cons && fp->tx_pkt_cons != fp->tx_pkt_prod)
    {
        Buffer = &Adapter->TxBuffers[fp->tx_pkt_cons % BNX2X_TX_COUNT];
        Bnx2xCompleteNetBuffer(Buffer->NetBufferList, Done);
        Buffer->NetBufferList = NULL;
        fp->tx_bd_cons = Buffer->BdAfter;
        fp->tx_pkt_cons++;
    }
}

/**
 * @brief
 * Gives all frames back that are not sent yet. The device must not use the ring
 * anymore.
 */
VOID
Bnx2xFlushTransmits(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ NDIS_STATUS Status)
{
    struct bnx2x_fastpath *fp = &Adapter->Bp.fp;
    BNX2X_NBL_QUEUE Done = { NULL, NULL };
    PNET_BUFFER_LIST Nbl;
    PBNX2X_BUFFER Buffer;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    ASSERT(!Adapter->Ready);
    while (fp->tx_pkt_cons != fp->tx_pkt_prod)
    {
        Buffer = &Adapter->TxBuffers[fp->tx_pkt_cons % BNX2X_TX_COUNT];
        NET_BUFFER_LIST_STATUS(Buffer->NetBufferList) = Status;
        Adapter->TxErrors++;
        Bnx2xCompleteNetBuffer(Buffer->NetBufferList, &Done);
        Buffer->NetBufferList = NULL;
        fp->tx_bd_cons = Buffer->BdAfter;
        fp->tx_pkt_cons++;
    }
    while ((Nbl = Adapter->TxPending.Head) != NULL)
    {
        /* Those of its frames that were in the ring are counted off already */
        Adapter->TxPending.Head = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_STATUS(Nbl) = Status;
        BNX2X_NBL_LEFT(Nbl) = 0;
        Bnx2xQueueNbl(&Done, Nbl);
    }
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);

    if (Done.Head != NULL)
        NdisMSendNetBufferListsComplete(Adapter->MiniportHandle, Done.Head, 0);
}

VOID NTAPI
Bnx2xSendNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags)
{
    PBNX2X_ADAPTER Adapter = MiniportAdapterContext;
    BNX2X_NBL_QUEUE Done = { NULL, NULL };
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
    else if (!Adapter->LinkUp)
        Refused = NDIS_STATUS_MEDIA_DISCONNECTED;

    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_STATUS(Nbl) = Refused;
        if (Refused != NDIS_STATUS_SUCCESS)
        {
            Bnx2xQueueNbl(&Done, Nbl);
            continue;
        }

        BNX2X_NBL_LEFT(Nbl) = 0;
        BNX2X_NBL_NEXT(Nbl) = NET_BUFFER_LIST_FIRST_NB(Nbl);
        for (NetBuffer = BNX2X_NBL_NEXT(Nbl); NetBuffer; NetBuffer = NET_BUFFER_NEXT_NB(NetBuffer))
            BNX2X_NBL_LEFT(Nbl)++;
        ASSERT(BNX2X_NBL_LEFT(Nbl) != 0);
        Bnx2xQueueNbl(&Adapter->TxPending, Nbl);
    }

    if (Refused == NDIS_STATUS_SUCCESS)
        Bnx2xTransmitPending(Adapter, &Done);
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
Bnx2xCancelSend(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PVOID CancelId)
{
    /* The device sends what is queued soon, or Bnx2xFlushTransmits completes it */
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(CancelId);
}

/* RECEIVE ********************************************************************/

/* Puts a buffer in a BD of the ring */
static VOID
Bnx2xPostBuffer(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ u16 Index,
    _In_ PBNX2X_BUFFER Buffer)
{
    struct eth_rx_bd *rx_bd = &Adapter->Bp.fp.rx_desc_ring[RX_BD(Index)];

    Adapter->RxSlots[RX_BD(Index)] = Buffer;
    rx_bd->addr_hi = cpu_to_le32(U64_HI(Buffer->Address.QuadPart));
    rx_bd->addr_lo = cpu_to_le32(U64_LO(Buffer->Address.QuadPart));
}

/**
 * @brief
 * Puts the receive buffers in the BD ring, before the chip is loaded. As Linux
 * bnx2x_init_rx_rings does, together with the ring set-up of hw_sp.c.
 */
VOID
Bnx2xPrepareRings(
    _In_ PBNX2X_ADAPTER Adapter)
{
    struct bnx2x_fastpath *fp = &Adapter->Bp.fp;
    PBNX2X_BUFFER Buffer;
    u16 bd_prod = 0, comp_prod = 0;
    KIRQL OldIrql;
    ULONG i;

    KeAcquireSpinLock(&Adapter->RxLock, &OldIrql);
    ASSERT(!Adapter->Ready);

    /* Take back what the ring held */
    for (i = 0; i < NUM_RX_BD; i++)
    {
        Buffer = Adapter->RxSlots[i];
        if (Buffer != NULL)
        {
            Buffer->Next = Adapter->RxFree;
            Adapter->RxFree = Buffer;
            Adapter->RxSlots[i] = NULL;
        }
    }

    RtlZeroMemory(fp->rx_desc_ring, BCM_PAGE_SIZE * NUM_RX_RINGS);
    for (i = 0; i < BNX2X_RX_POSTED && Adapter->RxFree != NULL; i++)
    {
        Buffer = Adapter->RxFree;
        Adapter->RxFree = Buffer->Next;
        Bnx2xPostBuffer(Adapter, bd_prod, Buffer);
        bd_prod = NEXT_RX_IDX(bd_prod);
        comp_prod = NEXT_RCQ_IDX(comp_prod);
    }
    fp->rx_bd_prod = bd_prod;
    fp->rx_comp_prod = comp_prod;
    fp->rx_bd_cons = 0;
    fp->rx_comp_cons = 0;
    KeReleaseSpinLock(&Adapter->RxLock, OldIrql);

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    RtlZeroMemory(fp->tx_desc_ring, BCM_PAGE_SIZE * NUM_TX_RINGS);
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);
}

/**
 * @brief
 * Takes up to Budget completions from the receive completion queue: received
 * frames, and completions of ramrods. Called with RxLock held. Frames go to
 * Received if it is given, else they are dropped. Returns TRUE if there may be
 * more.
 */
static BOOLEAN
Bnx2xReceiveCompletions(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ ULONG Budget,
    _Inout_opt_ PBNX2X_NBL_QUEUE Received,
    _Inout_ PULONG Count)
{
    struct bnx2x *bp = &Adapter->Bp;
    struct bnx2x_fastpath *fp = &bp->fp;
    union eth_rx_cqe *cqe;
    struct eth_fast_path_rx_cqe *cqe_fp;
    u16 bd_cons = fp->rx_bd_cons, bd_prod = fp->rx_bd_prod;
    u16 sw_comp_cons = fp->rx_comp_cons, sw_comp_prod = fp->rx_comp_prod;
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER NetBuffer;
    PBNX2X_BUFFER Buffer;
    ULONG Length, Pad, Kind, Done = 0;
    u8 cqe_fp_flags;

    for (;;)
    {
        cqe = &fp->rx_comp_ring[RCQ_BD(sw_comp_cons)];
        cqe_fp = &cqe->fast_path_cqe;
        if (Done >= Budget || !BNX2X_IS_CQE_COMPLETED(((volatile struct eth_fast_path_rx_cqe *)cqe_fp)))
            break;

        /* The rest of the CQE is only valid after the marker */
        KeMemoryBarrier();
        Done++;
        cqe_fp_flags = cqe_fp->type_error_flags;

        if (CQE_TYPE_SLOW(CQE_TYPE(cqe_fp_flags)))
        {
            bnx2x_fastpath_sp_events(bp, cqe);
            goto next_cqe;
        }

        Buffer = Adapter->RxSlots[RX_BD(bd_cons)];
        Length = le16_to_cpu(cqe_fp->pkt_len_or_gro_seg_len);
        Pad = cqe_fp->placement_offset;

        if (!CQE_TYPE_FAST(CQE_TYPE(cqe_fp_flags)) || (cqe_fp_flags & BNX2X_RX_ERROR_FLAGS) ||
            Length < BNX2X_HEADER_SIZE || Pad + Length > BNX2X_BUFFER_SIZE)
        {
            Adapter->RxErrors++;
            Bnx2xPostBuffer(Adapter, bd_prod, Buffer);
        }
        else if (Received == NULL || Adapter->PacketFilter == 0)
        {
            /* Nobody wants it */
            Bnx2xPostBuffer(Adapter, bd_prod, Buffer);
        }
        else if (Adapter->RxFree == NULL)
        {
            /* The protocols have all others: drop it, to keep the ring full */
            Adapter->RxNoBuffer++;
            Bnx2xPostBuffer(Adapter, bd_prod, Buffer);
        }
        else
        {
            Bnx2xPostBuffer(Adapter, bd_prod, Adapter->RxFree);
            Adapter->RxFree = Adapter->RxFree->Next;
            Adapter->RxIndicated++;

            KeFlushIoBuffers(Buffer->Mdl, TRUE, TRUE);
            Kind = Bnx2xFrameKind(Buffer->Data + Pad);
            Adapter->RxFrames[Kind]++;
            Adapter->RxBytes[Kind] += Length;

            Nbl = Buffer->NetBufferList;
            NetBuffer = NET_BUFFER_LIST_FIRST_NB(Nbl);
            NET_BUFFER_CURRENT_MDL(NetBuffer) = Buffer->Mdl;
            NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer) = Pad;
            NET_BUFFER_DATA_OFFSET(NetBuffer) = Pad;
            NET_BUFFER_DATA_LENGTH(NetBuffer) = Length;
            NdisAdjustMdlLength(Buffer->Mdl, Pad + Length);
            RtlZeroMemory(Nbl->NetBufferListInfo, sizeof(Nbl->NetBufferListInfo));
            NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_SUCCESS;
            Bnx2xQueueNbl(Received, Nbl);
            (*Count)++;
        }

        bd_cons = NEXT_RX_IDX(bd_cons);
        bd_prod = NEXT_RX_IDX(bd_prod);

next_cqe:
        sw_comp_prod = NEXT_RCQ_IDX(sw_comp_prod);
        sw_comp_cons = NEXT_RCQ_IDX(sw_comp_cons);

        /* mark CQE as free */
        BNX2X_SEED_CQE(cqe_fp);
    }

    if (Done != 0)
    {
        fp->rx_bd_cons = bd_cons;
        fp->rx_bd_prod = bd_prod;
        fp->rx_comp_cons = sw_comp_cons;
        fp->rx_comp_prod = sw_comp_prod;

        /* Update producers */
        bnx2x_update_rx_prod(bp, fp, bd_prod, sw_comp_prod, 0);
    }
    return Done >= Budget;
}

/* While the data path does not run: completions of ramrods for hw_sp.c, received
 * frames are dropped */
void
Bnx2xPollReceive(
    _In_ struct bnx2x *bp)
{
    PBNX2X_ADAPTER Adapter = Bnx2xFromBp(bp);
    ULONG Count = 0;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->RxLock, &OldIrql);
    if (!Adapter->Ready)
        Bnx2xReceiveCompletions(Adapter, NUM_RCQ_BD, NULL, &Count);
    KeReleaseSpinLock(&Adapter->RxLock, OldIrql);
}

/* Hands up to Budget received frames to NDIS. Returns TRUE if there may be more. */
static BOOLEAN
Bnx2xReceive(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ ULONG Budget)
{
    BNX2X_NBL_QUEUE Received = { NULL, NULL };
    BOOLEAN More = FALSE;
    ULONG Count = 0;

    KeAcquireSpinLockAtDpcLevel(&Adapter->RxLock);
    if (Adapter->Ready)
        More = Bnx2xReceiveCompletions(Adapter, Budget, &Received, &Count);
    KeReleaseSpinLockFromDpcLevel(&Adapter->RxLock);

    if (Received.Head != NULL)
    {
        NdisMIndicateReceiveNetBufferLists(Adapter->MiniportHandle,
                                           Received.Head,
                                           NDIS_DEFAULT_PORT_NUMBER,
                                           Count,
                                           NDIS_RECEIVE_FLAGS_DISPATCH_LEVEL);
    }
    return More;
}

VOID NTAPI
Bnx2xReturnNetBufferLists(
    _In_ NDIS_HANDLE MiniportAdapterContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReturnFlags)
{
    PBNX2X_ADAPTER Adapter = MiniportAdapterContext;
    PNET_BUFFER_LIST Nbl, Next;
    PBNX2X_BUFFER Buffer;
    KIRQL OldIrql;

    UNREFERENCED_PARAMETER(ReturnFlags);

    KeAcquireSpinLock(&Adapter->RxLock, &OldIrql);
    for (Nbl = NetBufferLists; Nbl != NULL; Nbl = Next)
    {
        Next = NET_BUFFER_LIST_NEXT_NBL(Nbl);
        NET_BUFFER_LIST_NEXT_NBL(Nbl) = NULL;

        Buffer = NET_BUFFER_LIST_MINIPORT_RESERVED(Nbl)[0];
        NdisAdjustMdlLength(Buffer->Mdl, BNX2X_BUFFER_SIZE);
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
 * The work of the queue's status block: completes what was sent, sends what
 * waited, and hands received frames to NDIS. Called at DISPATCH_LEVEL. The
 * status block interrupts again once it is acknowledged.
 */
VOID
Bnx2xProcessQueues(
    _In_ PBNX2X_ADAPTER Adapter)
{
    BNX2X_NBL_QUEUE Done = { NULL, NULL };
    BOOLEAN More;
    ULONG Rounds = 0;

    do
    {
        KeAcquireSpinLockAtDpcLevel(&Adapter->TxLock);
        if (Adapter->Ready)
        {
            Bnx2xReclaimTransmits(Adapter, &Done);
            Bnx2xTransmitPending(Adapter, &Done);
        }
        KeReleaseSpinLockFromDpcLevel(&Adapter->TxLock);

        if (Done.Head != NULL)
        {
            NdisMSendNetBufferListsComplete(Adapter->MiniportHandle,
                                            Done.Head,
                                            NDIS_SEND_COMPLETE_FLAGS_DISPATCH_LEVEL);
            Done.Head = Done.Tail = NULL;
        }

        More = Bnx2xReceive(Adapter, BNX2X_RX_BUDGET);
    } while (More && ++Rounds < 4);
}

/* Keeps the DPC and senders away from the rings */
VOID
Bnx2xStopDataPath(
    _In_ PBNX2X_ADAPTER Adapter)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&Adapter->RxLock);
    Adapter->Ready = FALSE;
    KeReleaseSpinLockFromDpcLevel(&Adapter->RxLock);
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);
}

VOID
Bnx2xStartDataPath(
    _In_ PBNX2X_ADAPTER Adapter)
{
    KIRQL OldIrql;

    KeAcquireSpinLock(&Adapter->TxLock, &OldIrql);
    KeAcquireSpinLockAtDpcLevel(&Adapter->RxLock);
    Adapter->Ready = TRUE;
    KeReleaseSpinLockFromDpcLevel(&Adapter->RxLock);
    KeReleaseSpinLock(&Adapter->TxLock, OldIrql);
}
