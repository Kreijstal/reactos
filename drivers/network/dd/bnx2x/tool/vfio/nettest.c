/*
 * PROJECT:     ReactOS Broadcom NetXtreme II 10 Gigabit Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Guest test tool: byte-checked traffic through the stock
 *              TCP/IP stack to the services of the bnx2xemu model
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 *
 * Usage: nettest <host> <largest UDP payload> <TCP bytes>
 *   UDP datagrams of several sizes up to the largest go to the model's echo
 *   service (port 7) and must come back the same. Then a stream of TCP goes
 *   to its sink (port 5001), which checks it against the pattern.
 * Build: x86_64-w64-mingw32-gcc -O2 -o nettest.exe nettest.c -lws2_32
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* As the model's PATTERN */
#define PATTERN(k)  ((unsigned char)((k) * 7 + ((k) >> 8) + 0x41))

static int
UdpEcho(const char *Host, int Size, int Sequence)
{
    static unsigned char Out[65536], In[65536];
    struct sockaddr_in To;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    DWORD Timeout = 2000;
    int i, n, Try;

    memset(&To, 0, sizeof(To));
    To.sin_family = AF_INET;
    To.sin_port = htons(7);
    To.sin_addr.s_addr = inet_addr(Host);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
    for (i = 0; i < Size; i++)
        Out[i] = PATTERN((unsigned)(i + Sequence));
    if (Size >= 4)
        memcpy(Out, &Sequence, 4);
    for (Try = 0; Try < 3; Try++) {
        if (sendto(s, (const char *)Out, Size, 0, (struct sockaddr *)&To, sizeof(To)) != Size) {
            printf("nettest: udp %d bytes: send failed, %d\n", Size, WSAGetLastError());
            continue;
        }
        n = recv(s, (char *)In, sizeof(In), 0);
        if (n == Size && !memcmp(In, Out, Size)) {
            printf("nettest: udp %d bytes: OK\n", Size);
            closesocket(s);
            return 1;
        }
        if (n > 0)
            printf("nettest: udp %d bytes: %d came back, DIFFERENT\n", Size, n);
    }
    printf("nettest: udp %d bytes: LOST\n", Size);
    closesocket(s);
    return 0;
}

static int
TcpStream(const char *Host, long Bytes)
{
    static unsigned char Buffer[65536];
    struct sockaddr_in To;
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    DWORD Timeout = 10000, Start;
    long Sent = 0;
    char Tmp[16];
    int n, w, k;

    memset(&To, 0, sizeof(To));
    To.sin_family = AF_INET;
    To.sin_port = htons(5001);
    To.sin_addr.s_addr = inet_addr(Host);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&Timeout, sizeof(Timeout));
    Start = GetTickCount();
    if (connect(s, (struct sockaddr *)&To, sizeof(To))) {
        printf("nettest: tcp: connect failed, %d\n", WSAGetLastError());
        closesocket(s);
        return 0;
    }
    while (Sent < Bytes) {
        n = Bytes - Sent < (long)sizeof(Buffer) ? (int)(Bytes - Sent) : (int)sizeof(Buffer);
        for (k = 0; k < n; k++)
            Buffer[k] = PATTERN((unsigned long)(Sent + k));
        w = send(s, (const char *)Buffer, n, 0);
        if (w <= 0) {
            printf("nettest: tcp: send failed after %ld bytes, %d\n", Sent, WSAGetLastError());
            break;
        }
        Sent += w;
    }
    shutdown(s, SD_SEND);
    while (recv(s, Tmp, sizeof(Tmp), 0) > 0)
        ;
    closesocket(s);
    printf("nettest: tcp: %ld bytes sent in %lu ms\n", Sent, GetTickCount() - Start);
    return Sent == Bytes;
}

int
main(int argc, char **argv)
{
    static const int Sizes[] = { 1, 18, 100, 1000, 1472, 3000, 4046, 8000, 8192, 8193, 8500, 8972 };
    WSADATA Wsa;
    int Largest, i, Good = 0, Tried = 0;
    long Bytes;

    if (argc < 4) {
        printf("usage: nettest <host> <largest UDP payload> <TCP bytes>\n");
        return 2;
    }
    Largest = atoi(argv[2]);
    Bytes = atol(argv[3]);
    WSAStartup(MAKEWORD(2, 2), &Wsa);
    for (i = 0; i < (int)(sizeof(Sizes) / sizeof(Sizes[0])); i++) {
        if (Sizes[i] > Largest)
            continue;
        Tried++;
        Good += UdpEcho(argv[1], Sizes[i], i * 1000);
    }
    if (Largest != Sizes[i - 1] && Largest > 0) {
        Tried++;
        Good += UdpEcho(argv[1], Largest, 777);
    }
    printf("nettest: udp: %d of %d sizes echoed unchanged\n", Good, Tried);
    if (Bytes > 0)
        TcpStream(argv[1], Bytes);
    WSACleanup();
    return 0;
}
