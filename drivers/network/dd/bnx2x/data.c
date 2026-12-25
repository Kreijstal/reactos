/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Memory, transmit and receive
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Frames to send are copied into buffers of the driver, one BD each, after the
 * parsing BD the firmware wants; a large send has its headers alone in the
 * first BD and the rest in a second one, as Linux bnx2x_tx_split does, from a
 * buffer of its own. Checksums, large sends and 802.1Q tags are set up in the
 * start and parsing BDs as Linux bnx2x_start_xmit and FreeBSD bxe_tx_encap
 * do. As the frame is copied, any layout of MDLs fits in these few BDs.
 * Received ones are handed to NDIS in the buffer the firmware placed them in,
 * and another one takes its place in the BD ring, with the checksum results
 * and the stripped tag of the CQE. Ring handling follows Linux
 * bnx2x_start_xmit, bnx2x_tx_int and bnx2x_rx_int.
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
    ULONG PerBlock = BNX2X_BLOCK_SIZE / Adapter->BufferSize;
    PBNX2X_DMA Block = &Adapter->Blocks[Index / PerBlock];
    ULONG Offset = (Index % PerBlock) * Adapter->BufferSize;

    Buffer->Data = (PUCHAR)Block->Data + Offset;
    Buffer->Address.QuadPart = Block->Address.QuadPart + Offset;
    Buffer->Mdl = NdisAllocateMdl(Adapter->MiniportHandle, Buffer->Data, Adapter->BufferSize);
    return Buffer->Mdl != NULL;
}

/**
 * @brief
 * Sizes the buffers for the MTU, as Linux bnx2x_set_rx_buf_size does: room for
 * the firmware's alignment, the IP header padding, the Ethernet header with
 * two tags and the frame check sequence.
 */
