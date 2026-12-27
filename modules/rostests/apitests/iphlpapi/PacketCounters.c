/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for the packet counters of network interfaces
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>
#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <icmpapi.h>

#define PACKETS 20

static
VOID
SendPackets(
    _In_ SOCKET Socket,
    _In_ ULONG Address)
{
    SOCKADDR_IN To = { AF_INET };
    ULONG i;
    int Sent;

    To.sin_addr.s_addr = Address;
    To.sin_port = htons(9); /* discard */
    for (i = 0; i < PACKETS; i++)
    {
        Sent = sendto(Socket, "test", 4, 0, (PSOCKADDR)&To, sizeof(To));
        ok(Sent == 4, "sendto returned %d, error %d\n", Sent, WSAGetLastError());
        Sleep(5);
    }
}

START_TEST(PacketCounters)
{
    MIB_IPFORWARDROW Route;
    MIB_IFROW Before, After;
    SOCKADDR_IN Local = { AF_INET };
    BYTE Reply[sizeof(ICMP_ECHO_REPLY) + 64];
    PMIB_IPADDRTABLE Addresses = NULL;
    BOOL Broadcast = TRUE;
    ULONG Size = 0, i, Replies = 0;
    WSADATA WsaData;
    SOCKET Socket;
    HANDLE Icmp;
    DWORD Error;

    if (GetBestRoute(inet_addr("8.8.8.8"), 0, &Route) != NO_ERROR || !Route.dwForwardNextHop ||
        Route.dwForwardNextHop == htonl(INADDR_LOOPBACK))
    {
        skip("No gateway\n");
        return;
    }

    /* Broadcasts leave through the interface of the address the socket has */
    GetIpAddrTable(NULL, &Size, FALSE);
    Addresses = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (Addresses && GetIpAddrTable(Addresses, &Size, FALSE) == NO_ERROR)
    {
        for (i = 0; i < Addresses->dwNumEntries; i++)
        {
            if (Addresses->table[i].dwIndex == Route.dwForwardIfIndex)
                Local.sin_addr.s_addr = Addresses->table[i].dwAddr;
        }
    }
    HeapFree(GetProcessHeap(), 0, Addresses);

    ok(!WSAStartup(MAKEWORD(2, 2), &WsaData), "WSAStartup failed\n");
    Socket = socket(AF_INET, SOCK_DGRAM, 0);
    ok(Socket != INVALID_SOCKET, "socket failed: %d\n", WSAGetLastError());
    ok(!bind(Socket, (PSOCKADDR)&Local, sizeof(Local)), "bind failed: %d\n", WSAGetLastError());
    ok(!setsockopt(Socket, SOL_SOCKET, SO_BROADCAST, (PCHAR)&Broadcast, sizeof(Broadcast)),
       "SO_BROADCAST failed: %d\n", WSAGetLastError());
    Icmp = IcmpCreateFile();
    ok(Icmp != INVALID_HANDLE_VALUE, "IcmpCreateFile failed: %lu\n", GetLastError());

    /* Answers of the gateway: single packets in both directions */
    ZeroMemory(&Before, sizeof(Before));
    ZeroMemory(&After, sizeof(After));
    Before.dwIndex = After.dwIndex = Route.dwForwardIfIndex;
    Error = GetIfEntry(&Before);
    ok(Error == NO_ERROR, "GetIfEntry returned %lu\n", Error);
    for (i = 0; i < PACKETS; i++)
    {
        if (IcmpSendEcho(Icmp, Route.dwForwardNextHop, "test", 4, NULL, Reply, sizeof(Reply), 1000))
            Replies++;
    }
    Error = GetIfEntry(&After);
    ok(Error == NO_ERROR, "GetIfEntry returned %lu\n", Error);
    ok(After.dwOutUcastPkts - Before.dwOutUcastPkts >= PACKETS, "%lu packets sent, %lu counted\n",
       (ULONG)PACKETS, After.dwOutUcastPkts - Before.dwOutUcastPkts);
    if (Replies)
    {
        ok(After.dwInUcastPkts - Before.dwInUcastPkts >= Replies, "%lu packets received, %lu counted\n",
           Replies, After.dwInUcastPkts - Before.dwInUcastPkts);
    }
    else
    {
        skip("The gateway does not answer\n");
    }

    /* Broadcasts */
    Before = After;
    SendPackets(Socket, INADDR_BROADCAST);
    Error = GetIfEntry(&After);
    ok(Error == NO_ERROR, "GetIfEntry returned %lu\n", Error);
    ok(After.dwOutNUcastPkts - Before.dwOutNUcastPkts >= PACKETS, "%lu broadcasts sent, %lu counted\n",
       (ULONG)PACKETS, After.dwOutNUcastPkts - Before.dwOutNUcastPkts);
    ok(After.dwOutUcastPkts - Before.dwOutUcastPkts < PACKETS, "Broadcasts counted as single packets: %lu\n",
       After.dwOutUcastPkts - Before.dwOutUcastPkts);
    ok(After.dwOutOctets - Before.dwOutOctets >= PACKETS * (14 + 20 + 8 + 4), "%lu bytes counted\n",
       After.dwOutOctets - Before.dwOutOctets);

    IcmpCloseHandle(Icmp);
    closesocket(Socket);
    WSACleanup();
}
