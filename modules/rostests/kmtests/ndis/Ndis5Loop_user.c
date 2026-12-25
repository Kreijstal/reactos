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
 *
 * At last tcpip binds to the device as well: it must not use the interface of
 * the device any more once the device is removed, neither for a query nor for a
 * datagram that is being sent, and it returns the packets that it received.
 */

#include <kmt_test.h>
#include <winsock2.h>
#include <iphlpapi.h>
#include <ntddndis.h>

#include "../kmtest/kmtest.h"
#include "NdisDevice.h"
#include "Ndis5Loop.h"

#define SERVICE_NAME        L"KmtNdis5Loop"
#define SERVICE_KEY         L"SYSTEM\\CurrentControlSet\\Services\\" SERVICE_NAME

#define ADAPTER_GUID        L"{6E4E4358-0000-4000-8000-000000000500}"
#define ADAPTER_EXPORT      L"\\Device\\" ADAPTER_GUID
#define TCPIP_LINKAGE       L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Linkage"
#define TCPIP_INTERFACE     L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\" ADAPTER_GUID

static const NDIS_TEST_DEVICE LoopDevice =
{
    SERVICE_NAME,
    L"0950",
    ADAPTER_GUID,
    L"NDIS 5 loopback test adapter"
};

#define QUERY_THREADS       2

#define TEST_ADDRESS        "10.77.5.1"
#define TEST_BROADCAST      "10.77.5.255"
#define DATAGRAM_SIZE       3000    /* Three fragments */

static volatile LONG StopQueries;
static volatile LONG TablesRead;
static volatile LONG AdapterSeen;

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
GetServiceValue(
    _In_ PCWSTR Name)
{
    DWORD Value = 0, Size = sizeof(Value);
    LONG Error = RegGetValueW(HKEY_LOCAL_MACHINE, SERVICE_KEY, Name, RRF_RT_REG_DWORD,
                              NULL, &Value, &Size);
    ok_eq_int(Error, ERROR_SUCCESS);
    return Value;
}

