/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NDIS 5 miniport and protocol test, user-mode part
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/*
 * Installs a root-enumerated network device whose driver is a serialized
 * NDIS 5 miniport, and checks what NDIS guarantees to it and to the
 * protocol bound to it:
 *
 * - its timers never run while another of its handlers does;
 * - a protocol may send, request, transfer data and close its binding from
 *   inside its receive handler;
 * - a binding is not used any more once its close is complete, and the close
 *   completes after the sends;
 * - it is halted if its start fails after it was initialized.
 */

#include <kmt_test.h>
#include <cfgmgr32.h>
#include <ntddndis.h>

#include "../kmtest/kmtest.h"
#include "Ndis5Loop.h"

#define NET_CLASS_GUID      L"{4d36e972-e325-11ce-bfc1-08002be10318}"
#define CLASS_INSTANCE      L"0950"
#define CLASS_KEY           L"SYSTEM\\CurrentControlSet\\Control\\Class\\" NET_CLASS_GUID L"\\" CLASS_INSTANCE
#define ADAPTER_GUID        L"{6E4E4358-0000-4000-8000-000000000500}"
#define SERVICE_NAME        L"KmtNdis5Loop"
#define SERVICE_KEY         L"SYSTEM\\CurrentControlSet\\Services\\" SERVICE_NAME
#define DEVICE_ID           L"KmtNdis5Loop"
#define DESCRIPTION         L"NDIS 5 loopback test adapter"

static
VOID
SetString(
    _In_ HKEY Key,
    _In_ PCWSTR Name,
    _In_ PCWSTR Value)
{
    LONG Error = RegSetValueExW(Key, Name, 0, REG_SZ, (const BYTE *)Value,
                                (DWORD)((wcslen(Value) + 1) * sizeof(WCHAR)));
    ok_eq_int(Error, ERROR_SUCCESS);
}

/* What the network class installer writes for an adapter */
static
BOOLEAN
WriteClassKey(VOID)
{
    HKEY Key, Linkage;
    DWORD One = 1;
    LONG Error;

    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, CLASS_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Key, NULL);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error != ERROR_SUCCESS)
        return FALSE;
    SetString(Key, L"DriverDesc", DESCRIPTION);
    SetString(Key, L"NetCfgInstanceId", ADAPTER_GUID);
    RegSetValueExW(Key, L"Characteristics", 0, REG_DWORD, (const BYTE *)&One, sizeof(One));

    Error = RegCreateKeyExW(Key, L"Linkage", 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Linkage, NULL);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error == ERROR_SUCCESS)
    {
        SetString(Linkage, L"Export", L"\\Device\\" ADAPTER_GUID);
        SetString(Linkage, L"RootDevice", ADAPTER_GUID);
        RegCloseKey(Linkage);
    }
    RegCloseKey(Key);
    return Error == ERROR_SUCCESS;
}

static
VOID
SetProperty(
    _In_ DEVINST DevInst,
    _In_ ULONG Property,
    _In_ PCWSTR Value,
    _In_ ULONG Length)
{
    CONFIGRET Cr = CM_Set_DevNode_Registry_PropertyW(DevInst, Property, Value, Length, 0);

    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
}

static
VOID
SetServiceValue(
    _In_ PCWSTR Name,
    _In_ DWORD Value)
{
    HKEY Key;
    LONG Error;

    /* RegSetKeyValueW does not exist in NT 5.2 */
    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, SERVICE_KEY, 0, KEY_SET_VALUE, &Key);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error != ERROR_SUCCESS)
        return;

    Error = RegSetValueExW(Key, Name, 0, REG_DWORD, (const BYTE *)&Value, sizeof(Value));
    ok_eq_int(Error, ERROR_SUCCESS);
    RegCloseKey(Key);
}

static
DWORD
GetHalts(VOID)
{
    DWORD Halts = 0, Size = sizeof(Halts);
    LONG Error = RegGetValueW(HKEY_LOCAL_MACHINE, SERVICE_KEY, NDIS5LOOP_HALTS, RRF_RT_REG_DWORD,
                              NULL, &Halts, &Size);
    ok_eq_int(Error, ERROR_SUCCESS);
    return Halts;
}

