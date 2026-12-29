/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NDIS 6 miniport reset test declarations
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

/*
 * ndis6reset_drv is an NDIS 6 miniport for a root-enumerated device that can
 * only be reset, and an NDIS 5 protocol that opens it and resets it. It also
 * has NDIS 6 protocols that go away while the adapter still uses them, and
 * others that register before the adapter has started. And it receives many
 * packets at once.
 * Ndis6Reset_user.c installs the device and runs the tests.
 */
#define NDIS6RESET_DOS_NAME     L"\\\\.\\KmtNdis6Reset"

/* In: ULONG, how the miniport ends its reset. Out: NDIS6RESET_RESULTS */
#define IOCTL_NDIS6RESET_RESET \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* MiniportResetEx returns NDIS_STATUS_SUCCESS */
#define NDIS6RESET_AT_ONCE      0
/* It returns NDIS_STATUS_PENDING, NdisMResetComplete is called later */
#define NDIS6RESET_LATER        1
/* The same through the handler in the miniport block, like the macro does */
#define NDIS6RESET_BLOCK        2
/* It calls NdisMResetComplete itself and returns NDIS_STATUS_PENDING */
#define NDIS6RESET_INSIDE       3
#define NDIS6RESET_MODES        4

typedef struct _NDIS6RESET_RESULTS
{
    LONG OpenStatus;
    LONG ResetStatus;           /* Of NdisReset */
    LONG SecondStatus;          /* Of another one before the first is complete */
    LONG TimedOut;

    LONG Resets;                /* Calls of MiniportResetEx */
    LONG StartsAtReset;         /* NDIS_STATUS_RESET_START indicated before it */
    LONG EndsBeforeComplete;    /* NDIS_STATUS_RESET_END while the reset was pending */
    LONG CompletesBefore;       /* ProtocolResetComplete while it was pending */

    LONG Starts;
    LONG Ends;
    LONG Completes;
    LONG CompleteStatus;
} NDIS6RESET_RESULTS, *PNDIS6RESET_RESULTS;

/* In: ULONG, what one of the NDIS 6 protocols does while it is deregistered.
 * Out: NDIS6CLOSE_RESULTS */
#define IOCTL_NDIS6RESET_CLOSE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* Its status handler runs */
#define NDIS6CLOSE_STATUS       0
/* Its receive handler runs */
#define NDIS6CLOSE_RECEIVE      1
/* The miniport still has a packet of it */
#define NDIS6CLOSE_SEND         2
#define NDIS6CLOSE_MODES        3

#define NDIS6CLOSE_PROTOCOLS    10

typedef struct _NDIS6CLOSE_RESULTS
{
    LONG Status;                /* Of the preparations */
    LONG Opened;                /* Bindings */
    LONG TimedOut;
    LONG Unbinds;               /* Calls of ProtocolUnbindAdapterEx */
    LONG Closed;                /* Bindings when all protocols are gone */
    LONG Handled;               /* Protocols that got the indication */
    LONG ClosedInHandler;       /* Closed although the handler was running */
    LONG ClosedBeforeSend;      /* Closed although the packet was not complete */
    LONG SendCompletes;
} NDIS6CLOSE_RESULTS, *PNDIS6CLOSE_RESULTS;

/* Out: NDIS6BIND_RESULTS. Works once */
#define IOCTL_NDIS6RESET_BIND \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x902, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* These register while MiniportInitializeEx runs */
#define NDIS6BIND_PROTOCOLS     20

typedef struct _NDIS6BIND_RESULTS
{
    LONG Registered;
    LONG EarlyBinds;                    /* Before MiniportInitializeEx has returned */
    LONG Binds[NDIS6BIND_PROTOCOLS];
    LONG Status;                        /* Of the protocol that is deregistered while it binds */
    LONG LateBinds;
    LONG GoneInHandler;                 /* NdisDeregisterProtocolDriver returned while it did */
} NDIS6BIND_RESULTS, *PNDIS6BIND_RESULTS;

/* Out: NDIS6BURST_RESULTS */
#define IOCTL_NDIS6RESET_BURST \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x903, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)

/* The miniport indicates these at once */
#define NDIS6BURST_PACKETS      512
/* And this many when it only lends them */
#define NDIS6BURST_LENT         3

typedef struct _NDIS6BURST_RESULTS
{
    LONG Status;                /* Of the preparations */
    LONG Received;              /* By an NDIS 5 protocol, which keeps them */
    LONG Early;                 /* Back at the miniport before the protocol returned one */
    LONG Returned;              /* Back at the miniport in the end */

    /* Indicated with NDIS_RECEIVE_FLAGS_RESOURCES */
    LONG LentReceived;
    LONG LentReturned;          /* Calls of MiniportReturnNetBufferLists */
    LONG LentChained;           /* Still in the chain afterwards */
} NDIS6BURST_RESULTS, *PNDIS6BURST_RESULTS;