static
DWORD
GetHalts(VOID)
{
    return GetServiceValue(NDIS5LOOP_HALTS);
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
    ok_eq_long(Results->WrongTransfers, 0L);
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
    if (InstallNdisDevice(&LoopDevice, TRUE, &DevInst, InstanceId))
    {
        ok_eq_ulong(GetHalts(), 1UL);
        /* MiniportHalt deletes it */
        Device = CreateFileW(NDIS5LOOP_DOS_NAME, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        ok(Device == INVALID_HANDLE_VALUE, "The miniport still runs\n");
        if (Device != INVALID_HANDLE_VALUE)
            CloseHandle(Device);
        RemoveNdisDevice(TRUE, DevInst, InstanceId, Service);
        ok_eq_ulong(GetHalts(), 1UL);
    }
    SetServiceValue(NDIS5LOOP_FAIL_OID, 0);
}

/* Queries the interfaces all the time */
static
DWORD
WINAPI
QueryThread(
    _In_ PVOID Context)
{
    static const UCHAR Address[] = NDIS5LOOP_ADDRESS;
    PMIB_IFTABLE Table;
    ULONG Size, i;
    DWORD Error;

    while (!StopQueries)
    {
        Size = 0;
        Error = GetIfTable(NULL, &Size, FALSE);
        if (Error != ERROR_INSUFFICIENT_BUFFER)
            continue;
        /* One may be added meanwhile */
        Size += sizeof(MIB_IFROW);
        Table = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
        if (Table == NULL)
            break;
        if (GetIfTable(Table, &Size, FALSE) == ERROR_SUCCESS)
        {
            InterlockedIncrement(&TablesRead);
            for (i = 0; i < Table->dwNumEntries; i++)
            {
                if (Table->table[i].dwPhysAddrLen == sizeof(Address) &&
                    !memcmp(Table->table[i].bPhysAddr, Address, sizeof(Address)))
                {
                    InterlockedIncrement(&AdapterSeen);
                }
            }
        }
        HeapFree(GetProcessHeap(), 0, Table);
    }
    return 0;
}

static
BOOLEAN
WaitForQueries(
    _In_ volatile LONG *Counter,
    _In_ LONG Wanted)
{
    ULONG i;

    for (i = 0; i < 200 && *Counter < Wanted; i++)
        Sleep(100);
    return *Counter >= Wanted;
}

/* What the network class installer writes to bind tcpip to the adapter */
static
BOOLEAN
BindTcpip(
    _In_ BOOLEAN Bind,
    _In_ BOOLEAN HasAddress)
{
    static const WCHAR NoAddress[] = L"0.0.0.0\0";
    static const WCHAR Address[] = L"10.77.5.1\0";
    static const WCHAR Mask[] = L"255.255.255.0\0";
    WCHAR List[1024], *End;
    DWORD Size = sizeof(List) - sizeof(ADAPTER_EXPORT) - sizeof(WCHAR), Type = 0, Zero = 0;
    HKEY Key;
    LONG Error;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, TCPIP_LINKAGE, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &Key);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error != ERROR_SUCCESS)
        return FALSE;

    RtlZeroMemory(List, sizeof(List));
    Error = RegQueryValueExW(Key, L"Bind", NULL, &Type, (PBYTE)List, &Size);
    ok_eq_int(Error, ERROR_SUCCESS);
    ok_eq_ulong(Type, (ULONG)REG_MULTI_SZ);
    if (Error == ERROR_SUCCESS && Type == REG_MULTI_SZ)
    {
        for (End = List; *End != UNICODE_NULL; End += wcslen(End) + 1)
        {
            if (!_wcsicmp(End, ADAPTER_EXPORT))
                break;
        }
        /* It is the last one */
        RtlZeroMemory(End, sizeof(ADAPTER_EXPORT));
        if (Bind)
        {
            wcscpy(End, ADAPTER_EXPORT);
            End += RTL_NUMBER_OF(ADAPTER_EXPORT);
        }
        Error = RegSetValueExW(Key, L"Bind", 0, REG_MULTI_SZ, (const BYTE *)List,
                               (DWORD)((End + 1 - List) * sizeof(WCHAR)));
        ok_eq_int(Error, ERROR_SUCCESS);
    }
    RegCloseKey(Key);
    if (Error != ERROR_SUCCESS || Type != REG_MULTI_SZ)
        return FALSE;

    if (!Bind)
    {
        Error = RegDeleteKeyW(HKEY_LOCAL_MACHINE, TCPIP_INTERFACE);
        ok_eq_int(Error, ERROR_SUCCESS);
        return Error == ERROR_SUCCESS;
    }

    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, TCPIP_INTERFACE, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Key, NULL);
    ok_eq_int(Error, ERROR_SUCCESS);
    if (Error != ERROR_SUCCESS)
        return FALSE;
    RegSetValueExW(Key, L"EnableDHCP", 0, REG_DWORD, (const BYTE *)&Zero, sizeof(Zero));
    RegSetValueExW(Key, L"IPAddress", 0, REG_MULTI_SZ,
                   (const BYTE *)(HasAddress ? Address : NoAddress),
                   HasAddress ? sizeof(Address) : sizeof(NoAddress));
    RegSetValueExW(Key, L"SubnetMask", 0, REG_MULTI_SZ,
                   (const BYTE *)(HasAddress ? Mask : NoAddress),
                   HasAddress ? sizeof(Mask) : sizeof(NoAddress));
    RegCloseKey(Key);
    return TRUE;
}

/* Removes the device while tcpip queries it. A query takes so long that the
 * removal comes in between */