/* FailStart: the start of the device must fail. The PnP manager then keeps the
 * device with a problem, or removes it */
static
BOOLEAN
InstallDevice(
    _In_ BOOLEAN FailStart,
    _Out_ DEVINST *DevInst,
    _Out_writes_(MAX_DEVICE_ID_LEN) PWSTR InstanceId)
{
    static const WCHAR HardwareId[] = DEVICE_ID L"\0";
    ULONG Status = 0, Problem = 0, i;
    DEVINST Root;
    CONFIGRET Cr;

    if (!WriteClassKey())
        return FALSE;

    Cr = CM_Locate_DevNodeW(&Root, NULL, CM_LOCATE_DEVNODE_NORMAL);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return FALSE;

    /* Registry first, as a phantom: nothing must try to install it */
    Cr = CM_Create_DevNodeW(DevInst, (DEVINSTID_W)DEVICE_ID, Root,
                            CM_CREATE_DEVNODE_GENERATE_ID | CM_CREATE_DEVNODE_PHANTOM);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return FALSE;
    Cr = CM_Get_Device_IDW(*DevInst, InstanceId, MAX_DEVICE_ID_LEN, 0);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);

    SetProperty(*DevInst, CM_DRP_CLASS, L"Net", sizeof(L"Net"));
    SetProperty(*DevInst, CM_DRP_CLASSGUID, NET_CLASS_GUID, sizeof(NET_CLASS_GUID));
    SetProperty(*DevInst, CM_DRP_HARDWAREID, HardwareId, sizeof(HardwareId));
    SetProperty(*DevInst, CM_DRP_DEVICEDESC, DESCRIPTION, sizeof(DESCRIPTION));
    SetProperty(*DevInst, CM_DRP_SERVICE, SERVICE_NAME, sizeof(SERVICE_NAME));
    SetProperty(*DevInst, CM_DRP_DRIVER, NET_CLASS_GUID L"\\" CLASS_INSTANCE,
                sizeof(NET_CLASS_GUID L"\\" CLASS_INSTANCE));

    /* Now make it a device and start it */
    Cr = CM_Create_DevNodeW(DevInst, InstanceId, Root, 0);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr != CR_SUCCESS)
        return FALSE;
    Cr = CM_Setup_DevNode(*DevInst, CM_SETUP_DEVNODE_READY);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);

    for (i = 0; i < 100; i++)
    {
        Cr = CM_Get_DevNode_Status(&Status, &Problem, *DevInst, 0);
        if (!FailStart && Cr == CR_SUCCESS && (Status & DN_STARTED))
            return TRUE;
        if (FailStart && Cr == CR_SUCCESS && (Status & DN_HAS_PROBLEM) && Problem == CM_PROB_FAILED_START)
            return TRUE;
        if (FailStart && Cr == CR_NO_SUCH_DEVNODE)
            return TRUE;
        Sleep(100);
    }
    ok(FALSE, "Start of the device: cr %lu, status 0x%lx, problem %lu\n", Cr, Status, Problem);
    return FALSE;
}

