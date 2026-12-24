/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NDIS 6 miniport reset test declarations
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

/*
 * ndis6reset_drv is an NDIS 6 miniport for a root-enumerated device that can
 * only be reset, and an NDIS 5 protocol that opens it and resets it.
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
