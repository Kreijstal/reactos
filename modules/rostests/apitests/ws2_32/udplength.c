/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a UDP datagram whose length field does not match
 *              the IP payload is not delivered
 */

#include "ws2_32.h"

#define UDP_HEADER_SIZE 8
#define BAD_DATA "bad"
#define GOOD_DATA "good datagram"

static SOCKET Sender, Receiver;
static struct sockaddr_in Address;

/* Sends through a raw socket of IPPROTO_UDP, which takes the UDP header from
 * the caller (TCP/IP raw sockets in the Windows docs): source port 1042, no
 * checksum, and the given value in the UDP length field */
static
VOID
SendUdp(
    _In_ USHORT UdpLength,
    _In_reads_bytes_(DataLength) const char *Data,
    _In_ int DataLength)
{
    UCHAR Datagram[UDP_HEADER_SIZE + 64];
    int Result;

    *(USHORT *)&Datagram[0] = htons(1042);
    *(USHORT *)&Datagram[2] = Address.sin_port;
    *(USHORT *)&Datagram[4] = htons(UdpLength);
    *(USHORT *)&Datagram[6] = 0;
    memcpy(&Datagram[UDP_HEADER_SIZE], Data, DataLength);
    Result = sendto(Sender, (const char *)Datagram, UDP_HEADER_SIZE + DataLength, 0,
                    (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == UDP_HEADER_SIZE + DataLength, "UDP length %u: sendto returned %d, error %d\n",
       UdpLength, Result, WSAGetLastError());
}

/* A datagram whose UDP length field is wrong must be dropped (RFC 768): the
 * next datagram the receiver gets is the well-formed one sent after it */
static
VOID
TestBadLength(
    _In_ USHORT UdpLength)
{
    char Buffer[256];
    int Result;

    SendUdp(UdpLength, BAD_DATA, sizeof(BAD_DATA));
    SendUdp(UDP_HEADER_SIZE + sizeof(GOOD_DATA), GOOD_DATA, sizeof(GOOD_DATA));

    Result = recv(Receiver, Buffer, sizeof(Buffer), 0);
    ok(Result == sizeof(GOOD_DATA), "UDP length %u: recv returned %d, error %d\n",
       UdpLength, Result, WSAGetLastError());
    if (Result == sizeof(GOOD_DATA))
        ok(!memcmp(Buffer, GOOD_DATA, sizeof(GOOD_DATA)), "UDP length %u: wrong datagram\n", UdpLength);
    else if (Result > 0)
        /* The bad datagram came through: take the good one too */
        recv(Receiver, Buffer, sizeof(Buffer), 0);
}

START_TEST(udplength)
{
    WSADATA WsaData;
    DWORD Timeout = 3000;
    int Length, Result;

    Result = WSAStartup(MAKEWORD(2, 2), &WsaData);
    ok(Result == 0, "WSAStartup failed with %d\n", Result);
    if (Result)
        return;

    Sender = socket(AF_INET, SOCK_RAW, IPPROTO_UDP);
    if (Sender == INVALID_SOCKET)
    {
        skip("No raw socket: %d\n", WSAGetLastError());
        WSACleanup();
        return;
    }
    Receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Receiver != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Result = bind(Receiver, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 0, "bind failed with %d\n", WSAGetLastError());
    Length = sizeof(Address);
    Result = getsockname(Receiver, (struct sockaddr *)&Address, &Length);
    ok(Result == 0, "getsockname failed with %d\n", WSAGetLastError());
    Result = setsockopt(Receiver, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
    ok(Result == 0, "setsockopt(SO_RCVTIMEO) failed with %d\n", WSAGetLastError());

    /* Shorter than the UDP header */
    TestBadLength(UDP_HEADER_SIZE - 1);
    /* One byte more than the IP payload */
    TestBadLength(UDP_HEADER_SIZE + sizeof(BAD_DATA) + 1);
    /* As long as the whole IP datagram, header included */
    TestBadLength(20 + UDP_HEADER_SIZE + sizeof(BAD_DATA));
    /* Far past the IP payload */
    TestBadLength(0xFFFF);

    closesocket(Receiver);
    closesocket(Sender);
    WSACleanup();
}