static
VOID
TestQueriedRemoval(
    _Inout_ SC_HANDLE *Service)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    HANDLE Threads[QUERY_THREADS];
    NDIS5LOOP_RESULTS Results;
    DWORD Wait, Returned;
    DEVINST DevInst;
    HANDLE Device;
    LONG Seen;
    ULONG i;
    BOOL Ok;

    trace("Removal during interface queries\n");
    if (!BindTcpip(TRUE, FALSE))
        return;
    if (!InstallNdisDevice(&LoopDevice, FALSE, &DevInst, InstanceId))
    {
        BindTcpip(FALSE, FALSE);
        return;
    }

    Device = CreateFileW(NDIS5LOOP_DOS_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(Device != INVALID_HANDLE_VALUE, "Opening the device failed with %lu\n", GetLastError());
    if (Device != INVALID_HANDLE_VALUE)
    {
        Ok = DeviceIoControl(Device, IOCTL_NDIS5LOOP_SLOW_QUERIES, NULL, 0, &Results, sizeof(Results),
                             &Returned, NULL);
        ok(Ok, "IOCTL failed with %lu\n", GetLastError());
        CloseHandle(Device);
    }

    for (i = 0; i < QUERY_THREADS; i++)
    {
        Threads[i] = CreateThread(NULL, 0, QueryThread, NULL, 0, NULL);
        ok(Threads[i] != NULL, "CreateThread failed with %lu\n", GetLastError());
    }
    ok(WaitForQueries(&AdapterSeen, 1), "tcpip does not know the adapter\n");

    RemoveNdisDevice(FALSE, DevInst, InstanceId, Service);

    /* The other interfaces can be queried still, and it is gone. A query that
     * began before the removal may end after it */
    ok(WaitForQueries(&TablesRead, TablesRead + QUERY_THREADS), "No queries after the removal\n");
    Seen = AdapterSeen;
    ok(WaitForQueries(&TablesRead, TablesRead + QUERY_THREADS), "No queries after the removal\n");
    ok_eq_long(AdapterSeen, Seen);
    StopQueries = 1;
    for (i = 0; i < QUERY_THREADS; i++)
    {
        if (Threads[i] == NULL)
            continue;
        Wait = WaitForSingleObject(Threads[i], 20000);
        ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
        CloseHandle(Threads[i]);
    }
    BindTcpip(FALSE, FALSE);
}

typedef struct _REMOVAL
{
    DEVINST DevInst;
    PWSTR InstanceId;
    SC_HANDLE *Service;
} REMOVAL, *PREMOVAL;

static
DWORD
WINAPI
RemovalThread(
    _In_ PVOID Context)
{
    PREMOVAL Removal = Context;

    RemoveNdisDevice(FALSE, Removal->DevInst, Removal->InstanceId, Removal->Service);
    return 0;
}

static
DWORD
WINAPI
SendThread(
    _In_ PVOID Context)
{
    static CHAR Data[DATAGRAM_SIZE];
    struct sockaddr_in Address = { 0 };

    Address.sin_family = AF_INET;
    Address.sin_port = htons(9);
    Address.sin_addr.s_addr = inet_addr(TEST_BROADCAST);
    if (sendto(*(SOCKET *)Context, Data, sizeof(Data), 0, (struct sockaddr *)&Address,
               sizeof(Address)) != sizeof(Data))
        return WSAGetLastError();
    return ERROR_SUCCESS;
}

/* A socket with the address of the device. INVALID_SOCKET if tcpip does not have
 * that address, or not anymore */
static
SOCKET
OpenTestSocket(VOID)
{
    struct sockaddr_in Address = { 0 };
    BOOL Broadcast = TRUE;
    SOCKET Socket;

    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = inet_addr(TEST_ADDRESS);
    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (Socket == INVALID_SOCKET)
        return INVALID_SOCKET;
    if (bind(Socket, (struct sockaddr *)&Address, sizeof(Address)) ||
        setsockopt(Socket, SOL_SOCKET, SO_BROADCAST, (const char *)&Broadcast, sizeof(Broadcast)))
    {
        closesocket(Socket);
        return INVALID_SOCKET;
    }
    return Socket;
}

static
BOOLEAN
FragmentControl(
    _In_ HANDLE Device,
    _In_ ULONG Mode,
    _Out_ PNDIS5LOOP_RESULTS Results)
{
    DWORD Returned;
    BOOL Ok;

    RtlZeroMemory(Results, sizeof(*Results));
    Ok = DeviceIoControl(Device, IOCTL_NDIS5LOOP_HOLD_FRAGMENT, &Mode, sizeof(Mode),
                         Results, sizeof(*Results), &Returned, NULL);
    ok(Ok, "IOCTL failed with %lu\n", GetLastError());
    return !!Ok;
}