VOID
Bnx2xSizeBuffers(
    _In_ PBNX2X_ADAPTER Adapter)
{
    ULONG PerBlock;

    Adapter->BufferSize = max(BNX2X_ALIGN(Adapter->Mtu + BNX2X_BUFFER_OVERHEAD, 64), BNX2X_BUFFER_SIZE);
    Adapter->RxBufferCount = Adapter->BufferSize > BNX2X_BUFFER_SIZE ? BNX2X_RX_BUFFERS_JUMBO : BNX2X_RX_BUFFERS;
    Adapter->RxPosted = Adapter->RxBufferCount / 2;
    PerBlock = BNX2X_BLOCK_SIZE / Adapter->BufferSize;
    Adapter->BlockCount = (BNX2X_TX_COUNT + Adapter->RxBufferCount + PerBlock - 1) / PerBlock;
    ASSERT(Adapter->BlockCount <= BNX2X_MAX_BLOCKS);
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
    C_ASSERT(BNX2X_RX_BUFFERS / 2 <= MAX_RX_DESC_CNT * NUM_RX_RINGS - 2);
    C_ASSERT(BNX2X_RX_BUFFERS / 2 <= MAX_RCQ_DESC_CNT * NUM_RCQ_RINGS - 2);
    C_ASSERT(BNX2X_MAX_MTU + ETH_HLEN + BNX2X_VLAN_SIZE <= BNX2X_MAX_BUFFER_SIZE);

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
    bp->fp.rx_buf_size = Adapter->BufferSize;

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

    for (i = 0; i < Adapter->BlockCount; i++)
    {
        if (!Bnx2xAllocateDma(Adapter, &Adapter->Blocks[i], BNX2X_BLOCK_SIZE, TRUE))
            return NDIS_STATUS_RESOURCES;
    }

    for (i = 0; i < BNX2X_LSO_BUFFERS; i++)
    {
        Buffer = &Adapter->LargeBuffers[i];
        if (!Bnx2xAllocateDma(Adapter, &Adapter->LargeBlocks[i], BNX2X_LSO_SIZE, TRUE))
            return NDIS_STATUS_RESOURCES;
        Buffer->Data = Adapter->LargeBlocks[i].Data;
        Buffer->Address = Adapter->LargeBlocks[i].Address;
        Buffer->Mdl = NdisAllocateMdl(Adapter->MiniportHandle, Buffer->Data, BNX2X_LSO_SIZE);
        if (Buffer->Mdl == NULL)
            return NDIS_STATUS_RESOURCES;
        Buffer->Next = Adapter->LargeFree;
        Adapter->LargeFree = Buffer;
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

    for (i = 0; i < Adapter->RxBufferCount; i++)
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
    for (i = 0; i < BNX2X_LSO_BUFFERS; i++)
    {
        if (Adapter->LargeBuffers[i].Mdl != NULL)
            NdisFreeMdl(Adapter->LargeBuffers[i].Mdl);
        Bnx2xFreeDma(Adapter, &Adapter->LargeBlocks[i], TRUE);
    }
    if (Adapter->RxPool != NULL)
        NdisFreeNetBufferListPool(Adapter->RxPool);

    for (i = 0; i < BNX2X_MAX_BLOCKS; i++)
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

/* CHECKSUMS ******************************************************************/

#define BNX2X_ETHERTYPE_IPV4    0x0800
#define BNX2X_ETHERTYPE_IPV6    0x86DD
#define BNX2X_ETHERTYPE_VLAN    0x8100
#define BNX2X_PROTOCOL_TCP      6
#define BNX2X_PROTOCOL_UDP      17

/* Where the headers of a frame are */
typedef struct _BNX2X_HEADERS
{
    ULONG L3;               /* The IP header */
    ULONG L4;               /* The TCP or UDP header */
    ULONG L4Length;         /* With the payload */
    UCHAR Protocol;
    BOOLEAN Ipv6;
    BOOLEAN Fragment;       /* An IPv4 fragment: no checksum of TCP or UDP */
} BNX2X_HEADERS, *PBNX2X_HEADERS;

static USHORT
Bnx2xGet16(
    _In_reads_(2) const UCHAR *Data)
{
    return (USHORT)(Data[0] << 8 | Data[1]);
}

static VOID
Bnx2xPut16(
    _Out_writes_(2) PUCHAR Data,
    _In_ USHORT Value)
{
    Data[0] = (UCHAR)(Value >> 8);
    Data[1] = (UCHAR)Value;
}

/* The one's complement sum of big-endian 16-bit words, not folded */
static ULONG
Bnx2xSum(
    _In_reads_(Length) const UCHAR *Data,
    _In_ ULONG Length,
    _In_ ULONG Sum)
{
    ULONG i;

    for (i = 0; i + 1 < Length; i += 2)
        Sum += Bnx2xGet16(Data + i);
    if (Length & 1)
        Sum += (ULONG)Data[Length - 1] << 8;
    /* Keep it from overflowing on 64 KB */
    return (Sum & 0xFFFF) + (Sum >> 16);
}

static USHORT
Bnx2xFold(
    _In_ ULONG Sum)
{
    while (Sum >> 16)
        Sum = (Sum & 0xFFFF) + (Sum >> 16);
    return (USHORT)Sum;
}

/* The TCP or UDP pseudo header of L4Length bytes */
static ULONG
Bnx2xPseudoHeader(
    _In_ const UCHAR *Data,
    _In_ PBNX2X_HEADERS Headers,
    _In_ ULONG L4Length)
{
    ULONG Sum;

    if (Headers->Ipv6)
        Sum = Bnx2xSum(Data + Headers->L3 + 8, 32, 0);
    else
        Sum = Bnx2xSum(Data + Headers->L3 + 12, 8, 0);
    return Sum + Headers->Protocol + (L4Length >> 16) + (L4Length & 0xFFFF);
}

static ULONG
Bnx2xChecksumOffset(
    _In_ UCHAR Protocol)
{
    return Protocol == BNX2X_PROTOCOL_TCP ? 16 : 6;
}

/**
 * @brief
 * Finds the IP and the TCP or UDP header. With Large, the lengths in the IP
 * header do not count: NDIS leaves them 0 for a large send.
 */
static BOOLEAN
Bnx2xParseHeaders(
    _In_reads_(Length) const UCHAR *Data,
    _In_ ULONG Length,
    _In_ BOOLEAN Large,
    _Out_ PBNX2X_HEADERS Headers)
{
    ULONG Offset = ETH_HLEN, HeaderLength, Total;
    USHORT Type;

    RtlZeroMemory(Headers, sizeof(*Headers));
    if (Length < ETH_HLEN)
        return FALSE;
    Type = Bnx2xGet16(Data + 12);
    if (Type == BNX2X_ETHERTYPE_VLAN && Length >= ETH_HLEN + BNX2X_VLAN_SIZE)
    {
        Type = Bnx2xGet16(Data + 16);
        Offset += BNX2X_VLAN_SIZE;
    }
    Headers->L3 = Offset;

    if (Type == BNX2X_ETHERTYPE_IPV4)
    {
        if (Length < Offset + 20 || (Data[Offset] >> 4) != 4)
            return FALSE;
        HeaderLength = (Data[Offset] & 0xF) * 4;
        Total = Large ? Length - Offset : Bnx2xGet16(Data + Offset + 2);
        if (HeaderLength < 20 || Total < HeaderLength || Offset + Total > Length)
            return FALSE;
        Headers->Protocol = Data[Offset + 9];
        Headers->Fragment = (Data[Offset + 6] & 0x3F) != 0 || Data[Offset + 7] != 0;
        Headers->L4 = Offset + HeaderLength;
        Headers->L4Length = Total - HeaderLength;
        return TRUE;
    }

    if (Type == BNX2X_ETHERTYPE_IPV6)
    {
        if (Length < Offset + 40 || (Data[Offset] >> 4) != 6)
            return FALSE;
        Total = Large ? Length - Offset - 40 : Bnx2xGet16(Data + Offset + 4);
        if (Offset + 40 + Total > Length)
            return FALSE;
        /* Extension headers are not offloaded: the next header must be it */
        Headers->Protocol = Data[Offset + 6];
        Headers->Ipv6 = TRUE;
        Headers->L4 = Offset + 40;
        Headers->L4Length = Total;
        return TRUE;
    }

    return FALSE;
}

/* What the device needs to know of a frame to send */
typedef struct _BNX2X_TX_FRAME
{
    UCHAR BdFlags;
    USHORT Tag;             /* With ETH_TX_BD_FLAGS_VLAN_MODE set */
    ULONG ParsingData;
    ULONG HeaderLength;     /* A large send: the headers, alone in the first BD */
    ULONG Payload;          /* A large send: its TCP payload */
} BNX2X_TX_FRAME, *PBNX2X_TX_FRAME;

/* The checksums the device does not do: an IPv4 header behind a tag */
static VOID
Bnx2xSoftwareChecksums(
    _Inout_ PUCHAR Data,
    _In_ PBNX2X_HEADERS Headers,
    _In_ BOOLEAN IpHeader,
    _In_ BOOLEAN Transport)
{
    PUCHAR Field;
    USHORT Checksum;

    if (IpHeader)
    {
        Field = Data + Headers->L3 + 10;
        Bnx2xPut16(Field, 0);
        Bnx2xPut16(Field, (USHORT)~Bnx2xFold(Bnx2xSum(Data + Headers->L3, Headers->L4 - Headers->L3, 0)));
    }
    if (Transport)
    {
        Field = Data + Headers->L4 + Bnx2xChecksumOffset(Headers->Protocol);
        Bnx2xPut16(Field, 0);
        Checksum = (USHORT)~Bnx2xFold(Bnx2xSum(Data + Headers->L4, Headers->L4Length,
                                               Bnx2xPseudoHeader(Data, Headers, Headers->L4Length)));
        if (Checksum == 0 && Headers->Protocol == BNX2X_PROTOCOL_UDP)
            Checksum = 0xFFFF;
        Bnx2xPut16(Field, Checksum);
    }
}

/**
 * @brief
 * Has the device compute the TCP or UDP checksum. As Linux does for
 * CHECKSUM_PARTIAL, the checksum field holds the sum of the pseudo header.
 */
static VOID
Bnx2xOffloadTransport(
    _Inout_ PUCHAR Data,
    _In_ PBNX2X_HEADERS Headers,
    _In_ ULONG L4Length,
    _Inout_ PBNX2X_TX_FRAME Frame)
{
    Bnx2xPut16(Data + Headers->L4 + Bnx2xChecksumOffset(Headers->Protocol),
               Bnx2xFold(Bnx2xPseudoHeader(Data, Headers, L4Length)));

    Frame->BdFlags |= ETH_TX_BD_FLAGS_L4_CSUM;
    if (Headers->Ipv6)
        Frame->BdFlags |= ETH_TX_BD_FLAGS_IPV6;
    if (Headers->Protocol == BNX2X_PROTOCOL_UDP)
        Frame->BdFlags |= ETH_TX_BD_FLAGS_IS_UDP;

    Frame->ParsingData |= ((Headers->L4 >> 1) << ETH_TX_PARSE_BD_E2_L4_HDR_START_OFFSET_W_SHIFT) &
                          ETH_TX_PARSE_BD_E2_L4_HDR_START_OFFSET_W;
    if (Headers->Protocol == BNX2X_PROTOCOL_TCP)
    {
        Frame->ParsingData |= ((Data[Headers->L4 + 12] >> 4) << ETH_TX_PARSE_BD_E2_TCP_HDR_LENGTH_DW_SHIFT) &
                              ETH_TX_PARSE_BD_E2_TCP_HDR_LENGTH_DW;
    }
}

/* The checksums of NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO that are enabled */
static VOID
Bnx2xChecksumFrame(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ PNET_BUFFER_LIST Nbl,
    _Inout_ PUCHAR Data,
    _In_ ULONG Length,
    _Inout_ PBNX2X_TX_FRAME Frame)
{
    NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Info;
    ULONG Offloads = Adapter->Offloads;
    BNX2X_HEADERS Headers;
    BOOLEAN IpHeader = FALSE, Transport = FALSE;

    Info.Value = NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo);
    if (!Info.Transmit.IsIPv4 && !Info.Transmit.IsIPv6)
        return;
    if (!Bnx2xParseHeaders(Data, Length, FALSE, &Headers) || Headers.Ipv6 != !!Info.Transmit.IsIPv6)
        return;

    if (!Headers.Ipv6 && Info.Transmit.IpHeaderChecksum && (Offloads & BNX2X_TX_IP4))
        IpHeader = TRUE;

    if (!Headers.Fragment &&
        ((Info.Transmit.TcpChecksum && Headers.Protocol == BNX2X_PROTOCOL_TCP &&
          Headers.L4Length >= 20 &&
          (Offloads & (Headers.Ipv6 ? BNX2X_TX_TCP6 : BNX2X_TX_TCP4))) ||
         (Info.Transmit.UdpChecksum && Headers.Protocol == BNX2X_PROTOCOL_UDP &&
          Headers.L4Length >= 8 &&
          (Offloads & (Headers.Ipv6 ? BNX2X_TX_UDP6 : BNX2X_TX_UDP4)))))
    {
        Transport = TRUE;
    }

    /* The device finds the IP header after a tag it inserts, not one in the frame */
    if (Headers.L3 != ETH_HLEN)
    {
        Bnx2xSoftwareChecksums(Data, &Headers, IpHeader, Transport);
        return;
    }

    if (IpHeader)
    {
        Bnx2xPut16(Data + Headers.L3 + 10, 0);
        Frame->BdFlags |= ETH_TX_BD_FLAGS_IP_CSUM;
    }
    if (Transport)
        Bnx2xOffloadTransport(Data, &Headers, Headers.L4Length, Frame);
}

/**
 * @brief
 * Sets up a large send of NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO:
 * the device cuts the TCP payload in pieces of the MSS and fixes the length,
 * the ID and the checksum of each IP header, and the sequence number, the flags
 * and the checksum of each TCP header. Returns FALSE if it can't be sent.
 */
static BOOLEAN
Bnx2xLargeSend(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ PNET_BUFFER_LIST Nbl,
    _Inout_ PUCHAR Data,
    _In_ ULONG Length,
    _Inout_ PBNX2X_TX_FRAME Frame)
{
    NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO Info;
    ULONG Offloads = Adapter->Offloads, Mss, TcpLength;
    BNX2X_HEADERS Headers;
    BOOLEAN Ipv6;

    Info.Value = NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo);
    Mss = Info.LsoV1Transmit.MSS;
    if (Info.Transmit.Type == NDIS_TCP_LARGE_SEND_OFFLOAD_V1_TYPE)
    {
        Ipv6 = FALSE;
        if (!(Offloads & BNX2X_LSO1))
            return FALSE;
    }
    else
    {
        Ipv6 = Info.LsoV2Transmit.IPVersion == NDIS_TCP_LARGE_SEND_OFFLOAD_IPv6;
        if (!(Offloads & (Ipv6 ? BNX2X_LSO2_6 : BNX2X_LSO2_4)))
            return FALSE;
    }

    /* No tag in the frame, TCP where NDIS says */
    if (!Bnx2xParseHeaders(Data, Length, TRUE, &Headers) || Headers.Ipv6 != Ipv6 ||
        Headers.L3 != ETH_HLEN || Headers.Protocol != BNX2X_PROTOCOL_TCP || Headers.Fragment ||
        Headers.L4 != Info.LsoV1Transmit.TcpHeaderOffset || Headers.L4Length < 20)
    {
        return FALSE;
    }
    TcpLength = (Data[Headers.L4 + 12] >> 4) * 4;
    if (TcpLength < 20 || TcpLength > Headers.L4Length)
        return FALSE;

    Frame->HeaderLength = Headers.L4 + TcpLength;
    Frame->Payload = Length - Frame->HeaderLength;
    if (Mss == 0 || Mss > Adapter->Mtu - (Frame->HeaderLength - ETH_HLEN) ||
        Frame->Payload > BNX2X_LSO_MAX_OFFLOAD)
    {
        return FALSE;
    }

    /* The lengths of the whole, as Linux has them */
    if (Ipv6)
    {
        Bnx2xPut16(Data + Headers.L3 + 4, (USHORT)Headers.L4Length);
    }
    else
    {
        Bnx2xPut16(Data + Headers.L3 + 2, (USHORT)(Length - Headers.L3));
        Bnx2xPut16(Data + Headers.L3 + 10, 0);
        Frame->BdFlags |= ETH_TX_BD_FLAGS_IP_CSUM;
    }

    Bnx2xOffloadTransport(Data, &Headers, Headers.L4Length, Frame);
    Frame->BdFlags |= ETH_TX_BD_FLAGS_SW_LSO;
    Frame->ParsingData |= (Mss << ETH_TX_PARSE_BD_E2_LSO_MSS_SHIFT) & ETH_TX_PARSE_BD_E2_LSO_MSS;
    Adapter->TxLargeSends++;
    return TRUE;
}

