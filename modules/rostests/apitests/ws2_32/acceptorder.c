/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a local connect is complete once the other end is accepted
 * COPYRIGHT:   Copyright 2026 Kreijstal <elektrischrainbow@gmail.com>
 */

#include "ws2_32.h"

#define ROUNDS 300

START_TEST(acceptorder)
{
    WSADATA WsaData;
    SOCKET Listener, Client, Server;
    struct sockaddr_in Address;
    int Length, Ret, Error, Round, NotWritable = 0, NotSent = 0, FirstError = 0;
    u_long NonBlocking = 1;
    fd_set WriteSet;
    struct timeval NoTime = { 0, 0 };

    Ret = WSAStartup(MAKEWORD(2, 2), &WsaData);
    ok(Ret == 0, "WSAStartup failed: %d\n", Ret);
    if (Ret != 0)
        return;

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Listener != INVALID_SOCKET, "socket failed: %d\n", WSAGetLastError());

    memset(&Address, 0, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Ret = bind(Listener, (struct sockaddr *)&Address, sizeof(Address));
    ok(Ret == 0, "bind failed: %d\n", WSAGetLastError());
    Length = sizeof(Address);
    Ret = getsockname(Listener, (struct sockaddr *)&Address, &Length);
    ok(Ret == 0, "getsockname failed: %d\n", WSAGetLastError());
    Ret = listen(Listener, 5);
    ok(Ret == 0, "listen failed: %d\n", WSAGetLastError());

    for (Round = 0; Round < ROUNDS; Round++)
    {
        Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (Client == INVALID_SOCKET)
        {
            ok(0, "Round %d: socket failed: %d\n", Round, WSAGetLastError());
            break;
        }
        ioctlsocket(Client, FIONBIO, &NonBlocking);

        Ret = connect(Client, (struct sockaddr *)&Address, sizeof(Address));
        Error = WSAGetLastError();
        if (Ret != 0 && Error != WSAEWOULDBLOCK)
        {
            ok(0, "Round %d: connect failed: %d\n", Round, Error);
            closesocket(Client);
            break;
        }

        Server = accept(Listener, NULL, NULL);
        if (Server == INVALID_SOCKET)
        {
            ok(0, "Round %d: accept failed: %d\n", Round, WSAGetLastError());
            closesocket(Client);
            break;
        }

        /* The other end is accepted: this one is connected, without a wait */
        FD_ZERO(&WriteSet);
        FD_SET(Client, &WriteSet);
        Ret = select(0, NULL, &WriteSet, NULL, &NoTime);
        if (Ret != 1)
            NotWritable++;

        Ret = send(Client, "1234", 4, 0);
        if (Ret != 4)
        {
            if (!NotSent++)
                FirstError = WSAGetLastError();
        }

        closesocket(Client);
        closesocket(Server);
    }

    ok(Round == ROUNDS, "Only %d rounds\n", Round);
    ok(NotWritable == 0, "Client not writable in %d of %d rounds\n", NotWritable, Round);
    ok(NotSent == 0, "send failed in %d of %d rounds, first error %d\n", NotSent, Round, FirstError);

    closesocket(Listener);
    WSACleanup();
}
