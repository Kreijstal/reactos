/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that adding a route does not change the metric of the interface
 */

#include <apitest.h>

#if (DLL_EXPORT_VERSION >= 0x600)

#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include "adapter.h"

#define INTERFACE_METRIC 55
#define ROUTE_METRIC 77
#define KEY "SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces\\"

static DWORD (WINAPI *pCreateIpForwardEntry2)(const MIB_IPFORWARD_ROW2 *);
static DWORD (WINAPI *pDeleteIpForwardEntry2)(const MIB_IPFORWARD_ROW2 *);

/* The first adapter that DHCP gave an address and a gateway, or the one with this name */
static
BOOL
FindAdapter(
    _Inout_updates_(Size) PSTR Name,
    _In_ DWORD Size,
    _Out_ PDWORD Index,
    _Out_ PDWORD Gateway)
{
    PIP_ADAPTER_INFO Info, Current;
    ULONG Length = 0;
    BOOL Found = FALSE;

    if (GetAdaptersInfo(NULL, &Length) != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Info = HeapAlloc(GetProcessHeap(), 0, Length);
    if (!Info)
        return FALSE;
    if (GetAdaptersInfo(Info, &Length) == NO_ERROR)
    {
        for (Current = Info; Current && !Found; Current = Current->Next)
        {
            *Gateway = inet_addr(Current->GatewayList.IpAddress.String);
            if (Current->DhcpEnabled && *Gateway != 0 && *Gateway != INADDR_NONE &&
                (!Name[0] || !lstrcmpiA(Current->AdapterName, Name)))
            {
                lstrcpynA(Name, Current->AdapterName, Size);
                *Index = Current->Index;
                Found = TRUE;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Info);
    return Found;
}

/* The metric of an interface is read when the adapter starts */
static
BOOL
RestartAdapter(
    _Inout_updates_(Size) PSTR Name,
    _In_ DWORD Size,
    _Out_ PDWORD Index,
    _Out_ PDWORD Gateway)
{
    WCHAR Guid[64];
    DWORD i;

    MultiByteToWideChar(CP_ACP, 0, Name, -1, Guid, _countof(Guid));
    ChangeAdapterState(Guid, DICS_DISABLE);
    ChangeAdapterState(Guid, DICS_ENABLE);
    for (i = 0; i < 600; i++)
    {
        if (FindAdapter(Name, Size, Index, Gateway))
            return TRUE;
        Sleep(100);
    }
    return FALSE;
}

static
DWORD
GetRouteMetric(
    _In_ DWORD Destination)
{
    PMIB_IPFORWARDTABLE Table;
    ULONG Size = 0;
    DWORD i, Metric = 0;

    if (GetIpForwardTable(NULL, &Size, FALSE) != ERROR_INSUFFICIENT_BUFFER)
        return 0;
    Table = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Table)
        return 0;
    if (GetIpForwardTable(Table, &Size, FALSE) == NO_ERROR)
    {
        for (i = 0; i < Table->dwNumEntries; i++)
        {
            if (Table->table[i].dwForwardDest == Destination)
                Metric = Table->table[i].dwForwardMetric1;
        }
    }
    HeapFree(GetProcessHeap(), 0, Table);
    return Metric;
}

/* Metric 0 is the metric of the interface */
static
VOID
AddRoute(
    _Out_ PMIB_IPFORWARD_ROW2 Row,
    _In_ PCSTR Destination,
    _In_ DWORD Index,
    _In_ DWORD Gateway,
    _In_ ULONG Metric)
{
    DWORD Error;

    ZeroMemory(Row, sizeof(*Row));
    Row->InterfaceIndex = Index;
    Row->DestinationPrefix.Prefix.si_family = AF_INET;
    Row->DestinationPrefix.Prefix.Ipv4.sin_addr.s_addr = inet_addr(Destination);
    Row->DestinationPrefix.PrefixLength = 24;
    Row->NextHop.si_family = AF_INET;
    Row->NextHop.Ipv4.sin_addr.s_addr = Gateway;
    Row->ValidLifetime = 0xffffffff;
    Row->PreferredLifetime = 0xffffffff;
    Row->Metric = Metric;
    Row->Protocol = MIB_IPPROTO_NETMGMT;
    Error = pCreateIpForwardEntry2(Row);
    ok(Error == NO_ERROR, "%s: CreateIpForwardEntry2 returned %lu\n", Destination, Error);
}

START_TEST(RouteMetric)
{
    HMODULE Library = GetModuleHandleW(L"iphlpapi.dll");
    MIB_IPFORWARD_ROW2 First, Other, Second;
    CHAR Name[MAX_ADAPTER_NAME_LENGTH + 4] = "", Path[MAX_PATH];
    DWORD Index, Gateway, Metric, OldMetric, Size, Type, Value = INTERFACE_METRIC;
    BOOL HadMetric;
    LONG Error;
    HKEY Key;

    pCreateIpForwardEntry2 = (PVOID)GetProcAddress(Library, "CreateIpForwardEntry2");
    pDeleteIpForwardEntry2 = (PVOID)GetProcAddress(Library, "DeleteIpForwardEntry2");
    if (!pCreateIpForwardEntry2 || !pDeleteIpForwardEntry2)
    {
        skip("No CreateIpForwardEntry2\n");
        return;
    }
    if (!FindAdapter(Name, sizeof(Name), &Index, &Gateway))
    {
        skip("Needs an address and a gateway from DHCP\n");
        return;
    }

    wsprintfA(Path, KEY "%s", Name);
    Error = RegOpenKeyExA(HKEY_LOCAL_MACHINE, Path, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &Key);
    ok(Error == ERROR_SUCCESS, "Cannot open the key of the interface: %ld\n", Error);
    if (Error != ERROR_SUCCESS)
        return;
    Size = sizeof(OldMetric);
    HadMetric = RegQueryValueExA(Key, "InterfaceMetric", NULL, &Type, (PBYTE)&OldMetric, &Size) == ERROR_SUCCESS;
    Error = RegSetValueExA(Key, "InterfaceMetric", 0, REG_DWORD, (PBYTE)&Value, sizeof(Value));
    ok(Error == ERROR_SUCCESS, "Cannot set the metric: %ld\n", Error);

    if (RestartAdapter(Name, sizeof(Name), &Index, &Gateway))
    {
        AddRoute(&First, "203.0.113.0", Index, Gateway, 0);
        Metric = GetRouteMetric(inet_addr("203.0.113.0"));
        ok(Metric == INTERFACE_METRIC, "First route: metric %lu\n", Metric);

        AddRoute(&Other, "198.51.100.0", Index, Gateway, ROUTE_METRIC);
        Metric = GetRouteMetric(inet_addr("198.51.100.0"));
        ok(Metric >= ROUTE_METRIC, "Route with a metric: metric %lu\n", Metric);

        AddRoute(&Second, "192.0.2.0", Index, Gateway, 0);
        Metric = GetRouteMetric(inet_addr("192.0.2.0"));
        ok(Metric == INTERFACE_METRIC, "Second route: metric %lu\n", Metric);

        pDeleteIpForwardEntry2(&First);
        pDeleteIpForwardEntry2(&Other);
        pDeleteIpForwardEntry2(&Second);
    }
    else
    {
        ok(FALSE, "No address after the restart of the adapter\n");
    }

    if (HadMetric)
        RegSetValueExA(Key, "InterfaceMetric", 0, REG_DWORD, (PBYTE)&OldMetric, sizeof(OldMetric));
    else
        RegDeleteValueA(Key, "InterfaceMetric");
    RegCloseKey(Key);
    ok(RestartAdapter(Name, sizeof(Name), &Index, &Gateway), "No address at the end\n");
}

#else

START_TEST(RouteMetric)
{
    skip("No CreateIpForwardEntry2 before NT 6.0\n");
}

#endif