/**
 * @brief
 * The 802.1Q tag of NDIS_NET_BUFFER_LIST_8021Q_INFO, or of the VLAN ID that
 * is set. Returns FALSE for a VLAN the adapter is not in.
 */
static BOOLEAN
Bnx2xTagFrame(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ PNET_BUFFER_LIST Nbl,
    _Inout_ PBNX2X_TX_FRAME Frame)
{
    NDIS_NET_BUFFER_LIST_8021Q_INFO Info;
    ULONG VlanId = Adapter->VlanId, Priority, Tag;

    Info.Value = NET_BUFFER_LIST_INFO(Nbl, Ieee8021QNetBufferListInfo);
    Priority = (Adapter->PriorityVlan & BNX2X_PRIORITY) ? Info.TagHeader.UserPriority : 0;
    if (Info.TagHeader.VlanId != 0)
    {
        if (!(Adapter->PriorityVlan & BNX2X_VLAN) || (VlanId != 0 && VlanId != Info.TagHeader.VlanId))
            return FALSE;
        VlanId = Info.TagHeader.VlanId;
    }

    Tag = Priority << 13 | Info.TagHeader.CanonicalFormatId << 12 | VlanId;
    if (Tag != 0)
    {
        Frame->Tag = (USHORT)Tag;
        Frame->BdFlags |= X_ETH_OUTBAND_VLAN << ETH_TX_BD_FLAGS_VLAN_MODE_SHIFT;
    }
    return TRUE;
}

