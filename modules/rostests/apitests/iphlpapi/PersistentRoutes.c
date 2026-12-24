/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that the routes of "route -p add" come back with the address
 */

#include <apitest.h>
#include <winsock2.h>
#include <iphlpapi.h>
#include <winreg.h>
#include <stdio.h>

#define ROUTE_METRIC 77

static
BOOL
FindRoute(
    _In_ PCSTR Destination,
    _Out_ PMIB_IPFORWARDROW Route)
{
    PMIB_IPFORWARDTABLE Table;
    ULONG Size = 0;
    BOOL Found = FALSE;
    DWORD i;

    if (GetIpForwardTable(NULL, &Size, FALSE) != ERROR_INSUFFICIENT_BUFFER)
        return FALSE;
    Table = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Table)
        return FALSE;
    if (GetIpForwardTable(Table, &Size, FALSE) == NO_ERROR)
    {
        for (i = 0; i < Table->dwNumEntries && !Found; i++)
        {
            if (Table->table[i].dwForwardDest == inet_addr(Destination))
            {
                *Route = Table->table[i];
                Found = TRUE;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Table);
    return Found;
}

static
BOOL
FindAdapter(
    _In_ DWORD Index,
    _Out_ PIP_ADAPTER_INDEX_MAP Adapter)
{
    PIP_INTERFACE_INFO Info;
    ULONG Size = 0;
    BOOL Found = FALSE;
    LONG i;

    if (GetInterfaceInfo(NULL, &Size) != ERROR_INSUFFICIENT_BUFFER)
        return FALSE;
    Info = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Info)
        return FALSE;
    if (GetInterfaceInfo(Info, &Size) == NO_ERROR)
    {
        for (i = 0; i < Info->NumAdapters && !Found; i++)
        {
            if (Info->Adapter[i].Index == Index)
            {
                *Adapter = Info->Adapter[i];
                Found = TRUE;
            }
        }
    }
    HeapFree(GetProcessHeap(), 0, Info);
    return Found;
}

static
BOOL
IsDhcpEnabled(
    _In_ DWORD Index)
{
    PIP_ADAPTER_INFO Info, Current;
    ULONG Size = 0;
    BOOL Enabled = FALSE;

    if (GetAdaptersInfo(NULL, &Size) != ERROR_BUFFER_OVERFLOW)
        return FALSE;
    Info = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Info)
        return FALSE;
    if (GetAdaptersInfo(Info, &Size) == NO_ERROR)
    {
        for (Current = Info; Current; Current = Current->Next)
        {
            if (Current->Index == Index)
                Enabled = Current->DhcpEnabled;
        }
    }
    HeapFree(GetProcessHeap(), 0, Info);
    return Enabled;
}

START_TEST(PersistentRoutes)
{
    static const PCSTR Bad[] =
    {
        "198.51.100.0,255.255.255.0,192.0.2.1,77",      /* its gateway is in no network of ours */
        "198.51.100.128,255.255.255.192,%s",            /* no metric */
        "198.51.100.64,255.255.255.192,%s,x",
        "198.51.100.300,255.255.255.192,%s,77",
        "no route",
        ""
    };
    MIB_IPFORWARDROW Default, Route;
    IP_ADAPTER_INDEX_MAP Adapter;
    CHAR Names[RTL_NUMBER_OF(Bad) + 1][128], Gateway[16];
    struct in_addr Address;
    HKEY Key;
    DWORD Error;
    ULONG i;

    if (GetBestRoute(inet_addr("8.8.8.8"), 0, &Default) != NO_ERROR || Default.dwForwardDest != 0)
    {
        skip("No default route\n");
        return;
    }
    if (!IsDhcpEnabled(Default.dwForwardIfIndex))
    {
        skip("The address is not from DHCP\n");
        return;
    }
    if (!FindAdapter(Default.dwForwardIfIndex, &Adapter))
    {
        skip("No adapter of the default route\n");
        return;
    }
    Address.s_addr = Default.dwForwardNextHop;
    lstrcpynA(Gateway, inet_ntoa(Address), sizeof(Gateway));

    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE,
                            L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\PersistentRoutes",
                            0, NULL, 0, KEY_SET_VALUE, NULL, &Key, NULL);
    if (Error != ERROR_SUCCESS)
    {
        skip("Cannot write the routes: %lu\n", Error);
        return;
    }

    /* the wrong ones first, so that they are in the way of the right one */
    for (i = 0; i < RTL_NUMBER_OF(Bad); i++)
        sprintf(Names[i], Bad[i], Gateway);
    sprintf(Names[i], "203.0.113.0,255.255.255.0,%s,%d", Gateway, ROUTE_METRIC);
    for (i = 0; i < RTL_NUMBER_OF(Names); i++)
    {
        Error = RegSetValueExA(Key, Names[i], 0, REG_SZ, (const BYTE *)"", 1);
        ok(Error == ERROR_SUCCESS, "'%s': error %lu\n", Names[i], Error);
    }

    ok(!FindRoute("203.0.113.0", &Route), "The route is there already\n");

    /* the address goes and comes back, as at the start of the system */
    Error = IpReleaseAddress(&Adapter);
    ok(Error == NO_ERROR, "IpReleaseAddress returned %lu\n", Error);
    if (Error == NO_ERROR)
    {
        ok(!FindRoute("203.0.113.0", &Route), "There is a route without an address\n");
        Error = IpRenewAddress(&Adapter);
        ok(Error == NO_ERROR, "IpRenewAddress returned %lu\n", Error);

        /* IpRenewAddress returns when the lease is there */
        ok(FindRoute("0.0.0.0", &Route), "The default route did not come back\n");

        ok(FindRoute("203.0.113.0", &Route), "The persistent route is missing\n");
        if (FindRoute("203.0.113.0", &Route))
        {
            ok(Route.dwForwardMask == inet_addr("255.255.255.0"), "Mask 0x%lx\n", Route.dwForwardMask);
            ok(Route.dwForwardNextHop == Default.dwForwardNextHop, "Gateway 0x%lx\n", Route.dwForwardNextHop);
            ok(Route.dwForwardIfIndex == Default.dwForwardIfIndex, "Interface %lu\n", Route.dwForwardIfIndex);
            /* since Vista, the metric of the interface is added */
            ok(Route.dwForwardMetric1 >= ROUTE_METRIC, "Metric %lu\n", Route.dwForwardMetric1);
            Error = DeleteIpForwardEntry(&Route);
            ok(Error == NO_ERROR, "DeleteIpForwardEntry returned %lu\n", Error);
        }
        ok(!FindRoute("198.51.100.0", &Route), "A route without a reachable gateway\n");
        ok(!FindRoute("198.51.100.128", &Route), "A route without a metric\n");
        ok(!FindRoute("198.51.100.64", &Route), "A route with a bad metric\n");
    }

    for (i = 0; i < RTL_NUMBER_OF(Names); i++)
        RegDeleteValueA(Key, Names[i]);
    RegCloseKey(Key);
}
