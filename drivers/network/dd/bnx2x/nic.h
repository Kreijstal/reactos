/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Definitions of the NDIS miniport
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

#include "bnx2x.h"
#include <ndis.h>
#include <zlib.h>
#include "offload.h"

#define BNX2X_TAG               'x2xB'
#define BNX2X_FIRMWARE_NAME     L"bnx2x-e2-7.13.21.0.fw"

#define BNX2X_MTU               ETH_DATA_LEN        /* The default */
#define BNX2X_MAX_MTU           9000
#define BNX2X_HEADER_SIZE       ETH_HLEN
#define BNX2X_VLAN_SIZE         4
#define BNX2X_MIN_FRAME         60      /* Without the checksum */
#define BNX2X_MAX_LINK_SPEED    10000000000ULL

/* Buffers hold a frame of the MTU, as Linux bnx2x_set_rx_buf_size sizes them */
#define BNX2X_BUFFER_SIZE       2048
#define BNX2X_BUFFER_OVERHEAD   (BNX2X_FW_RX_ALIGN_START + IP_HEADER_ALIGNMENT_PADDING + \
                                 ETH_OVERHEAD + BNX2X_FW_RX_ALIGN_END)
#define BNX2X_ALIGN(x, a)       (((x) + (a) - 1) & ~((a) - 1))
#define BNX2X_MAX_BUFFER_SIZE   BNX2X_ALIGN(BNX2X_MAX_MTU + BNX2X_BUFFER_OVERHEAD, 64)

/* A packet takes two to three BDs, four where the ring wraps; one page of BDs */
#define BNX2X_TX_COUNT          128
#define BNX2X_TX_MAX_USED       (MAX_TX_DESC_CNT * NUM_TX_RINGS - 2)
#define BNX2X_TX_MAX_BDS        4
/* More than the ring holds, as protocols may keep some for a while. With
 * jumbo frames, half as many. */
#define BNX2X_RX_BUFFERS        1024
#define BNX2X_RX_BUFFERS_JUMBO  512
#define BNX2X_RX_BUDGET         256
#define BNX2X_MAX_MULTICAST     32

/* Buffers come in blocks of physically contiguous memory */
#define BNX2X_BLOCK_SIZE        0x10000
#define BNX2X_MAX_BLOCKS        \
    ((BNX2X_TX_COUNT + BNX2X_RX_BUFFERS_JUMBO) / (BNX2X_BLOCK_SIZE / BNX2X_MAX_BUFFER_SIZE) + 1)

/* Large sends are copied to buffers of a block each */
#define BNX2X_LSO_BUFFERS       16
#define BNX2X_LSO_SIZE          BNX2X_BLOCK_SIZE
#define BNX2X_LSO_MAX_OFFLOAD   64000   /* TCP payload, as NDIS counts MaxOffLoadSize */
#define BNX2X_LSO_MIN_SEGMENTS  2

/* Task offloads, as bits of BNX2X_ADAPTER::Offloads */
#define BNX2X_TX_IP4            0x0001
#define BNX2X_RX_IP4            0x0002
#define BNX2X_TX_TCP4           0x0004
#define BNX2X_RX_TCP4           0x0008
#define BNX2X_TX_UDP4           0x0010
#define BNX2X_RX_UDP4           0x0020
#define BNX2X_TX_TCP6           0x0040
#define BNX2X_RX_TCP6           0x0080
#define BNX2X_TX_UDP6           0x0100
#define BNX2X_RX_UDP6           0x0200
#define BNX2X_LSO1              0x0400
#define BNX2X_LSO2_4            0x0800
#define BNX2X_LSO2_6            0x1000
#define BNX2X_ALL_OFFLOADS      0x1FFF

/* *PriorityVLANTag */
#define BNX2X_PRIORITY          0x1
#define BNX2X_VLAN              0x2

/* The QM's ILT lines: 16 pages of 4 KB */
#define BNX2X_QM_LINES          (BNX2X_ILT_LINES - 1)

