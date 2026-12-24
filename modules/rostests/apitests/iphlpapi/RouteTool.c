/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test that route.exe finds the interface of a gateway, and that errors are reported
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <stdio.h>
#include <winsock2.h>
#include <iphlpapi.h>

/* TEST-NET-2 and TEST-NET-3 */
#define TEST_NET  "198.51.100.0"
#define TEST_MASK "255.255.255.0"
#define TEST_HOST "203.0.113.7"

static
DWORD
RunRoute(PCSTR Arguments)
{
    PROCESS_INFORMATION Process;
    STARTUPINFOA Startup = { sizeof(Startup) };
    CHAR CommandLine[128];
    DWORD ExitCode = ~0u;

    sprintf(CommandLine, "route.exe %s", Arguments);
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &Startup, &Process))
    {
        ok(0, "route.exe did not start, error %lu\n", GetLastError());
        return ExitCode;
    }
    WaitForSingleObject(Process.hProcess, 10000);
    GetExitCodeProcess(Process.hProcess, &ExitCode);
    CloseHandle(Process.hThread);
    CloseHandle(Process.hProcess);
    return ExitCode;
}

static
BOOL
FindRoute(DWORD Dest, PMIB_IPFORWARDROW Row)
{
    PMIB_IPFORWARDTABLE Table = NULL;
    ULONG Size = 0;
    DWORD i;
    BOOL Found = FALSE;

    while (GetIpForwardTable(Table, &Size, FALSE) == ERROR_INSUFFICIENT_BUFFER)
    {
        free(Table);
        Table = calloc(1, Size);
        if (!Table)
            return FALSE;
    }
    for (i = 0; Table && i < Table->dwNumEntries && !Found; i++)
    {
        if (Table->table[i].dwForwardDest == Dest)
        {
            *Row = Table->table[i];
            Found = TRUE;
        }
    }
    free(Table);
    return Found;
}

/* Whether the interface has an address in the network of the gateway. Two
 * interfaces can be in the same network, and either is right then. */
static
BOOL
InterfaceReaches(PMIB_IPADDRTABLE Table, DWORD IfIndex, DWORD Gateway)
{
    DWORD i;

    for (i = 0; i < Table->dwNumEntries; i++)
    {
        if (Table->table[i].dwIndex == IfIndex && Table->table[i].dwAddr != 0 &&
            ((Table->table[i].dwAddr ^ Gateway) & Table->table[i].dwMask) == 0)
        {
            return TRUE;
        }
    }
    return FALSE;
}

/* A gateway that no interface has a network for is refused */
static
void
TestUnreachable(PMIB_IPADDRTABLE Table, PMIB_IPFORWARDROW Route)
{
    static const PCSTR Gateways[] = { "10.9.9.9", "172.30.9.9", "198.51.100.9" };
    MIB_IPFORWARDROW Row;
    CHAR Arguments[96];
    DWORD Gateway, Error, i, k;

    for (i = 0; i < ARRAYSIZE(Gateways); i++)
    {
        Gateway = inet_addr(Gateways[i]);
        for (k = 0; k < Table->dwNumEntries; k++)
        {
            if (InterfaceReaches(Table, Table->table[k].dwIndex, Gateway))
                break;
        }
        if (k == Table->dwNumEntries)
            break;
    }
    if (i == ARRAYSIZE(Gateways))
    {
        skip("All gateways can be reached\n");
        return;
    }

    Route->dwForwardNextHop = Gateway;
    Error = CreateIpForwardEntry(Route);
    ok_eq_ulong(Error, (ULONG)ERROR_INVALID_PARAMETER);
    ok(!FindRoute(Route->dwForwardDest, &Row), "The route was added\n");
    if (Error == NO_ERROR)
        DeleteIpForwardEntry(Route);

    sprintf(Arguments, "add %s mask %s %s", TEST_NET, TEST_MASK, Gateways[i]);
    ok(RunRoute(Arguments) != 0, "The tool reports no error\n");
    ok(!FindRoute(Route->dwForwardDest, &Row), "The tool added the route\n");
    RunRoute("delete " TEST_NET);
}

static
void
TestGateway(PMIB_IPADDRTABLE Table, DWORD Gateway)
{
    MIB_IPFORWARDROW Row;
    struct in_addr Address;
    CHAR Arguments[96], GatewayString[16];
    DWORD ExitCode;

    Address.s_addr = Gateway;
    strcpy(GatewayString, inet_ntoa(Address));

    sprintf(Arguments, "add %s mask %s %s", TEST_NET, TEST_MASK, GatewayString);
    ExitCode = RunRoute(Arguments);
    ok_eq_ulong(ExitCode, 0UL);
    if (FindRoute(inet_addr(TEST_NET), &Row))
    {
        ok_eq_hex(Row.dwForwardMask, inet_addr(TEST_MASK));
        ok_eq_hex(Row.dwForwardNextHop, Gateway);
        ok(InterfaceReaches(Table, Row.dwForwardIfIndex, Gateway),
           "Interface %lu does not reach %s\n", Row.dwForwardIfIndex, GatewayString);
    }
    else
    {
        ok(0, "The route through %s was not added\n", GatewayString);
    }
    RunRoute("delete " TEST_NET);
    ok(!FindRoute(inet_addr(TEST_NET), &Row), "The route is still there\n");

    /* Without a mask it is the route to a host */
    sprintf(Arguments, "add %s %s", TEST_HOST, GatewayString);
    ExitCode = RunRoute(Arguments);
    ok_eq_ulong(ExitCode, 0UL);
    if (FindRoute(inet_addr(TEST_HOST), &Row))
    {
        ok_eq_hex(Row.dwForwardMask, 0xFFFFFFFF);
        ok(InterfaceReaches(Table, Row.dwForwardIfIndex, Gateway),
           "Interface %lu does not reach %s\n", Row.dwForwardIfIndex, GatewayString);
    }
    else
    {
        ok(0, "The route to a host was not added\n");
    }
    RunRoute("delete " TEST_HOST);
    ok(!FindRoute(inet_addr(TEST_HOST), &Row), "The route to a host is still there\n");
}

