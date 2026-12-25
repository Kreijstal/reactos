/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the metric of routes and interfaces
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
            if (*Gateway != 0 && *Gateway != INADDR_NONE &&
                (Name[0] ? !lstrcmpiA(Current->AdapterName, Name) : Current->DhcpEnabled))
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

/* The metric that Windows gives an interface according to its speed */
static
DWORD
GetAutomaticMetric(
    _In_ DWORD Index)
{
    MIB_IFROW Row;
    DWORD Error;

    ZeroMemory(&Row, sizeof(Row));
    Row.dwIndex = Index;
    Error = GetIfEntry(&Row);
    ok(Error == NO_ERROR, "GetIfEntry returned %lu\n", Error);
    trace("Speed %lu\n", Row.dwSpeed);

    if (Row.dwSpeed > 2000000000)
        return 5;
    if (Row.dwSpeed > 200000000)
        return 10;
    if (Row.dwSpeed > 80000000)
        return 20;
    if (Row.dwSpeed > 20000000)
        return 25;
    if (Row.dwSpeed > 4000000)
        return 30;
    if (Row.dwSpeed > 500000)
        return 40;
    return 50;
}

static
VOID
SetString(
    _In_ HKEY Key,
    _In_ PCSTR Name,
    _In_ PCSTR Value)
{
    CHAR Buffer[32] = "";
    LONG Error;

    /* These are lists */
    lstrcpynA(Buffer, Value, sizeof(Buffer) - 1);
    Error = RegSetValueExA(Key, Name, 0, REG_MULTI_SZ, (PBYTE)Buffer, lstrlenA(Buffer) + 2);
    ok(Error == ERROR_SUCCESS, "Cannot set %s: %ld\n", Name, Error);
}

static
VOID
TestInterfaceMetric(
    _In_ HKEY Key,
    _Inout_updates_(Size) PSTR Name,
    _In_ DWORD Size)
{
    MIB_IPFORWARD_ROW2 First, Other, Second;
    DWORD Index, Gateway, Metric, Value = INTERFACE_METRIC;
    LONG Error;

    Error = RegSetValueExA(Key, "InterfaceMetric", 0, REG_DWORD, (PBYTE)&Value, sizeof(Value));
    ok(Error == ERROR_SUCCESS, "Cannot set the metric: %ld\n", Error);

    if (RestartAdapter(Name, Size, &Index, &Gateway))
    {
        AddRoute(&First, "203.0.113.0", Index, Gateway, 0);
        Metric = GetRouteMetric(inet_addr("203.0.113.0"));
        ok(Metric == INTERFACE_METRIC, "First route: metric %lu\n", Metric);

        AddRoute(&Other, "198.51.100.0", Index, Gateway, ROUTE_METRIC);
        Metric = GetRouteMetric(inet_addr("198.51.100.0"));
        ok(Metric >= ROUTE_METRIC, "Route with a metric: metric %lu\n", Metric);

        /* The other route did not change the interface */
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
    RegDeleteValueA(Key, "InterfaceMetric");
}

static
VOID
TestAutomaticMetric(
    _In_ HKEY Key,
    _Inout_updates_(Size) PSTR Name,
    _In_ DWORD Size,
    _In_ DWORD OldGateway)
{
    MIB_IPFORWARD_ROW2 Route;
    DWORD Index, Gateway, Metric, Expected, Dhcp = 0;
    struct in_addr Address;
    CHAR AddressString[16], GatewayString[16];
    LONG Error;

    if (!RestartAdapter(Name, Size, &Index, &Gateway))
    {
        ok(FALSE, "No address after the restart of the adapter\n");
        return;
    }
    Expected = GetAutomaticMetric(Index);
    AddRoute(&Route, "203.0.113.0", Index, Gateway, 0);
    Metric = GetRouteMetric(inet_addr("203.0.113.0"));
    ok(Metric == Expected, "Route: metric %lu, expected %lu\n", Metric, Expected);
    pDeleteIpForwardEntry2(&Route);

    /* With a static address, the default route is made when the adapter starts.
     * Any free address of the network of the gateway will do */
    Address.s_addr = OldGateway;
    lstrcpynA(GatewayString, inet_ntoa(Address), sizeof(GatewayString));
    Address.S_un.S_un_b.s_b4 = (Address.S_un.S_un_b.s_b4 == 77) ? 78 : 77;
    lstrcpynA(AddressString, inet_ntoa(Address), sizeof(AddressString));
    SetString(Key, "IPAddress", AddressString);
    SetString(Key, "SubnetMask", "255.255.255.0");
    SetString(Key, "DefaultGateway", GatewayString);
    Error = RegSetValueExA(Key, "EnableDHCP", 0, REG_DWORD, (PBYTE)&Dhcp, sizeof(Dhcp));
    ok(Error == ERROR_SUCCESS, "Cannot disable DHCP: %ld\n", Error);

    if (RestartAdapter(Name, Size, &Index, &Gateway))
    {
        ok(Gateway == OldGateway, "Gateway 0x%lx\n", Gateway);
        Metric = GetRouteMetric(0);
        ok(Metric == Expected, "Static default route: metric %lu, expected %lu\n", Metric, Expected);
    }
    else
    {
        ok(FALSE, "No gateway with a static address\n");
    }

    Dhcp = 1;
    RegSetValueExA(Key, "EnableDHCP", 0, REG_DWORD, (PBYTE)&Dhcp, sizeof(Dhcp));
    RegDeleteValueA(Key, "IPAddress");
    RegDeleteValueA(Key, "SubnetMask");
    RegDeleteValueA(Key, "DefaultGateway");
}

START_TEST(RouteMetric)
{
    HMODULE Library = GetModuleHandleW(L"iphlpapi.dll");
    CHAR Name[MAX_ADAPTER_NAME_LENGTH + 4] = "", Path[MAX_PATH];
    DWORD Index, Gateway;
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
    if (RegQueryValueExA(Key, "InterfaceMetric", NULL, NULL, NULL, NULL) == ERROR_SUCCESS)
    {
        skip("The interface has a metric\n");
        RegCloseKey(Key);
        return;
    }

    TestInterfaceMetric(Key, Name, sizeof(Name));
    TestAutomaticMetric(Key, Name, sizeof(Name), Gateway);
    RegCloseKey(Key);

    /* As it was */
    ok(RestartAdapter(Name, sizeof(Name), &Index, &Gateway), "No address at the end\n");
}

#else

START_TEST(RouteMetric)
{
    skip("No CreateIpForwardEntry2 before NT 6.0\n");
}

#endif
