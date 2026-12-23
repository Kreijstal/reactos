/*
 * PROJECT:     ReactOS Intel I225/I226 Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Definitions of the NDIS miniport
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

#ifdef IGC_HOST_TEST
#include "test_igc.h"
#include "igc_hw.h"
#else

#include <ntddk.h>
#include <ndis.h>
#include "igc_hw.h"

#define IGC_TAG             'cgIN'

#define IGC_MTU             1500
#define IGC_HEADER_SIZE     14
#define IGC_VLAN_SIZE       4
#define IGC_MIN_FRAME       60      /* Without the checksum */
#define IGC_MAX_LINK_SPEED  2500000000ULL

#define IGC_TX_COUNT        512
#define IGC_RX_COUNT        512
/* More than the ring holds, as protocols may keep some for a while */
#define IGC_RX_BUFFERS      1536
#define IGC_RX_BUDGET       256
#define IGC_MAX_MULTICAST   128

/* Buffers come in blocks of physically contiguous memory */
#define IGC_BLOCK_SIZE      0x10000
#define IGC_BLOCK_BUFFERS   (IGC_BLOCK_SIZE / IGC_BUFFER_SIZE)
#define IGC_BLOCKS          ((IGC_TX_COUNT + IGC_RX_BUFFERS) / IGC_BLOCK_BUFFERS)

#define IGC_SUPPORTED_FILTERS   (NDIS_PACKET_TYPE_DIRECTED | \
                                 NDIS_PACKET_TYPE_MULTICAST | \
                                 NDIS_PACKET_TYPE_ALL_MULTICAST | \
                                 NDIS_PACKET_TYPE_BROADCAST | \
                                 NDIS_PACKET_TYPE_PROMISCUOUS)

#define IGC_MAC_OPTIONS         (NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | \
                                 NDIS_MAC_OPTION_TRANSFERS_NOT_PEND | \
                                 NDIS_MAC_OPTION_NO_LOOPBACK)

typedef struct _IGC_BUFFER
{
    PUCHAR Data;
    NDIS_PHYSICAL_ADDRESS Address;
    PMDL Mdl;
    PNET_BUFFER_LIST NetBufferList;     /* Receive: its own. Transmit: the one being sent. */
    ULONG Length;                       /* Transmit */
    struct _IGC_BUFFER *Next;           /* Receive, while free */
} IGC_BUFFER, *PIGC_BUFFER;

typedef struct _IGC_BLOCK
{
    PVOID Data;
    NDIS_PHYSICAL_ADDRESS Address;
} IGC_BLOCK;

/* A list of NET_BUFFER_LISTs */
typedef struct _IGC_NBL_QUEUE
{
    PNET_BUFFER_LIST Head;
    PNET_BUFFER_LIST Tail;
} IGC_NBL_QUEUE, *PIGC_NBL_QUEUE;

typedef struct _IGC_ADAPTER
{
    IGC_HW Hw;
    NDIS_HANDLE MiniportHandle;
    NDIS_HANDLE InterruptHandle;
    ULONG RegisterLength;

    UCHAR PermanentAddress[IGC_MAC_LENGTH];

    /* Taken by whoever resets, starts or sleeps for the hardware */
    KEVENT HwMutex;

    /* NDIS lets the adapter run (it is not paused) */
    BOOLEAN Running;
    /* The rings and the hardware may be used. Changed with TxLock and RxLock held. */
    BOOLEAN Ready;

    /* The thread that looks after the link and a stuck transmitter */
    PKTHREAD Thread;
    KEVENT ThreadEvent;
    BOOLEAN ThreadStop;
    volatile LONG CheckLink;
    volatile LONG ResetNeeded;
    volatile LONG PendingCauses;
    BOOLEAN IndicatedLinkUp;
    ULONG IndicatedSpeed;
    ULONG StuckHead;
    ULONG StuckTicks;

    /* Transmit, protected by TxLock */
    KSPIN_LOCK TxLock;
    PIGC_DESCRIPTOR TxRing;
    NDIS_PHYSICAL_ADDRESS TxRingAddress;
    ULONG TxHead;                       /* The next descriptor to fill */
    ULONG TxTail;                       /* The oldest one in use */
    ULONG TxUsed;
    IGC_NBL_QUEUE TxPending;            /* Wait for free descriptors */
    IGC_BUFFER TxBuffers[IGC_TX_COUNT];

    /* Receive, protected by RxLock */
    KSPIN_LOCK RxLock;
    PIGC_DESCRIPTOR RxRing;
    NDIS_PHYSICAL_ADDRESS RxRingAddress;
    ULONG RxNext;
    PIGC_BUFFER RxSlots[IGC_RX_COUNT];  /* The buffer of each descriptor */
    PIGC_BUFFER RxFree;
    ULONG RxIndicated;                  /* Buffers that protocols have */
    NDIS_HANDLE RxPool;
    IGC_BUFFER RxBuffers[IGC_RX_BUFFERS];

    IGC_BLOCK Blocks[IGC_BLOCKS];

    ULONG PacketFilter;
    ULONG Lookahead;
    ULONG MulticastCount;
    UCHAR MulticastList[IGC_MAX_MULTICAST][IGC_MAC_LENGTH];

    /* Indexed by IGC_DIRECTED, IGC_MULTICAST and IGC_BROADCAST */
    ULONG64 TxFrames[3];
    ULONG64 TxBytes[3];
    ULONG64 RxFrames[3];
    ULONG64 RxBytes[3];
    ULONG64 TxErrors;
    ULONG64 RxErrors;
    ULONG64 RxNoBuffer;
} IGC_ADAPTER, *PIGC_ADAPTER;

#define IGC_DIRECTED    0
#define IGC_MULTICAST   1
#define IGC_BROADCAST   2

/* data.c */
NDIS_STATUS IgcAllocateMemory(PIGC_ADAPTER Adapter);
VOID IgcFreeMemory(PIGC_ADAPTER Adapter);
VOID IgcStartDevice(PIGC_ADAPTER Adapter);
VOID IgcStopDataPath(PIGC_ADAPTER Adapter);
VOID IgcSetFilter(PIGC_ADAPTER Adapter);
VOID IgcFlushTransmits(PIGC_ADAPTER Adapter, NDIS_STATUS Status);
VOID IgcProcessQueues(PIGC_ADAPTER Adapter);

MINIPORT_SEND_NET_BUFFER_LISTS IgcSendNetBufferLists;
MINIPORT_RETURN_NET_BUFFER_LISTS IgcReturnNetBufferLists;
MINIPORT_CANCEL_SEND IgcCancelSend;

/* oid.c */
extern const NDIS_OID IgcSupportedOids[];
extern const ULONG IgcSupportedOidsLength;

MINIPORT_OID_REQUEST IgcOidRequest;
MINIPORT_CANCEL_OID_REQUEST IgcCancelOidRequest;

#endif /* IGC_HOST_TEST */