/* Installs the device with an address, and opens it and a socket with that address */
static
BOOLEAN
OpenSendTest(
    _Out_ DEVINST *DevInst,
    _Out_writes_(MAX_DEVICE_ID_LEN) PWSTR InstanceId,
    _Out_ PHANDLE Device,
    _Out_ SOCKET *Socket)
{
    WSADATA WsaData;
    INT Error;
    ULONG i;

    *Socket = INVALID_SOCKET;
    SetServiceValue(NDIS5LOOP_FRAGMENTS, 0);
    if (!BindTcpip(TRUE, TRUE))
        return FALSE;
    if (!InstallNdisDevice(&LoopDevice, FALSE, DevInst, InstanceId))
    {
        BindTcpip(FALSE, FALSE);
        return FALSE;
    }

    Error = WSAStartup(MAKEWORD(2, 2), &WsaData);
    ok_eq_int(Error, 0);
    *Device = CreateFileW(NDIS5LOOP_DOS_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(*Device != INVALID_HANDLE_VALUE, "Opening the device failed with %lu\n", GetLastError());
    if (*Device != INVALID_HANDLE_VALUE)
    {
        for (i = 0; i < 200 && *Socket == INVALID_SOCKET; i++)
        {
            *Socket = OpenTestSocket();
            if (*Socket == INVALID_SOCKET)
                Sleep(100);
        }
        ok(*Socket != INVALID_SOCKET, "No socket with the address of the device\n");
    }
    return TRUE;
}

static
VOID
CloseSendTest(
    _In_ SOCKET Socket)
{
    if (Socket != INVALID_SOCKET)
        closesocket(Socket);
    BindTcpip(FALSE, FALSE);
    WSACleanup();
}

/* Removes the device while the miniport is called with the first fragment of a
 * datagram: the sender needs the interface and the neighbor for the others
 * still. It keeps a processor busy */
static
VOID
TestSendingRemoval(
    _In_ DWORD Processors,
    _Inout_ SC_HANDLE *Service)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    HANDLE Device, Sender = NULL, Remover = NULL;
    SOCKET Socket;
    NDIS5LOOP_RESULTS Results;
    SOCKET Probe = 0;
    REMOVAL Removal;
    DWORD Wait, Error;
    ULONG i;

    trace("Removal while a datagram is sent\n");
    if (!OpenSendTest(&Removal.DevInst, InstanceId, &Device, &Socket))
        return;
    Removal.InstanceId = InstanceId;
    Removal.Service = Service;

    if (Socket != INVALID_SOCKET && FragmentControl(Device, NDIS5LOOP_FRAGMENT_HOLD, &Results))
    {
        Sender = CreateThread(NULL, 0, SendThread, &Socket, CREATE_SUSPENDED, NULL);
        ok(Sender != NULL, "CreateThread failed with %lu\n", GetLastError());
        /* The first processor may be the one that wakes the others */
        ok(SetThreadAffinityMask(Sender, (DWORD_PTR)1 << (Processors - 1)) != 0,
           "SetThreadAffinityMask failed with %lu\n", GetLastError());
        ResumeThread(Sender);
        for (i = 0; i < 100 && !Results.FragmentHeld; i++)
        {
            Sleep(10);
            if (!FragmentControl(Device, NDIS5LOOP_FRAGMENT_QUERY, &Results))
                break;
        }
        ok_eq_long(Results.FragmentHeld, 1L);
    }

    Remover = CreateThread(NULL, 0, RemovalThread, &Removal, 0, NULL);
    ok(Remover != NULL, "CreateThread failed with %lu\n", GetLastError());
    if (Sender != NULL)
    {
        /* tcpip has begun to remove the interface when its address is not valid
         * anymore. This does not call the miniport, as a query would */
        for (i = 0; i < 100 && Probe != INVALID_SOCKET; i++)
        {
            Probe = OpenTestSocket();
            if (Probe != INVALID_SOCKET)
                closesocket(Probe);
            Sleep(10);
        }
        ok(Probe == INVALID_SOCKET, "The interface is not removed\n");
        /* It cannot be done while the miniport is called */
        Wait = WaitForSingleObject(Remover, 500);
        ok_eq_ulong(Wait, (ULONG)WAIT_TIMEOUT);

        FragmentControl(Device, NDIS5LOOP_FRAGMENT_RELEASE, &Results);
        ok_eq_long(Results.TimedOut, 0L);
    }
    if (Device != INVALID_HANDLE_VALUE)
        CloseHandle(Device);
    if (Sender != NULL)
    {
        Wait = WaitForSingleObject(Sender, 20000);
        ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
        Error = ERROR_IO_PENDING;
        GetExitCodeThread(Sender, &Error);
        ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
        CloseHandle(Sender);
    }
    if (Remover != NULL)
    {
        Wait = WaitForSingleObject(Remover, 40000);
        ok_eq_ulong(Wait, (ULONG)WAIT_OBJECT_0);
        CloseHandle(Remover);
    }
    if (Sender != NULL)
        ok_eq_ulong(GetServiceValue(NDIS5LOOP_FRAGMENTS), 3UL);

    CloseSendTest(Socket);
}

