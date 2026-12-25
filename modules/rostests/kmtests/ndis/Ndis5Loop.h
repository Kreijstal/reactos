/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NDIS 5 miniport and protocol test declarations
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

/*
 * ndis5loop_drv is a serialized NDIS 5 miniport for a root-enumerated device
 * that receives every frame it is given to transmit, and an NDIS 5 protocol
 * that opens it. Ndis5Loop_user.c installs the device and runs the tests.
 */
#define NDIS5LOOP_DOS_NAME  L"\\\\.\\KmtNdis5Loop"

/*
 * Values of the service key. FailOid: the miniport fails the queries of this
 * OID, so that its start fails after MiniportInitialize. Halts: the miniport
 * counts its MiniportHalt calls. Fragments: how many IP fragments it was
 * given, written there too. Missing: how many received packets were not
 * returned to it before MiniportHalt.
 */
#define NDIS5LOOP_FAIL_OID  L"FailOid"
#define NDIS5LOOP_HALTS     L"Halts"
#define NDIS5LOOP_FRAGMENTS L"Fragments"
#define NDIS5LOOP_MISSING   L"Missing"

/* Out: NDIS5LOOP_RESULTS */
#define IOCTL_NDIS5LOOP_TIMERS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_READ_ACCESS)
/* In: ULONG, how the miniport indicates. Out: NDIS5LOOP_RESULTS */
#define IOCTL_NDIS5LOOP_RECEIVE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_NDIS5LOOP_CLOSE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x902, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
/* In: ULONG, how the miniport ends the send that it holds */
#define IOCTL_NDIS5LOOP_CLOSE_SENDING \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x903, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* The miniport takes NDIS5LOOP_QUERY_TIME for the queries of its error counters */
#define IOCTL_NDIS5LOOP_SLOW_QUERIES \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x904, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define NDIS5LOOP_QUERY_TIME            100     /* Milliseconds */

/* In: ULONG, NDIS5LOOP_FRAGMENT_* */
#define IOCTL_NDIS5LOOP_HOLD_FRAGMENT \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x905, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
/* The miniport shall stay in MiniportSend with the next fragment of an UDP datagram */
#define NDIS5LOOP_FRAGMENT_HOLD         0
/* Only get the results */
#define NDIS5LOOP_FRAGMENT_QUERY        1
/* It shall go on */
#define NDIS5LOOP_FRAGMENT_RELEASE      2
/* It shall lose the next one, and receive the others */
#define NDIS5LOOP_FRAGMENT_LOSE         3
#define NDIS5LOOP_FRAGMENT_MODES        4

#define NDIS5LOOP_ADDRESS   { 0x02, 0x4B, 0x4D, 0x54, 0x4E, 0x35 }

/* It completes the send */
#define NDIS5LOOP_HELD_COMPLETE         0
/* It hangs until it is reset */
#define NDIS5LOOP_HELD_HANG             1
/* It completes it, and refuses the next packet only after the close */
#define NDIS5LOOP_HELD_REFUSE           2
#define NDIS5LOOP_HELD_MODES            3

/* NdisMIndicateReceivePacket: the protocol may keep the packet */
#define NDIS5LOOP_INDICATE_PACKET       0
/* The same with NDIS_STATUS_RESOURCES: it may not */
#define NDIS5LOOP_INDICATE_RESOURCES    1
/* NdisMEthIndicateReceive, the protocol fetches the data (NdisTransferData) */
#define NDIS5LOOP_INDICATE_LOOKAHEAD    2
#define NDIS5LOOP_INDICATE_MODES        3

#define NDIS5LOOP_HOPS      64
#define NDIS5LOOP_OPENS     100
#define NDIS5LOOP_SENDS     5           /* Before the close: one held, the others queued */

typedef struct _NDIS5LOOP_RESULTS
{
    LONG OpenStatus;
    LONG TimedOut;              /* Waits that did not end */

    /* Miniport */
    LONG Overlaps;              /* Handlers called while another one ran */
    LONG Stalls;                /* Sends that kept the miniport busy */
    LONG TimerRuns;             /* Runs of the periodic timer */
    LONG RunsWhileBusy;         /* Runs of the test timer during the send that set it */
    LONG NotCancelled;          /* NdisMCancelTimer did not cancel in time */
    LONG RunsAfterCancel;
    LONG RunsAfterReplace;      /* One per replaced timer */
    LONG Resets;
    LONG FragmentHeld;
    LONG FragmentLost;
    LONG FragmentsIndicated;

    /* Protocol */
    LONG Received;
    LONG Damaged;
    LONG WrongIrql;             /* Receive handler not called at DISPATCH_LEVEL */
    LONG InlineSends;           /* From the receive handler */
    LONG InlineRequests;
    LONG RequestFailures;
    LONG CompleteSends;         /* From the receive complete handler */
    LONG Transfers;             /* Of a part of a frame that NDIS has */
    LONG TransferFailures;
    LONG WrongTransfers;
    LONG StaleCalls;            /* For a binding that is closed */
    LONG CloseStatus;           /* NdisCloseAdapter in the receive handler */
    LONG CloseCompletes;
    LONG CloseCompleteIrql;
    LONG Opens;
    LONG PendingCloses;
    LONG SendsAtClose;          /* Outstanding when NdisCloseAdapter returned */
    LONG ClosingSends;          /* Completed with NDIS_STATUS_CLOSING */
    LONG EarlyClose;            /* Closed while the miniport had a send */
} NDIS5LOOP_RESULTS, *PNDIS5LOOP_RESULTS;