static
VOID
RemoveDevice(
    _In_ BOOLEAN StartFailed,
    _In_ DEVINST DevInst,
    _In_ PWSTR InstanceId,
    _Inout_ SC_HANDLE *Service)
{
    PNP_VETO_TYPE VetoType = PNP_VetoTypeUnknown;
    SERVICE_STATUS ServiceStatus = { 0 };
    WCHAR VetoName[MAX_PATH] = L"";
    ULONG Status, Problem, i;
    CONFIGRET Cr;

    Cr = CM_Query_And_Remove_SubTreeW(DevInst, &VetoType, VetoName, RTL_NUMBER_OF(VetoName),
                                      CM_REMOVE_NO_RESTART);
    if (StartFailed && Cr == CR_NO_SUCH_DEVNODE)
        Cr = CR_SUCCESS; /* The PnP manager removed it */
    ok(Cr == CR_SUCCESS, "Removal failed with %lu, veto %d %S\n", Cr, VetoType, VetoName);
    if (Cr != CR_SUCCESS)
        return;

    for (i = 0; i < 50; i++)
    {
        if (CM_Get_DevNode_Status(&Status, &Problem, DevInst, 0) != CR_SUCCESS)
            break;
        Sleep(100);
    }
    Cr = CM_Locate_DevNodeW(&DevInst, InstanceId, CM_LOCATE_DEVNODE_PHANTOM);
    ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    if (Cr == CR_SUCCESS)
    {
        Cr = CM_Uninstall_DevNode(DevInst, 0);
        ok_eq_ulong(Cr, (ULONG)CR_SUCCESS);
    }

    for (i = 0; i < 50; i++)
    {
        if (QueryServiceStatus(*Service, &ServiceStatus) &&
            ServiceStatus.dwCurrentState == SERVICE_STOPPED)
            break;
        Sleep(100);
    }
    ok(ServiceStatus.dwCurrentState == SERVICE_STOPPED, "Driver not unloaded, state %lu\n",
       ServiceStatus.dwCurrentState);
}

static
BOOLEAN
RunTest(
    _In_ HANDLE Device,
    _In_ DWORD Code,
    _In_ ULONG Mode,
    _Out_ PNDIS5LOOP_RESULTS Results)
{
    DWORD Returned = 0;
    BOOL Ok;

    RtlZeroMemory(Results, sizeof(*Results));
    Ok = DeviceIoControl(Device, Code, &Mode, sizeof(Mode), Results, sizeof(*Results), &Returned, NULL);
    ok(Ok, "IOCTL 0x%lx failed with %lu\n", Code, GetLastError());
    ok_eq_ulong(Returned, (ULONG)sizeof(*Results));
    if (!Ok || Returned != sizeof(*Results))
        return FALSE;

    ok_eq_hex(Results->OpenStatus, STATUS_SUCCESS);
    ok_eq_long(Results->TimedOut, 0L);
    ok_eq_long(Results->Overlaps, 0L);
    ok_eq_long(Results->WrongIrql, 0L);
    ok_eq_long(Results->Damaged, 0L);
    ok_eq_long(Results->StaleCalls, 0L);
    ok_eq_long(Results->RequestFailures, 0L);
    ok_eq_long(Results->TransferFailures, 0L);
    return Results->OpenStatus == STATUS_SUCCESS;
}

/* The start fails because the miniport fails a query that NDIS makes after
 * MiniportInitialize: NDIS has to halt it */
static
VOID
TestFailedStart(
    _In_ NDIS_OID Oid,
    _Inout_ SC_HANDLE *Service)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    DEVINST DevInst;
    HANDLE Device;

    trace("Failed start, OID 0x%lx\n", Oid);
    SetServiceValue(NDIS5LOOP_FAIL_OID, Oid);
    SetServiceValue(NDIS5LOOP_HALTS, 0);
    if (InstallDevice(TRUE, &DevInst, InstanceId))
    {
        ok_eq_ulong(GetHalts(), 1UL);
        /* MiniportHalt deletes it */
        Device = CreateFileW(NDIS5LOOP_DOS_NAME, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        ok(Device == INVALID_HANDLE_VALUE, "The miniport still runs\n");
        if (Device != INVALID_HANDLE_VALUE)
            CloseHandle(Device);
        RemoveDevice(TRUE, DevInst, InstanceId, Service);
        ok_eq_ulong(GetHalts(), 1UL);
    }
    SetServiceValue(NDIS5LOOP_FAIL_OID, 0);
}