/* Removes the device while tcpip waits for a lost fragment: the miniport has to
 * have the packets of the others back before it is halted */
static
VOID
TestLostFragment(
    _Inout_ SC_HANDLE *Service)
{
    WCHAR InstanceId[MAX_DEVICE_ID_LEN];
    NDIS5LOOP_RESULTS Results = { 0 };
    DEVINST DevInst;
    HANDLE Device;
    SOCKET Socket;
    DWORD Error;
    ULONG i;

    trace("Removal after a lost fragment\n");
    SetServiceValue(NDIS5LOOP_MISSING, MAXDWORD);
    if (!OpenSendTest(&DevInst, InstanceId, &Device, &Socket))
        return;

    if (Socket != INVALID_SOCKET && FragmentControl(Device, NDIS5LOOP_FRAGMENT_LOSE, &Results))
    {
        Error = SendThread(&Socket);
        ok_eq_ulong(Error, (ULONG)ERROR_SUCCESS);
        for (i = 0; i < 100 && Results.FragmentsIndicated < 2; i++)
        {
            Sleep(10);
            if (!FragmentControl(Device, NDIS5LOOP_FRAGMENT_QUERY, &Results))
                break;
        }
        ok_eq_long(Results.FragmentLost, 1L);
        ok_eq_long(Results.FragmentsIndicated, 2L);
    }
    if (Device != INVALID_HANDLE_VALUE)
        CloseHandle(Device);

    RemoveNdisDevice(FALSE, DevInst, InstanceId, Service);
    ok_eq_ulong(GetServiceValue(NDIS5LOOP_MISSING), 0UL);
    CloseSendTest(Socket);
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
    if (!InstallNdisDevice(&LoopDevice, FALSE, &DevInst, InstanceId))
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
                ok(Results.Transfers > 0, "No transfer\n");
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
            /* It keeps a processor busy during the close */
            if (Mode == NDIS5LOOP_HELD_REFUSE && SystemInfo.dwNumberOfProcessors < 2)
                continue;

            trace("Close with sends outstanding, mode %lu\n", Mode);
            if (RunTest(Device, IOCTL_NDIS5LOOP_CLOSE_SENDING, Mode, &Results))
            {
                ok_eq_hex(Results.CloseStatus, STATUS_PENDING);
                /* NDIS completes those that it did not give to the miniport */
                ok_eq_long(Results.SendsAtClose, 1L + (Mode == NDIS5LOOP_HELD_REFUSE));
                ok_eq_long(Results.ClosingSends, NDIS5LOOP_SENDS - 1L);
                ok_eq_long(Results.EarlyClose, 0L);
                ok_eq_long(Results.CloseCompletes, 1L);
                ok_eq_long(Results.CloseCompleteIrql, 0L);
                ok_eq_long(Results.Resets, (LONG)(Mode == NDIS5LOOP_HELD_HANG));
            }
        }
        CloseHandle(Device);
    }

    RemoveNdisDevice(FALSE, DevInst, InstanceId, &Service);
    ok_eq_ulong(GetHalts(), 1UL);

    TestFailedStart(OID_802_3_CURRENT_ADDRESS, &Service);
    TestFailedStart(OID_802_3_MAXIMUM_LIST_SIZE, &Service);

    if (SystemInfo.dwNumberOfProcessors > 1)
        TestSendingRemoval(SystemInfo.dwNumberOfProcessors, &Service);
    TestLostFragment(&Service);
    TestQueriedRemoval(&Service);

    if (Service)
        KmtDeleteService(SERVICE_NAME, &Service);
}
