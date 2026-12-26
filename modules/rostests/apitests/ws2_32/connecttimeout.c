/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for sends to a machine that does not exist: the error of a
 *              TCP connect, and that nothing else waits for them
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "ws2_32.h"
#include <iphlpapi.h>

/* Finds an address in the network of an adapter that no machine uses */
static
BOOL
FindUnusedAddress(
    _Out_ PULONG Address)
{
    static ULONG Buffer[1024];
    PMIB_IPADDRTABLE Table = (PMIB_IPADDRTABLE)Buffer;
    ULONG Size = sizeof(Buffer), Mac[2], MacLength, Candidate, Mask, i, Host;

    if (GetIpAddrTable(Table, &Size, FALSE) != NO_ERROR)
        return FALSE;

    for (i = 0; i < Table->dwNumEntries; i++)
    {
        Mask = ntohl(Table->table[i].dwMask);
        Candidate = ntohl(Table->table[i].dwAddr);
        if (Candidate == 0 || (Candidate >> 24) == 127 || (~Mask) < 255)
            continue;

        for (Host = 77; Host < 81; Host++)
        {
            *Address = htonl((Candidate & Mask) | Host);
            MacLength = sizeof(Mac);
            if (*Address != Table->table[i].dwAddr &&
                SendARP(*Address, 0, Mac, &MacLength) != NO_ERROR)
            {
                return TRUE;
            }
        }
    }

    return FALSE;
}

/* Connects to this machine itself for some seconds. All connections share the
 * thread of the TCP library, no send may block that one */
static
void
TestOtherConnections(void)
{
    struct sockaddr_in Address;
    SOCKET Listener, Client, Server;
    ULONG Start, Begin, Time, Longest = 0, Count = 0;
    int Length = sizeof(Address), Result;
    char Data = 'x';

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Listener != INVALID_SOCKET, "socket failed\n");
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Result = bind(Listener, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 0, "bind returned %d\n", Result);
    Result = getsockname(Listener, (struct sockaddr *)&Address, &Length);
    ok(Result == 0, "getsockname returned %d\n", Result);
    Result = listen(Listener, 5);
    ok(Result == 0, "listen returned %d\n", Result);

    Start = GetTickCount();
    while (GetTickCount() - Start < 8000)
    {
        Begin = GetTickCount();
        Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (connect(Client, (struct sockaddr *)&Address, sizeof(Address)) != 0)
        {
            ok(FALSE, "connect failed with %d\n", WSAGetLastError());
            closesocket(Client);
            break;
        }
        Server = accept(Listener, NULL, NULL);
        Result = send(Client, &Data, 1, 0);
        ok(Result == 1, "send returned %d\n", Result);
        Result = recv(Server, &Data, 1, 0);
        ok(Result == 1, "recv returned %d\n", Result);
        closesocket(Server);
        closesocket(Client);

        Time = GetTickCount() - Begin;
        Longest = max(Longest, Time);
        Count++;
        Sleep(50);
    }

    trace("%lu connections, the slowest one took %lu ms\n", Count, Longest);
    ok(Longest < 1000, "A connection took %lu ms\n", Longest);
    closesocket(Listener);
}

START_TEST(connecttimeout)
{
    struct sockaddr_in Address;
    struct timeval Timeout = { 60, 0 };
    SOCKET Blocking, NonBlocking, Datagram;
    WSADATA WsaData;
    ULONG One = 1, Start, Time;
    fd_set Writable, Failed;
    int Result, Error, Length;

    Result = WSAStartup(MAKEWORD(2, 2), &WsaData);
    ok(Result == 0, "WSAStartup failed with %d\n", Result);

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_port = htons(4242);
    if (!FindUnusedAddress(&Address.sin_addr.s_addr))
    {
        skip("No network with an unused address\n");
        WSACleanup();
        return;
    }

    Blocking = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Blocking != INVALID_SOCKET, "socket failed\n");
    NonBlocking = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(NonBlocking != INVALID_SOCKET, "socket failed\n");
    Result = ioctlsocket(NonBlocking, FIONBIO, &One);
    ok(Result == 0, "ioctlsocket returned %d\n", Result);

    Start = GetTickCount();
    Result = connect(NonBlocking, (struct sockaddr *)&Address, sizeof(Address));
    Error = WSAGetLastError();
    ok(Result == SOCKET_ERROR, "connect returned %d\n", Result);
    ok(Error == WSAEWOULDBLOCK, "connect failed with %d\n", Error);

    Datagram = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Datagram != INVALID_SOCKET, "socket failed\n");
    Time = GetTickCount();
    Result = sendto(Datagram, (char *)&One, sizeof(One), 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == sizeof(One), "sendto returned %d, error %d\n", Result, WSAGetLastError());
    Time = GetTickCount() - Time;
    ok(Time < 1000, "sendto took %lu ms\n", Time);
    closesocket(Datagram);

    TestOtherConnections();

    Result = connect(Blocking, (struct sockaddr *)&Address, sizeof(Address));
    Error = WSAGetLastError();
    ok(Result == SOCKET_ERROR, "connect returned %d\n", Result);
    ok(Error == WSAETIMEDOUT, "connect failed with %d\n", Error);
    trace("The connect ended after %lu ms\n", GetTickCount() - Start);

    FD_ZERO(&Writable);
    FD_ZERO(&Failed);
    FD_SET(NonBlocking, &Writable);
    FD_SET(NonBlocking, &Failed);
    Result = select(0, NULL, &Writable, &Failed, &Timeout);
    ok(Result == 1, "select returned %d\n", Result);
    ok(FD_ISSET(NonBlocking, &Failed), "The connect did not fail\n");
    ok(!FD_ISSET(NonBlocking, &Writable), "The socket is writable\n");

    Error = 0;
    Length = sizeof(Error);
    Result = getsockopt(NonBlocking, SOL_SOCKET, SO_ERROR, (char *)&Error, &Length);
    ok(Result == 0, "getsockopt returned %d\n", Result);
    ok(Error == WSAETIMEDOUT, "SO_ERROR is %d\n", Error);

    closesocket(NonBlocking);
    closesocket(Blocking);
    WSACleanup();
}