/* Counts the persistent routes whose value begins with the text */
static
DWORD
CountPersistentRoutes(PCSTR Prefix)
{
    CHAR Name[64];
    DWORD Index, Length, Count = 0;
    HKEY hKey;

    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE,
                      "SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\PersistentRoutes",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS)
    {
        return 0;
    }
    for (Index = 0; Length = sizeof(Name), RegEnumValueA(hKey, Index, Name, &Length, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; Index++)
    {
        if (!strncmp(Name, Prefix, strlen(Prefix)))
            Count++;
    }
    RegCloseKey(hKey);
    return Count;
}

/* A persistent route is active at once, and deleting a route removes both */
static
void
TestPersistent(DWORD Gateway)
{
    MIB_IPFORWARDROW Row;
    struct in_addr Address;
    CHAR Arguments[96], GatewayString[16];
    DWORD ExitCode;

    Address.s_addr = Gateway;
    strcpy(GatewayString, inet_ntoa(Address));

    ok_eq_ulong(CountPersistentRoutes("198.51.100."), 0UL);
    sprintf(Arguments, "-p add %s mask 255.255.255.128 %s", TEST_NET, GatewayString);
    ExitCode = RunRoute(Arguments);
    ok_eq_ulong(ExitCode, 0UL);
    sprintf(Arguments, "-p add 198.51.100.128 mask 255.255.255.128 %s", GatewayString);
    ExitCode = RunRoute(Arguments);
    ok_eq_ulong(ExitCode, 0UL);

    ok(FindRoute(inet_addr(TEST_NET), &Row), "The first route is not active\n");
    ok(FindRoute(inet_addr("198.51.100.128"), &Row), "The second route is not active\n");
    ok_eq_ulong(CountPersistentRoutes("198.51.100."), 2UL);

    ExitCode = RunRoute("delete 198.51.100.*");
    ok_eq_ulong(ExitCode, 0UL);
    ok(!FindRoute(inet_addr(TEST_NET), &Row), "The first route is still active\n");
    ok(!FindRoute(inet_addr("198.51.100.128"), &Row), "The second route is still active\n");
    ok_eq_ulong(CountPersistentRoutes("198.51.100."), 0UL);
}

START_TEST(RouteTool)
{
    PMIB_IPADDRTABLE Table;
    MIB_IPFORWARDROW Route = { 0 }, Row;
    struct in_addr Address;
    ULONG Size = 0, Count = 0;
    DWORD i, Error;

    GetIpAddrTable(NULL, &Size, FALSE);
    Table = calloc(1, Size);
    if (!Table || GetIpAddrTable(Table, &Size, FALSE) != NO_ERROR)
    {
        skip("No address table\n");
        free(Table);
        return;
    }

    /* An interface that does not exist, and the loopback without an index */
    Route.dwForwardDest = inet_addr(TEST_NET);
    Route.dwForwardMask = inet_addr(TEST_MASK);
    Route.dwForwardType = MIB_IPROUTE_TYPE_INDIRECT;
    Route.dwForwardProto = MIB_IPPROTO_NETMGMT;
    Route.dwForwardMetric1 = 1;
    for (i = 0; i < Table->dwNumEntries; i++)
    {
        Address.s_addr = Table->table[i].dwAddr;
        /* Needs room for a neighbor */
        if (!Address.s_addr || Address.S_un.S_un_b.s_b1 == 127 || (Table->table[i].dwMask >> 24) != 0)
            continue;
        Address.S_un.S_un_b.s_b4 = (Address.S_un.S_un_b.s_b4 == 250) ? 251 : 250;
        Count++;

        Route.dwForwardNextHop = Address.s_addr;
        Route.dwForwardIfIndex = 0;
        Error = CreateIpForwardEntry(&Route);
        ok(Error != NO_ERROR, "A route without an interface was added\n");
        Route.dwForwardIfIndex = 0x7FFFFF;
        Error = CreateIpForwardEntry(&Route);
        ok(Error != NO_ERROR, "A route on an unknown interface was added\n");
        ok(!HRESULT_SEVERITY(Error), "The error is a status: 0x%lx\n", Error);
        Route.dwForwardIfIndex = Table->table[i].dwIndex;
        Error = DeleteIpForwardEntry(&Route);
        ok(Error != NO_ERROR, "A missing route was deleted\n");
        ok(!FindRoute(Route.dwForwardDest, &Row), "There is a route\n");

        TestGateway(Table, Address.s_addr);
        TestPersistent(Address.s_addr);
        TestUnreachable(Table, &Route);
    }
    if (Count == 0)
        skip("No interface with an address\n");
    free(Table);
}