/* TRANSMIT *******************************************************************/

/* Copies a frame of Length bytes */
static BOOLEAN
Bnx2xCopyFrame(
    _In_ PNET_BUFFER NetBuffer,
    _Out_writes_(Length) PUCHAR Data,
    _In_ ULONG Length)
{
    PMDL Mdl = NET_BUFFER_CURRENT_MDL(NetBuffer);
    ULONG Offset = NET_BUFFER_CURRENT_MDL_OFFSET(NetBuffer);
    ULONG Copied, Part;
    PUCHAR Source;

    for (Copied = 0; Copied < Length; Copied += Part, Mdl = Mdl->Next, Offset = 0)
    {
        if (Mdl == NULL)
            return FALSE;
        Part = min(MmGetMdlByteCount(Mdl) - Offset, Length - Copied);
        if (Part == 0)
            continue;
        Source = MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority);
        if (Source == NULL)
            return FALSE;
        RtlCopyMemory(Data + Copied, Source + Offset, Part);
    }
    return TRUE;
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

/* A large send wants this, the TCP payload it sent */
#define BNX2X_NB_PAYLOAD(Nb)  (*(ULONG_PTR *)&NET_BUFFER_MINIPORT_RESERVED(Nb)[0])

static BOOLEAN
Bnx2xIsLargeSend(
    _In_ PNET_BUFFER_LIST Nbl)
{
    NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO Info;

    Info.Value = NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo);
    return Info.LsoV1Transmit.MSS != 0;
}

