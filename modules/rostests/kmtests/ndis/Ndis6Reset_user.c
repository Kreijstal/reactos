/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NDIS 6 miniport reset test, user-mode part
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * Installs a root-enumerated network device with an NDIS 6 miniport, and has
 * a protocol reset it (NdisReset). The miniport may end the reset at once or
 * later (NdisMResetComplete); there is one reset at a time.
 * NDIS 6 protocols on the same device are deregistered while one of their
 * handlers runs or the miniport still has their packet: NDIS unbinds them, and
 * the close ends only when nothing uses the protocol any more.
 * Protocols that register while the adapter starts are bound to it afterwards.
 */

#include <kmt_test.h>
#include <ntddndis.h>

#include "../kmtest/kmtest.h"
#include "NdisDevice.h"
#include "Ndis6Reset.h"

#define SERVICE_NAME        L"KmtNdis6Reset"

#ifndef NDIS_STATUS_SUCCESS
#define NDIS_STATUS_SUCCESS             STATUS_SUCCESS
#endif
#ifndef NDIS_STATUS_PENDING
#define NDIS_STATUS_PENDING             STATUS_PENDING
#endif
#ifndef NDIS_STATUS_RESET_IN_PROGRESS
#define NDIS_STATUS_RESET_IN_PROGRESS   ((LONG)0xC001000D)
#endif

static const NDIS_TEST_DEVICE ResetDevice =
{
    SERVICE_NAME,
    L"0951",
    L"{6E4E4358-0000-4000-8000-000000000600}",
    L"NDIS 6 reset test adapter"
};

static
VOID
TestReset(
    _In_ HANDLE Device,
    _In_ ULONG Mode)
{
    BOOLEAN Pending = (Mode == NDIS6RESET_LATER || Mode == NDIS6RESET_BLOCK);
    NDIS6RESET_RESULTS Results;
    DWORD Returned = 0;
    BOOL Ok;

    trace("Reset, mode %lu\n", Mode);
    RtlZeroMemory(&Results, sizeof(Results));
    Ok = DeviceIoControl(Device, IOCTL_NDIS6RESET_RESET, &Mode, sizeof(Mode),
                         &Results, sizeof(Results), &Returned, NULL);
    ok(Ok, "IOCTL failed with %lu\n", GetLastError());
    ok_eq_ulong(Returned, (ULONG)sizeof(Results));
    if (!Ok || Returned != sizeof(Results))
        return;

    ok_eq_hex(Results.OpenStatus, NDIS_STATUS_SUCCESS);
    if (Results.OpenStatus != NDIS_STATUS_SUCCESS)
        return;
    ok_eq_long(Results.TimedOut, 0L);
    ok_eq_hex(Results.ResetStatus,
              Mode == NDIS6RESET_AT_ONCE ? NDIS_STATUS_SUCCESS : NDIS_STATUS_PENDING);
    if (Pending)
        ok_eq_hex(Results.SecondStatus, NDIS_STATUS_RESET_IN_PROGRESS);
    ok_eq_long(Results.Resets, 1L);
    ok_eq_long(Results.StartsAtReset, 1L);
    ok_eq_long(Results.EndsBeforeComplete, 0L);
    ok_eq_long(Results.CompletesBefore, 0L);
    ok_eq_long(Results.Starts, 1L);
    ok_eq_long(Results.Ends, 1L);
    /* Only for a reset that was pending */
    ok_eq_long(Results.Completes, (LONG)(Mode != NDIS6RESET_AT_ONCE));
    ok_eq_hex(Results.CompleteStatus, NDIS_STATUS_SUCCESS);
}

static
VOID
TestClose(
    _In_ HANDLE Device,
    _In_ ULONG Mode)
{
    NDIS6CLOSE_RESULTS Results;
    DWORD Returned = 0;
    BOOL Ok;

    trace("Close, mode %lu\n", Mode);
    RtlZeroMemory(&Results, sizeof(Results));
    Ok = DeviceIoControl(Device, IOCTL_NDIS6RESET_CLOSE, &Mode, sizeof(Mode),
                         &Results, sizeof(Results), &Returned, NULL);
    ok(Ok, "IOCTL failed with %lu\n", GetLastError());
    ok_eq_ulong(Returned, (ULONG)sizeof(Results));
    if (!Ok || Returned != sizeof(Results))
        return;

    ok_eq_hex(Results.Status, NDIS_STATUS_SUCCESS);
    ok_eq_long(Results.Opened, (LONG)NDIS6CLOSE_PROTOCOLS);
    ok_eq_long(Results.TimedOut, 0L);
    ok_eq_long(Results.Unbinds, (LONG)NDIS6CLOSE_PROTOCOLS);
    ok_eq_long(Results.Closed, (LONG)NDIS6CLOSE_PROTOCOLS);
    ok_eq_long(Results.Handled, (LONG)(Mode == NDIS6CLOSE_SEND ? 0 : NDIS6CLOSE_PROTOCOLS));
    ok_eq_long(Results.ClosedInHandler, 0L);
    ok_eq_long(Results.ClosedBeforeSend, 0L);
    ok_eq_long(Results.SendCompletes, (LONG)(Mode == NDIS6CLOSE_SEND));
}

