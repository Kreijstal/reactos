/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Datagrams of one sender arrive in the order they were sent in
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * UDP does not promise it, but Windows does not reorder them, and neither may the
 * network stack: TCP takes a packet that three others overtake for a lost one.
 */
#include "ws2_32.h"

#define ROUNDS  400
#define BURST   16

START_TEST(udporder)
{
    WSADATA Data;
    SOCKET Sender, Receiver;
    struct sockaddr_in Address = {0};
    int Size = 256 * 1024, Timeout = 1000, Length = sizeof(Address), Result;
    int Round, i, Number, Expected = 0, Received = 0, Reordered = 0;

    Result = WSAStartup(MAKEWORD(2, 2), &Data);
    ok(!Result, "WSAStartup failed with %d\n", Result);
    if (Result)
        return;

    Sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    Receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Sender != INVALID_SOCKET && Receiver != INVALID_SOCKET,
       "socket failed with %d\n", WSAGetLastError());

    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (setsockopt(Receiver, SOL_SOCKET, SO_RCVBUF, (const char *)&Size, sizeof(Size)) ||
        setsockopt(Receiver, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout)) ||
        bind(Receiver, (struct sockaddr *)&Address, sizeof(Address)) ||
        getsockname(Receiver, (struct sockaddr *)&Address, &Length))
    {
        ok(0, "Receiver setup failed with %d\n", WSAGetLastError());
        goto done;
    }

    /* Few enough at a time for the receive buffer */
    for (Round = 0; Round < ROUNDS; Round++)
    {
        for (i = 0; i < BURST; i++)
        {
            Number = Round * BURST + i;
            Result = sendto(Sender, (const char *)&Number, sizeof(Number), 0,
                            (struct sockaddr *)&Address, Length);
            if (Result != sizeof(Number))
            {
                ok(0, "sendto returned %d, error %d\n", Result, WSAGetLastError());
                goto done;
            }
        }
        for (i = 0; i < BURST; i++)
        {
            Result = recv(Receiver, (char *)&Number, sizeof(Number), 0);
            if (Result != sizeof(Number))
            {
                ok(0, "recv returned %d, error %d\n", Result, WSAGetLastError());
                goto done;
            }
            if (Number != Expected)
                Reordered++;
            Expected = Number + 1;
            Received++;
        }
    }

done:
    ok(Received == ROUNDS * BURST, "Received %d datagrams\n", Received);
    ok(Reordered == 0, "%d of %d datagrams were out of order\n", Reordered, Received);
    closesocket(Sender);
    closesocket(Receiver);
    WSACleanup();
}