/* After the last NET_BUFFER of a large send: what NDIS wants to know of it */
static VOID
Bnx2xLargeSendDone(
    _In_ PNET_BUFFER_LIST Nbl)
{
    NDIS_TCP_LARGE_SEND_OFFLOAD_NET_BUFFER_LIST_INFO Info;
    ULONG Type;

    Info.Value = NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo);
    Type = Info.Transmit.Type;
    Info.Value = NULL;
    Info.Transmit.Type = Type;
    if (Type == NDIS_TCP_LARGE_SEND_OFFLOAD_V1_TYPE && NET_BUFFER_LIST_STATUS(Nbl) == NDIS_STATUS_SUCCESS)
        Info.LsoV1TransmitComplete.TcpPayload = (ULONG)BNX2X_NB_PAYLOAD(NET_BUFFER_LIST_FIRST_NB(Nbl));
    NET_BUFFER_LIST_INFO(Nbl, TcpLargeSendNetBufferListInfo) = Info.Value;
}

/**
 * @brief
 * Copies a frame to send into Buffer and works out its BDs. Returns its length,
 * or 0 if it can't be sent.
 */
static ULONG
Bnx2xPrepareFrame(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ PNET_BUFFER_LIST Nbl,
    _In_ PNET_BUFFER NetBuffer,
    _In_ BOOLEAN Large,
    _Out_ PUCHAR Data,
    _Out_ PBNX2X_TX_FRAME Frame)
{
    ULONG Length = NET_BUFFER_DATA_LENGTH(NetBuffer);

    RtlZeroMemory(Frame, sizeof(*Frame));
    if (Length < BNX2X_HEADER_SIZE ||
        Length > (Large ? BNX2X_LSO_SIZE : Adapter->Mtu + BNX2X_HEADER_SIZE + BNX2X_VLAN_SIZE) ||
        !Bnx2xCopyFrame(NetBuffer, Data, Length) ||
        !Bnx2xTagFrame(Adapter, Nbl, Frame))
    {
        return 0;
    }

    if (Large)
    {
        if (!Bnx2xLargeSend(Adapter, Nbl, Data, Length, Frame))
            return 0;
        BNX2X_NB_PAYLOAD(NET_BUFFER_LIST_FIRST_NB(Nbl)) += Frame->Payload;
    }
    else
    {
        Bnx2xChecksumFrame(Adapter, Nbl, Data, Length, Frame);
    }

    if (Length < BNX2X_MIN_FRAME)
    {
        RtlZeroMemory(Data + Length, BNX2X_MIN_FRAME - Length);
        Length = BNX2X_MIN_FRAME;
    }
    return Length;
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
    struct eth_tx_bd *tx_data_bd;
    BNX2X_TX_FRAME Frame;
    PNET_BUFFER_LIST Nbl;
    PNET_BUFFER NetBuffer;
    PBNX2X_BUFFER Slot, Buffer;
    ULONG Length, Kind, FirstLength;
    u16 bd_prod, nbd;
    BOOLEAN Large, Kick = FALSE;

    while ((Nbl = Adapter->TxPending.Head) != NULL &&
           (USHORT)(fp->tx_pkt_prod - fp->tx_pkt_cons) < BNX2X_TX_COUNT &&
           Bnx2xTxUsed(fp) + BNX2X_TX_MAX_BDS <= BNX2X_TX_MAX_USED)
    {
        NetBuffer = BNX2X_NBL_NEXT(Nbl);
        Slot = &Adapter->TxBuffers[fp->tx_pkt_prod % BNX2X_TX_COUNT];

        /* A large send that does not fit a buffer waits for a large one */
        Large = Bnx2xIsLargeSend(Nbl);
        Buffer = Slot;
        if (Large && NET_BUFFER_DATA_LENGTH(NetBuffer) > Adapter->BufferSize)
        {
            if (Adapter->LargeFree == NULL)
                break;
            Buffer = Adapter->LargeFree;
        }

        /* Take it off the queue with its last frame: it can be completed then */
        if (NetBuffer == NET_BUFFER_LIST_FIRST_NB(Nbl))
            BNX2X_NB_PAYLOAD(NetBuffer) = 0;
        BNX2X_NBL_NEXT(Nbl) = NET_BUFFER_NEXT_NB(NetBuffer);
        if (BNX2X_NBL_NEXT(Nbl) == NULL)
            Adapter->TxPending.Head = NET_BUFFER_LIST_NEXT_NBL(Nbl);

        Length = Bnx2xPrepareFrame(Adapter, Nbl, NetBuffer, Large, Buffer->Data, &Frame);
        if (Length == 0)
        {
            NET_BUFFER_LIST_STATUS(Nbl) = NDIS_STATUS_INVALID_PACKET;
            Adapter->TxErrors++;
        }
        if (Large && BNX2X_NBL_NEXT(Nbl) == NULL)
            Bnx2xLargeSendDone(Nbl);
        if (Length == 0)
        {
            Bnx2xCompleteNetBuffer(Nbl, Done);
            continue;
        }

        if (Buffer != Slot)
        {
            Adapter->LargeFree = Buffer->Next;
            Slot->Large = Buffer;
        }

        Kind = Bnx2xFrameKind(Buffer->Data);
        Adapter->TxFrames[Kind]++;
        Adapter->TxBytes[Kind] += Length;
        KeFlushIoBuffers(Buffer->Mdl, FALSE, TRUE);
        Slot->NetBufferList = Nbl;

        /* The start BD, with the frame or its headers */
        FirstLength = (Frame.BdFlags & ETH_TX_BD_FLAGS_SW_LSO) && Length > Frame.HeaderLength ?
                      Frame.HeaderLength : Length;
        bd_prod = TX_BD(fp->tx_bd_prod);
        tx_start_bd = &fp->tx_desc_ring[bd_prod].start_bd;
        RtlZeroMemory(tx_start_bd, sizeof(*tx_start_bd));
        tx_start_bd->bd_flags.as_bitfield = ETH_TX_BD_FLAGS_START_BD | Frame.BdFlags;
        tx_start_bd->general_data = 1 << ETH_TX_START_BD_HDR_NBDS_SHIFT;
        if (Frame.BdFlags & ETH_TX_BD_FLAGS_VLAN_MODE)
            tx_start_bd->vlan_or_ethertype = cpu_to_le16(Frame.Tag);
        else
            tx_start_bd->vlan_or_ethertype = cpu_to_le16(fp->tx_pkt_prod);
        tx_start_bd->addr_hi = cpu_to_le32(U64_HI(Buffer->Address.QuadPart));
        tx_start_bd->addr_lo = cpu_to_le32(U64_LO(Buffer->Address.QuadPart));
        tx_start_bd->nbytes = cpu_to_le16((u16)FirstLength);
        nbd = 2;

        /* The parsing BD: the offloads, the kind of destination */
        bd_prod = TX_BD(NEXT_TX_IDX(bd_prod));
        pbd_e2 = &fp->tx_desc_ring[bd_prod].parse_bd_e2;
        RtlZeroMemory(pbd_e2, sizeof(*pbd_e2));
        SET_FLAG(Frame.ParsingData, ETH_TX_PARSE_BD_E2_ETH_ADDR_TYPE,
                 Kind == BNX2X_DIRECTED ? UNICAST_ADDRESS :
                 Kind == BNX2X_BROADCAST ? BROADCAST_ADDRESS : MULTICAST_ADDRESS);
        pbd_e2->parsing_data = cpu_to_le32(Frame.ParsingData);

        /* The payload of a large send, as Linux bnx2x_tx_split puts it */
        if (FirstLength != Length)
        {
            bd_prod = TX_BD(NEXT_TX_IDX(bd_prod));
            tx_data_bd = &fp->tx_desc_ring[bd_prod].reg_bd;
            RtlZeroMemory(tx_data_bd, sizeof(*tx_data_bd));
            tx_data_bd->addr_hi = cpu_to_le32(U64_HI(Buffer->Address.QuadPart + FirstLength));
            tx_data_bd->addr_lo = cpu_to_le32(U64_LO(Buffer->Address.QuadPart + FirstLength));
            tx_data_bd->nbytes = cpu_to_le16((u16)(Length - FirstLength));
            tx_data_bd->total_pkt_bytes = cpu_to_le16((u16)Length);
            nbd++;
        }

        tx_start_bd->nbd = cpu_to_le16(nbd);
        bd_prod = TX_BD(NEXT_TX_IDX(bd_prod));
        if (TX_BD_POFF(bd_prod) < nbd)
            nbd++;

        fp->tx_pkt_prod++;
        fp->tx_db.data.prod += nbd;
        fp->tx_bd_prod += nbd;
        Slot->BdAfter = fp->tx_bd_prod;
        Kick = TRUE;
    }

    if (Kick)
    {
        /* The BDs are in memory before the doorbell rings */
        KeMemoryBarrier();
        DOORBELL_RELAXED(bp, fp->cid, fp->tx_db.raw);
    }
}