static
VOID
TestBind(
    _In_ HANDLE Device)
{
    NDIS6BIND_RESULTS Results;
    DWORD Returned = 0;
    ULONG i;
    BOOL Ok;

    RtlZeroMemory(&Results, sizeof(Results));
    Ok = DeviceIoControl(Device, IOCTL_NDIS6RESET_BIND, NULL, 0, &Results, sizeof(Results), &Returned, NULL);
    ok(Ok, "IOCTL failed with %lu\n", GetLastError());
    ok_eq_ulong(Returned, (ULONG)sizeof(Results));
    if (!Ok || Returned != sizeof(Results))
        return;

    /* An adapter is offered to every protocol, once, and not before it runs */
    ok_eq_long(Results.Registered, (LONG)NDIS6BIND_PROTOCOLS);
    ok_eq_long(Results.EarlyBinds, 0L);
    for (i = 0; i < NDIS6BIND_PROTOCOLS; i++)
        ok(Results.Binds[i] == 1, "Protocol %lu: %ld binds\n", i, Results.Binds[i]);

    /* A protocol does not go away while it binds */
    ok_eq_hex(Results.Status, NDIS_STATUS_SUCCESS);
    ok_eq_long(Results.LateBinds, 1L);
    ok_eq_long(Results.GoneInHandler, 0L);
}

static
VOID
TestBurst(
    _In_ HANDLE Device)
{
    NDIS6BURST_RESULTS Results;
    DWORD Returned = 0;
    BOOL Ok;

    RtlZeroMemory(&Results, sizeof(Results));
    Ok = DeviceIoControl(Device, IOCTL_NDIS6RESET_BURST, NULL, 0, &Results, sizeof(Results), &Returned, NULL);
    ok(Ok, "IOCTL failed with %lu\n", GetLastError());
    ok_eq_ulong(Returned, (ULONG)sizeof(Results));
    if (!Ok || Returned != sizeof(Results))
        return;

    ok_eq_hex(Results.Status, NDIS_STATUS_SUCCESS);
    /* None is lost, and the miniport gets them back when the protocol is done */
    ok_eq_long(Results.Received, (LONG)NDIS6BURST_PACKETS);
    ok_eq_long(Results.Early, 0L);
    ok_eq_long(Results.Returned, (LONG)NDIS6BURST_PACKETS);

    /* Lent packets are the miniport's again without a call, still chained */
    ok_eq_long(Results.LentReceived, (LONG)NDIS6BURST_LENT);
    ok_eq_long(Results.LentReturned, 0L);
    ok_eq_long(Results.LentChained, (LONG)NDIS6BURST_LENT);
}

START_TEST(Ndis6Reset)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    SC_HANDLE Service = NULL;
    DEVINST DevInst;
    HANDLE Device;
    ULONG Mode;
    DWORD Error;

    Error = KmtCreateService(SERVICE_NAME, L"ndis6reset_drv.sys", NULL, &Service);
    if (Error == ERROR_SERVICE_EXISTS)
        Error = ERROR_SUCCESS;
    ok_eq_int(Error, ERROR_SUCCESS);

    if (!InstallNdisDevice(&ResetDevice, FALSE, &DevInst, InstanceId))
    {
        skip(FALSE, "No test device\n");
        return;
    }

    Device = CreateFileW(NDIS6RESET_DOS_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(Device != INVALID_HANDLE_VALUE, "Opening the device failed with %lu\n", GetLastError());
    if (Device != INVALID_HANDLE_VALUE)
    {
        TestBind(Device);
        for (Mode = 0; Mode < NDIS6RESET_MODES; Mode++)
            TestReset(Device, Mode);
        /* Nothing is left of the pending ones */
        TestReset(Device, NDIS6RESET_AT_ONCE);
        for (Mode = 0; Mode < NDIS6CLOSE_MODES; Mode++)
            TestClose(Device, Mode);
        TestBurst(Device);
        CloseHandle(Device);
    }

    RemoveNdisDevice(FALSE, DevInst, InstanceId, &Service);
    if (Service)
        KmtDeleteService(SERVICE_NAME, &Service);
}