#define BNX2X_SUPPORTED_FILTERS (NDIS_PACKET_TYPE_DIRECTED | \
                                 NDIS_PACKET_TYPE_MULTICAST | \
                                 NDIS_PACKET_TYPE_ALL_MULTICAST | \
                                 NDIS_PACKET_TYPE_BROADCAST | \
                                 NDIS_PACKET_TYPE_PROMISCUOUS)

#define BNX2X_MAC_OPTIONS       (NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | \
                                 NDIS_MAC_OPTION_TRANSFERS_NOT_PEND | \
                                 NDIS_MAC_OPTION_NO_LOOPBACK)

typedef struct _BNX2X_BUFFER
{
    PUCHAR Data;
    NDIS_PHYSICAL_ADDRESS Address;
    PMDL Mdl;
    PNET_BUFFER_LIST NetBufferList;     /* Receive: its own. Transmit: the one being sent. */
    struct _BNX2X_BUFFER *Large;        /* Transmit: the large send buffer it used */
    USHORT BdAfter;                     /* Transmit: tx_bd_prod after the frame */
    struct _BNX2X_BUFFER *Next;         /* Receive, while free */
} BNX2X_BUFFER, *PBNX2X_BUFFER;

/* Memory the device reads or writes */
typedef struct _BNX2X_DMA
{
    PVOID Data;
    NDIS_PHYSICAL_ADDRESS Address;
    ULONG Length;
} BNX2X_DMA, *PBNX2X_DMA;

/* A list of NET_BUFFER_LISTs */
typedef struct _BNX2X_NBL_QUEUE
{
    PNET_BUFFER_LIST Head;
    PNET_BUFFER_LIST Tail;
} BNX2X_NBL_QUEUE, *PBNX2X_NBL_QUEUE;

typedef struct _BNX2X_ADAPTER
{
    struct bnx2x Bp;
    struct bnx2x_ilt Ilt;
    struct ilt_line IltLines[BNX2X_ILT_LINES];
    NDIS_HANDLE MiniportHandle;
    NDIS_HANDLE InterruptHandle;
    PVOID Registers;
    ULONG RegisterLength;
    PVOID Doorbells;
    ULONG DoorbellLength;
    BOOLEAN MessageInterrupts;
    BOOLEAN MsiX;

    UCHAR PermanentAddress[ETH_ALEN];
    UCHAR CurrentAddress[ETH_ALEN];

    /* Taken by whoever loads, unloads or sends ramrods */
    KEVENT HwMutex;

    /* NDIS lets the adapter run (it is not paused) */
    BOOLEAN Running;
    /* The chip is loaded: its firmware runs and the queue is set up */
    BOOLEAN Loaded;
    /* The rings may be used. Changed with TxLock and RxLock held. */
    BOOLEAN Ready;

    /* The thread that does the slow path, the link and the bootcode's pulse */
    PKTHREAD Thread;
    KEVENT ThreadEvent;
    BOOLEAN ThreadStop;
    volatile LONG SlowPathPending;
    ULONG MissedSlowPath;           /* default SB handled without an interrupt */
    volatile LONG FilterChanged;
    volatile LONG PendingStatus;
    volatile LONG Interrupts;
    LONG InterruptsSeen;
    ULONG Quiet;
    BOOLEAN Polling;
    ULONG64 LastPulse;
    BOOLEAN LoadFailed;
    BOOLEAN LinkUp;
    ULONG IndicatedSpeed;
    BOOLEAN IndicatedLinkUp;
    BOOLEAN IndicatedOnce;

    /* DMA memory of the chip */
    BNX2X_DMA Slowpath;
    BNX2X_DMA DefaultStatusBlock;
    BNX2X_DMA Spq;
    BNX2X_DMA EventQueue;
    BNX2X_DMA Context;
    BNX2X_DMA QmPages;
    BNX2X_DMA Gunzip;
    BNX2X_DMA StatusBlock;
    BNX2X_DMA RxRing;
    BNX2X_DMA RcqRing;
    BNX2X_DMA TxRing;

    /* The firmware file */
    PUCHAR Firmware;
    ULONG FirmwareLength;

    /* Transmit, protected by TxLock */
    KSPIN_LOCK TxLock;
    BNX2X_NBL_QUEUE TxPending;          /* Wait for room in the ring */
    BNX2X_BUFFER TxBuffers[BNX2X_TX_COUNT];

    /* Receive, protected by RxLock */
    KSPIN_LOCK RxLock;
    PBNX2X_BUFFER RxSlots[NUM_RX_BD];   /* The buffer of each BD */
    PBNX2X_BUFFER RxFree;
    ULONG RxIndicated;                  /* Buffers that protocols have */
    NDIS_HANDLE RxPool;
    BNX2X_BUFFER RxBuffers[BNX2X_RX_BUFFERS];  /* RxBufferCount of them */

    BNX2X_DMA Blocks[BNX2X_MAX_BLOCKS];
    ULONG BlockCount;

    /* Large sends, protected by TxLock */
    PBNX2X_BUFFER LargeFree;
    BNX2X_BUFFER LargeBuffers[BNX2X_LSO_BUFFERS];
    BNX2X_DMA LargeBlocks[BNX2X_LSO_BUFFERS];

    /* The configuration */
    ULONG Mtu;                          /* *JumboPacket less the Ethernet header */
    ULONG BufferSize;
    ULONG RxBufferCount;
    ULONG RxPosted;
    ULONG PriorityVlan;                 /* *PriorityVLANTag: BNX2X_PRIORITY, BNX2X_VLAN */
    volatile ULONG VlanId;              /* VlanID, OID_GEN_VLAN_ID */
    volatile ULONG Offloads;            /* Enabled ones; OID_TCP_OFFLOAD_PARAMETERS */

    ULONG PacketFilter;
    ULONG Lookahead;
    ULONG MulticastCount;
    UCHAR MulticastList[BNX2X_MAX_MULTICAST][ETH_ALEN];

    /* Indexed by BNX2X_DIRECTED, BNX2X_MULTICAST and BNX2X_BROADCAST */
    ULONG64 TxFrames[3];
    ULONG64 TxBytes[3];
    ULONG64 RxFrames[3];
    ULONG64 RxBytes[3];
    ULONG64 TxErrors;
    ULONG64 RxErrors;
    ULONG64 RxNoBuffer;
    ULONG64 RxChecksumErrors;
    ULONG64 RxVlanDropped;
    ULONG64 TxLargeSends;
} BNX2X_ADAPTER, *PBNX2X_ADAPTER;

