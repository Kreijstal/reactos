/*
 * PROJECT: ReactOS API Tests
 * SPDX-License-Identifier: GPL-2.0-or-later
 * PURPOSE: UDP should resume after the application drains a full queue.
 */
#include "ws2_32.h"

static int
UdpReadable(SOCKET Socket, LONG Milliseconds)
{
    fd_set Reads;
    struct timeval Wait = {0, Milliseconds * 1000};
    FD_ZERO(&Reads);
    FD_SET(Socket, &Reads);
    return select(0, &Reads, NULL, NULL, &Wait);
}

START_TEST(udpburst)
{
    WSADATA Data;
    SOCKET Sender, Receiver;
    struct sockaddr_in Address = {0};
    int Size = 8192, Length = sizeof(Address), i, Received = 0, Result;
    char Packet[1328] = {0};

    Result = WSAStartup(MAKEWORD(2, 2), &Data);
    ok(!Result, "WSAStartup failed with %d\n", Result);
    if (Result)
        return;

    Sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    Receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (Sender == INVALID_SOCKET || Receiver == INVALID_SOCKET)
    {
        ok(0, "socket failed with %d\n", WSAGetLastError());
        goto done;
    }
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (setsockopt(Receiver, SOL_SOCKET, SO_RCVBUF, (const char *)&Size, sizeof(Size)) ||
        bind(Receiver, (struct sockaddr *)&Address, sizeof(Address)) ||
        getsockname(Receiver, (struct sockaddr *)&Address, &Length))
    {
        ok(0, "UDP receiver setup failed with %d\n", WSAGetLastError());
        goto done;
    }

    /* Send more than the receive window before the first read. UDP can
     * lose packets here. The next isolated datagram must still arrive. */
    for (i = 0; i < 32; ++i)
    {
        Result = sendto(Sender, Packet, sizeof(Packet), 0, (struct sockaddr *)&Address, Length);
        ok(Result == sizeof(Packet), "sendto returned %d, error %d\n", Result, WSAGetLastError());
    }
    Sleep(100);
    while (Received < 32 && UdpReadable(Receiver, 150) == 1)
    {
        Result = recv(Receiver, Packet, sizeof(Packet), 0);
        ok(Result == sizeof(Packet), "recv returned %d, error %d\n", Result, WSAGetLastError());
        if (Result <= 0)
            goto done;
        ++Received;
    }
    ok(Received > 0, "No packets from the initial burst\n");
    Result = sendto(Sender, "wake", 4, 0, (struct sockaddr *)&Address, Length);
    ok(Result == 4, "sendto returned %d, error %d\n", Result, WSAGetLastError());
    Result = UdpReadable(Receiver, 900);
    ok(Result == 1, "Socket stopped receiving after %d datagrams, select returned %d\n", Received, Result);
    if (Result == 1)
    {
        Result = recv(Receiver, Packet, sizeof(Packet), 0);
        ok(Result == 4 && !memcmp(Packet, "wake", 4), "Expected sentinel, received %d bytes\n", Result);
    }
done:
    if (Sender != INVALID_SOCKET)
        closesocket(Sender);
    if (Receiver != INVALID_SOCKET)
        closesocket(Receiver);
    WSACleanup();
}
