/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test which one of two adapters in the same network is used
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <winsock2.h>
#include <iphlpapi.h>

static ULONG AddressBuffer[1024], RouteBuffer[4096], ConnectionBuffer[8192];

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
    trace("Interface %lu: speed %lu\n", Index, Row.dwSpeed);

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

/* The metric of a route that Windows Vista and later show has more parts */
static
DWORD
GetRouteMetric(
    _In_ DWORD Destination,
    _In_ DWORD Index)
{
    PMIB_IPFORWARDTABLE Table = (PMIB_IPFORWARDTABLE)RouteBuffer;
    ULONG Size = sizeof(RouteBuffer);
    DWORD i;

    if (GetIpForwardTable(Table, &Size, FALSE) != NO_ERROR)
        return 0;
    for (i = 0; i < Table->dwNumEntries; i++)
    {
        if (Table->table[i].dwForwardDest == Destination &&
            Table->table[i].dwForwardIfIndex == Index)
        {
            return Table->table[i].dwForwardMetric1;
        }
    }
    return 0;
}

/* The local address of a connection to a machine that does not answer */
static
DWORD
GetSourceAddress(
    _In_ DWORD Destination)
{
    PMIB_TCPTABLE Table = (PMIB_TCPTABLE)ConnectionBuffer;
    ULONG Size = sizeof(ConnectionBuffer), One = 1;
    struct sockaddr_in Address;
    DWORD i, Source = 0, Error;
    SOCKET Socket;

    Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Socket != INVALID_SOCKET, "socket failed\n");
    ioctlsocket(Socket, FIONBIO, &One);
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = Destination;
    Address.sin_port = htons(4243);
    connect(Socket, (struct sockaddr *)&Address, sizeof(Address));
    Error = WSAGetLastError();
    ok(Error == WSAEWOULDBLOCK, "connect failed with %lu\n", Error);

    Error = GetTcpTable(Table, &Size, FALSE);
    ok(Error == NO_ERROR, "GetTcpTable returned %lu\n", Error);
    for (i = 0; Error == NO_ERROR && i < Table->dwNumEntries; i++)
    {
        if (Table->table[i].dwRemoteAddr == Destination &&
            Table->table[i].dwRemotePort == Address.sin_port)
        {
            Source = Table->table[i].dwLocalAddr;
        }
    }
    closesocket(Socket);
    return Source;
}

static
VOID
TestDestination(
    _In_ DWORD Destination,
    _In_ PMIB_IPADDRROW Expected)
{
    DWORD Source, Index = 0, Error;

    Error = GetBestInterface(Destination, &Index);
    ok(Error == NO_ERROR, "0x%lx: GetBestInterface returned %lu\n", Destination, Error);
    ok(Index == Expected->dwIndex, "0x%lx: best interface %lu, expected %lu\n",
       Destination, Index, Expected->dwIndex);

    Source = GetSourceAddress(Destination);
    ok(Source == Expected->dwAddr, "0x%lx: sent from 0x%lx, expected 0x%lx\n",
       Destination, Source, Expected->dwAddr);
}

START_TEST(RouteChoice)
{
    PMIB_IPADDRTABLE Table = (PMIB_IPADDRTABLE)AddressBuffer;
    PMIB_IPADDRROW First = NULL, Second = NULL, Fast;
    DWORD i, j, FirstMetric, SecondMetric, Network, Metric;
    ULONG Size;
    WSADATA WsaData;

    WSAStartup(MAKEWORD(2, 2), &WsaData);

    /* DHCP can need a while for the second one */
    for (i = 0; i < 20 && !Second; i++)
    {
        if (i > 0)
            Sleep(1000);
        Size = sizeof(AddressBuffer);
        if (GetIpAddrTable(Table, &Size, FALSE) != NO_ERROR)
            continue;
        for (j = 0, First = NULL; j < Table->dwNumEntries && !Second; j++)
        {
            if (Table->table[j].dwAddr == 0 || (Table->table[j].dwAddr & 0xff) == 127)
                continue;
            if (!First)
                First = &Table->table[j];
            else if ((Table->table[j].dwAddr & Table->table[j].dwMask) == (First->dwAddr & First->dwMask))
                Second = &Table->table[j];
        }
    }
    if (!Second)
    {
        skip("Needs two adapters in the same network\n");
        WSACleanup();
        return;
    }

    FirstMetric = GetAutomaticMetric(First->dwIndex);
    SecondMetric = GetAutomaticMetric(Second->dwIndex);
    if (FirstMetric == SecondMetric)
    {
        skip("Both adapters have the same speed\n");
        WSACleanup();
        return;
    }
    Fast = (FirstMetric < SecondMetric) ? First : Second;

    Network = First->dwAddr & First->dwMask;
    Metric = GetRouteMetric(Network, First->dwIndex);
    ok(Metric >= FirstMetric, "Metric %lu, expected %lu\n", Metric, FirstMetric);
    Metric = GetRouteMetric(Network, Second->dwIndex);
    ok(Metric >= SecondMetric, "Metric %lu, expected %lu\n", Metric, SecondMetric);
    Metric = GetRouteMetric(0, First->dwIndex);
    ok(Metric == FirstMetric, "Default route: metric %lu, expected %lu\n", Metric, FirstMetric);
    Metric = GetRouteMetric(0, Second->dwIndex);
    ok(Metric == SecondMetric, "Default route: metric %lu, expected %lu\n", Metric, SecondMetric);

    /* A machine in the same network, and one behind the router */
    TestDestination(Network | htonl(77), Fast);
    TestDestination(inet_addr("203.0.113.1"), Fast);

    WSACleanup();
}
