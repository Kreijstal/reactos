/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test sockets whose thread exits while they are in use
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "ws2_32.h"

/* More than the buffers of both sockets take */
#define SEND_LIMIT (16 * 1024 * 1024)

static SOCKET ThreadSocket;
static ULONG BytesSent;

static
VOID
RunThread(
    _In_ LPTHREAD_START_ROUTINE Routine)
{
    HANDLE Thread;

    Thread = CreateThread(NULL, 0, Routine, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed with %lu\n", GetLastError());
    if (Thread == NULL)
        return;
    ok(WaitForSingleObject(Thread, 20000) == WAIT_OBJECT_0, "The thread hangs\n");
    CloseHandle(Thread);
}

static
VOID
SetTimeout(
    _In_ SOCKET Socket)
{
    DWORD Timeout = 5000;

    ok_int(setsockopt(Socket, SOL_SOCKET, SO_RCVTIMEO, (PCHAR)&Timeout, sizeof(Timeout)), 0);
}

static
DWORD
WINAPI
BindThread(
    _In_ PVOID Parameter)
{
    struct sockaddr_in Address = { AF_INET };

    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok_int(bind(ThreadSocket, (struct sockaddr *)&Address, sizeof(Address)), 0);
    return 0;
}

/* The thread that has bound a datagram socket is gone when the datagrams come */
static
VOID
Test_BindThread(VOID)
{
    struct sockaddr_in Address;
    int Length = sizeof(Address), i, Result;
    SOCKET Sender;
    CHAR Data[8];

    ThreadSocket = socket(AF_INET, SOCK_DGRAM, 0);
    Sender = socket(AF_INET, SOCK_DGRAM, 0);
    ok(ThreadSocket != INVALID_SOCKET && Sender != INVALID_SOCKET, "No sockets\n");

    RunThread(BindThread);
    ok_int(getsockname(ThreadSocket, (struct sockaddr *)&Address, &Length), 0);
    SetTimeout(ThreadSocket);

    for (i = 0; i < 3; i++)
    {
        ok_int(sendto(Sender, "abc", 3, 0, (struct sockaddr *)&Address, sizeof(Address)), 3);
        Result = recv(ThreadSocket, Data, sizeof(Data), 0);
        ok(Result == 3, "%d: recv returned %d, error %d\n", i, Result, WSAGetLastError());
    }

    closesocket(Sender);
    closesocket(ThreadSocket);
}

static
DWORD
WINAPI
SendThread(
    _In_ PVOID Parameter)
{
    static CHAR Data[4096];
    ULONG i;
    int Result;

    while (BytesSent < SEND_LIMIT)
    {
        for (i = 0; i < sizeof(Data); i++)
            Data[i] = (CHAR)((BytesSent + i) % 251);
        Result = send(ThreadSocket, Data, sizeof(Data), 0);
        if (Result <= 0)
        {
            ok_int(WSAGetLastError(), WSAEWOULDBLOCK);
            break;
        }
        BytesSent += Result;
    }
    return 0;
}

/* The thread that has sent data is gone before the peer reads it */
static
VOID
Test_SendThread(
    _In_ BOOL Close)
{
    struct sockaddr_in Address = { AF_INET };
    static CHAR Data[65536];
    int Length = sizeof(Address), Result = 0, i;
    ULONG Received = 0, Wrong = 0, NonBlocking = 1;
    SOCKET Listener, Peer;

    Listener = socket(AF_INET, SOCK_STREAM, 0);
    ThreadSocket = socket(AF_INET, SOCK_STREAM, 0);
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok_int(bind(Listener, (struct sockaddr *)&Address, sizeof(Address)), 0);
    ok_int(getsockname(Listener, (struct sockaddr *)&Address, &Length), 0);
    ok_int(listen(Listener, 1), 0);
    ok_int(connect(ThreadSocket, (struct sockaddr *)&Address, sizeof(Address)), 0);
    Peer = accept(Listener, NULL, NULL);
    ok(Peer != INVALID_SOCKET, "accept failed with %d\n", WSAGetLastError());
    SetTimeout(Peer);

    /* The last send must not wait, as nobody reads */
    ok_int(ioctlsocket(ThreadSocket, FIONBIO, &NonBlocking), 0);
    BytesSent = 0;
    RunThread(SendThread);
    ok(BytesSent != 0, "Nothing sent\n");
    if (Close)
        closesocket(ThreadSocket);
    else
        ok_int(shutdown(ThreadSocket, SD_SEND), 0);

    while ((Result = recv(Peer, Data, sizeof(Data), 0)) > 0)
    {
        for (i = 0; i < Result; i++)
            Wrong += Data[i] != (CHAR)((Received + i) % 251);
        Received += Result;
    }
    ok(Result == 0, "recv failed with %d\n", WSAGetLastError());
    ok(Received == BytesSent, "Sent %lu bytes, received %lu\n", BytesSent, Received);
    ok(Wrong == 0, "%lu bytes are wrong\n", Wrong);

    if (!Close)
        closesocket(ThreadSocket);
    closesocket(Peer);
    closesocket(Listener);
}

static
DWORD
WINAPI
CallThread(
    _In_ PVOID Parameter)
{
    int Value, Length = sizeof(Value);

    ok_int(getsockopt(ThreadSocket, SOL_SOCKET, SO_RCVBUF, (PCHAR)&Value, &Length), 0);
    return 0;
}

/* What Winsock keeps for a thread goes away with it, such as a handle to it */
static
VOID
Test_ThreadData(VOID)
{
    DWORD Before = 0, After = 0;
    int i;

    ThreadSocket = socket(AF_INET, SOCK_DGRAM, 0);
    ok(ThreadSocket != INVALID_SOCKET, "No socket\n");

    /* The first thread may load something */
    RunThread(CallThread);

    ok(GetProcessHandleCount(GetCurrentProcess(), &Before), "Error %lu\n", GetLastError());
    for (i = 0; i < 50; i++)
        RunThread(CallThread);
    ok(GetProcessHandleCount(GetCurrentProcess(), &After), "Error %lu\n", GetLastError());
    ok(After < Before + 25, "%lu handles before 50 threads, %lu after them\n", Before, After);

    closesocket(ThreadSocket);
}

START_TEST(threadexit)
{
    WSADATA WsaData;

    ok_int(WSAStartup(MAKEWORD(2, 2), &WsaData), 0);
    Test_BindThread();
    Test_SendThread(FALSE);
    Test_SendThread(TRUE);
    Test_ThreadData();
    WSACleanup();
}