START_TEST(Ndis5Loop)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    NDIS5LOOP_RESULTS Results;
    SC_HANDLE Service = NULL;
    SYSTEM_INFO SystemInfo;
    DEVINST DevInst;
    HANDLE Device;
    ULONG Mode;
    DWORD Error;

    GetSystemInfo(&SystemInfo);

    Error = KmtCreateService(SERVICE_NAME, L"ndis5loop_drv.sys", NULL, &Service);
    if (Error == ERROR_SERVICE_EXISTS)
        Error = ERROR_SUCCESS;
    ok_eq_int(Error, ERROR_SUCCESS);

    SetServiceValue(NDIS5LOOP_FAIL_OID, 0);
    SetServiceValue(NDIS5LOOP_HALTS, 0);
    if (!InstallDevice(FALSE, &DevInst, InstanceId))
    {
        skip(FALSE, "No test device\n");
        return;
    }

    Device = CreateFileW(NDIS5LOOP_DOS_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(Device != INVALID_HANDLE_VALUE, "Opening the device failed with %lu\n", GetLastError());
    if (Device != INVALID_HANDLE_VALUE)
    {
        trace("Timers\n");
        if (RunTest(Device, IOCTL_NDIS5LOOP_TIMERS, 0, &Results))
        {
            LONG Processors = (LONG)SystemInfo.dwNumberOfProcessors;

            ok_eq_long(Results.Stalls, 5 * Processors);
            ok(Results.TimerRuns > 0, "The periodic timer did not run\n");
            ok_eq_long(Results.RunsWhileBusy, 0L);
            ok_eq_long(Results.NotCancelled, 0L);
            ok_eq_long(Results.RunsAfterCancel, 0L);
            ok_eq_long(Results.RunsAfterReplace, Processors);
            trace("%ld periodic runs, %ld overlaps\n", Results.TimerRuns, Results.Overlaps);
        }

        for (Mode = 0; Mode < NDIS5LOOP_INDICATE_MODES; Mode++)
        {
            LONG Lookahead = (Mode == NDIS5LOOP_INDICATE_LOOKAHEAD);

            trace("Receive, mode %lu\n", Mode);
            if (RunTest(Device, IOCTL_NDIS5LOOP_RECEIVE, Mode, &Results))
            {
                ok_eq_long(Results.InlineSends, (LONG)NDIS5LOOP_HOPS);
                ok_eq_long(Results.CompleteSends, Lookahead);
                ok_eq_long(Results.Received, NDIS5LOOP_HOPS + 1 + Lookahead);
                ok(Results.InlineRequests > 0, "No request from the receive handler\n");
            }

            trace("Close, mode %lu\n", Mode);
            if (RunTest(Device, IOCTL_NDIS5LOOP_CLOSE, Mode, &Results))
            {
                /* NDIS_STATUS_PENDING */
                ok_eq_hex(Results.CloseStatus, STATUS_PENDING);
                ok_eq_long(Results.CloseCompleteIrql, 0L);
                ok_eq_long(Results.CloseCompletes, Results.PendingCloses + 1);
                ok_eq_long(Results.Opens, NDIS5LOOP_OPENS + 2L);
                ok(Results.InlineSends > 0, "No traffic\n");
                trace("%ld frames, %ld closes pending\n", Results.Received, Results.PendingCloses);
            }
        }

        for (Mode = 0; Mode < NDIS5LOOP_HELD_MODES; Mode++)
        {
            trace("Close with sends outstanding, mode %lu\n", Mode);
            if (RunTest(Device, IOCTL_NDIS5LOOP_CLOSE_SENDING, Mode, &Results))
            {
                ok_eq_hex(Results.CloseStatus, STATUS_PENDING);
                /* NDIS completes those that it did not give to the miniport */
                ok_eq_long(Results.SendsAtClose, 1L);
                ok_eq_long(Results.ClosingSends, NDIS5LOOP_SENDS - 1L);
                ok_eq_long(Results.EarlyClose, 0L);
                ok_eq_long(Results.CloseCompletes, 1L);
                ok_eq_long(Results.CloseCompleteIrql, 0L);
                ok_eq_long(Results.Resets, (LONG)(Mode == NDIS5LOOP_HELD_HANG));
            }
        }
        CloseHandle(Device);
    }

    RemoveDevice(FALSE, DevInst, InstanceId, &Service);
    ok_eq_ulong(GetHalts(), 1UL);

    TestFailedStart(OID_802_3_CURRENT_ADDRESS, &Service);
    TestFailedStart(OID_802_3_MAXIMUM_LIST_SIZE, &Service);

    if (Service)
        KmtDeleteService(SERVICE_NAME, &Service);
}