#define BNX2X_DIRECTED    0
#define BNX2X_MULTICAST   1
#define BNX2X_BROADCAST   2

#define Bnx2xFromBp(bp) CONTAINING_RECORD((bp), BNX2X_ADAPTER, Bp)

/* data.c */
VOID Bnx2xSizeBuffers(PBNX2X_ADAPTER Adapter);
NDIS_STATUS Bnx2xAllocateMemory(PBNX2X_ADAPTER Adapter);
VOID Bnx2xFreeMemory(PBNX2X_ADAPTER Adapter);
VOID Bnx2xPrepareRings(PBNX2X_ADAPTER Adapter);
VOID Bnx2xStartDataPath(PBNX2X_ADAPTER Adapter);
VOID Bnx2xStopDataPath(PBNX2X_ADAPTER Adapter);
VOID Bnx2xFlushTransmits(PBNX2X_ADAPTER Adapter, NDIS_STATUS Status);
VOID Bnx2xProcessQueues(PBNX2X_ADAPTER Adapter);

MINIPORT_SEND_NET_BUFFER_LISTS Bnx2xSendNetBufferLists;
MINIPORT_RETURN_NET_BUFFER_LISTS Bnx2xReturnNetBufferLists;
MINIPORT_CANCEL_SEND Bnx2xCancelSend;

/* oid.c */
VOID Bnx2xFillOffload(PBNX2X_ADAPTER Adapter, PNDIS_OFFLOAD Offload, ULONG Offloads);
ULONG Bnx2xMacOptions(PBNX2X_ADAPTER Adapter);

extern const NDIS_OID Bnx2xSupportedOids[];
extern const ULONG Bnx2xSupportedOidsLength;

MINIPORT_OID_REQUEST Bnx2xOidRequest;
MINIPORT_CANCEL_OID_REQUEST Bnx2xCancelOidRequest;

/* main.c */
VOID Bnx2xWakeThread(PBNX2X_ADAPTER Adapter);
