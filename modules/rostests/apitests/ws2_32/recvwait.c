/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the last data of a connection that arrives when a receive begins to wait
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "ws2_32.h"

#define MAX_ROUNDS  2000
#define MAX_TIME    20000

/* The peer has sent all it could and is closed: whatever does not wake the
 * receive that waits for it is followed by nothing that could */
static
BOOL
RunRound(
    _In_ SOCKET Listener,
    _In_ struct sockaddr_in *Address,
    _In_ ULONG Round)
{
    static CHAR Data[65536];
    ULONG Sent = 0, Received = 0, NonBlocking = 1;
    DWORD Timeout = 5000;
    SOCKET Sender, Receiver;
    int Result, Error;

    Sender = socket(AF_INET, SOCK_STREAM, 0);
    Result = connect(Sender, (struct sockaddr *)Address, sizeof(*Address));
    ok(Result == 0, "Round %lu: connect failed with %d\n", Round, WSAGetLastError());
    if (Result != 0)
    {
        closesocket(Sender);
        return FALSE;
    }
    Receiver = accept(Listener, NULL, NULL);
    setsockopt(Receiver, SOL_SOCKET, SO_RCVTIMEO, (PCHAR)&Timeout, sizeof(Timeout));
    ioctlsocket(Sender, FIONBIO, &NonBlocking);

    while (Sent < 16 * 1024 * 1024 && (Result = send(Sender, Data, 4096, 0)) > 0)
        Sent += Result;
    closesocket(Sender);

    while ((Result = recv(Receiver, Data, sizeof(Data), 0)) > 0)
        Received += Result;
    Error = WSAGetLastError();
    closesocket(Receiver);

    ok(Result == 0 && Received == Sent, "Round %lu: got %lu of %lu bytes, then %d, error %d\n",
       Round, Received, Sent, Result, Error);
    return Result == 0 && Received == Sent;
}

START_TEST(recvwait)
{
    struct sockaddr_in Address = { AF_INET };
    int Length = sizeof(Address);
    WSADATA WsaData;
    SOCKET Listener;
    ULONG Round;
    DWORD Start;

    ok_int(WSAStartup(MAKEWORD(2, 2), &WsaData), 0);

    Listener = socket(AF_INET, SOCK_STREAM, 0);
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok_int(bind(Listener, (struct sockaddr *)&Address, sizeof(Address)), 0);
    ok_int(getsockname(Listener, (struct sockaddr *)&Address, &Length), 0);
    ok_int(listen(Listener, 1), 0);

    Start = GetTickCount();
    for (Round = 0; Round < MAX_ROUNDS && GetTickCount() - Start < MAX_TIME; Round++)
    {
        if (!RunRound(Listener, &Address, Round))
            break;
    }
    trace("%lu rounds in %lu ms\n", Round, GetTickCount() - Start);

    closesocket(Listener);
    WSACleanup();
}