/* A frame is sent, or will never be: its slot is free again */
static VOID
Bnx2xFreeTransmit(
    _In_ PBNX2X_ADAPTER Adapter,
    _Inout_ PBNX2X_BUFFER Slot)
{
    if (Slot->Large != NULL)
    {
        Slot->Large->Next = Adapter->LargeFree;
        Adapter->LargeFree = Slot->Large;
        Slot->Large = NULL;
    }
    Slot->NetBufferList = NULL;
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
        Bnx2xFreeTransmit(Adapter, Buffer);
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
        Bnx2xFreeTransmit(Adapter, Buffer);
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
    for (i = 0; i < Adapter->RxPosted && Adapter->RxFree != NULL; i++)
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
 * What the CQE says of a received frame: its checksums, as Linux
 * bnx2x_csum_validate and FreeBSD bxe_rxeof read them, and its stripped tag.
 * Returns FALSE for a VLAN the adapter is not in.
 */
static BOOLEAN
Bnx2xReceiveInfo(
    _In_ PBNX2X_ADAPTER Adapter,
    _In_ struct eth_fast_path_rx_cqe *cqe_fp,
    _Out_ PNDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Checksum,
    _Out_ PNDIS_NET_BUFFER_LIST_8021Q_INFO Ieee8021Q)
{
    ULONG Offloads = Adapter->Offloads, VlanId;
    u16 pars_flags = le16_to_cpu(cqe_fp->pars_flags.flags), Tag;
    ULONG OverEthernet = (pars_flags & PARSING_FLAGS_OVER_ETHERNET_PROTOCOL) >>
                         PARSING_FLAGS_OVER_ETHERNET_PROTOCOL_SHIFT;
    ULONG OverIp = (pars_flags & PARSING_FLAGS_OVER_IP_PROTOCOL) >> PARSING_FLAGS_OVER_IP_PROTOCOL_SHIFT;
    BOOLEAN Ipv6 = OverEthernet == PRS_FLAG_OVERETH_IPV6, Bad;

    Checksum->Value = NULL;
    Ieee8021Q->Value = NULL;

    if (pars_flags & PARSING_FLAGS_VLAN)
    {
        Tag = le16_to_cpu(cqe_fp->vlan_tag);
        VlanId = Tag & 0xFFF;
        if (VlanId != 0 &&
            (!(Adapter->PriorityVlan & BNX2X_VLAN) || (Adapter->VlanId != 0 && Adapter->VlanId != VlanId)))
        {
            return FALSE;
        }
        Ieee8021Q->TagHeader.VlanId = VlanId;
        Ieee8021Q->TagHeader.CanonicalFormatId = (Tag >> 12) & 1;
        if (Adapter->PriorityVlan & BNX2X_PRIORITY)
            Ieee8021Q->TagHeader.UserPriority = Tag >> 13;
    }

    if (OverEthernet == PRS_FLAG_OVERETH_IPV4 && (Offloads & BNX2X_RX_IP4) &&
        !(cqe_fp->status_flags & ETH_FAST_PATH_RX_CQE_IP_XSUM_NO_VALIDATION_FLG))
    {
        Bad = !!(cqe_fp->type_error_flags & ETH_FAST_PATH_RX_CQE_IP_BAD_XSUM_FLG);
        Checksum->Receive.IpChecksumFailed = Bad;
        Checksum->Receive.IpChecksumSucceeded = !Bad;
        if (Bad)
            Adapter->RxChecksumErrors++;
    }

    if ((OverEthernet == PRS_FLAG_OVERETH_IPV4 || Ipv6) &&
        !(cqe_fp->status_flags & ETH_FAST_PATH_RX_CQE_L4_XSUM_NO_VALIDATION_FLG))
    {
        Bad = !!(cqe_fp->type_error_flags & ETH_FAST_PATH_RX_CQE_L4_BAD_XSUM_FLG);
        if (OverIp == PRS_FLAG_OVERIP_TCP && (Offloads & (Ipv6 ? BNX2X_RX_TCP6 : BNX2X_RX_TCP4)))
        {
            Checksum->Receive.TcpChecksumFailed = Bad;
            Checksum->Receive.TcpChecksumSucceeded = !Bad;
            if (Bad)
                Adapter->RxChecksumErrors++;
        }
        else if (OverIp == PRS_FLAG_OVERIP_UDP && (Offloads & (Ipv6 ? BNX2X_RX_UDP6 : BNX2X_RX_UDP4)))
        {
            Checksum->Receive.UdpChecksumFailed = Bad;
            Checksum->Receive.UdpChecksumSucceeded = !Bad;
            if (Bad)
                Adapter->RxChecksumErrors++;
        }
    }
    return TRUE;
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
    NDIS_TCP_IP_CHECKSUM_NET_BUFFER_LIST_INFO Checksum;
    NDIS_NET_BUFFER_LIST_8021Q_INFO Ieee8021Q;
    ULONG Length, Pad, Kind, MaxLength, Done = 0;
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
        /* A tag the chip left in the frame does not count */
        KeFlushIoBuffers(Buffer->Mdl, TRUE, TRUE);
        MaxLength = Adapter->Mtu + BNX2X_HEADER_SIZE;
        if (!(le16_to_cpu(cqe_fp->pars_flags.flags) & PARSING_FLAGS_VLAN) &&
            Length >= BNX2X_HEADER_SIZE && Pad + BNX2X_HEADER_SIZE <= Adapter->BufferSize &&
            Buffer->Data[Pad + 12] == 0x81 && Buffer->Data[Pad + 13] == 0x00)
        {
            MaxLength += BNX2X_VLAN_SIZE;
        }

        if (!CQE_TYPE_FAST(CQE_TYPE(cqe_fp_flags)) || (cqe_fp_flags & BNX2X_RX_ERROR_FLAGS) ||
            Length < BNX2X_HEADER_SIZE || Length > MaxLength || Pad + Length > Adapter->BufferSize)
        {
            Adapter->RxErrors++;
            Bnx2xPostBuffer(Adapter, bd_prod, Buffer);
        }
        else if (!Bnx2xReceiveInfo(Adapter, cqe_fp, &Checksum, &Ieee8021Q))
        {
            /* Another VLAN's */
            Adapter->RxVlanDropped++;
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
            NET_BUFFER_LIST_INFO(Nbl, TcpIpChecksumNetBufferListInfo) = Checksum.Value;
            NET_BUFFER_LIST_INFO(Nbl, Ieee8021QNetBufferListInfo) = Ieee8021Q.Value;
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
        NdisAdjustMdlLength(Buffer->Mdl, Adapter->BufferSize);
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
