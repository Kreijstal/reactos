/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     select() wakes up when data arrives on a loopback socket
 */
#include <apitest.h>
#include <winsock2.h>

/*
 * Firefox wakes its socket thread by writing a byte to one end of a loopback
 * TCP socket pair while the thread waits in select() on the other end.
 */
typedef struct _WAKE_CONTEXT
{
    SOCKET Socket;
    SOCKET Pending;     /* a socket still connecting, also waited on for write */
    DWORD Elapsed;
    int Result;
    BOOL Readable;
} WAKE_CONTEXT;

static DWORD WINAPI SelectThread(PVOID Parameter)
{
    WAKE_CONTEXT *Context = Parameter;
    struct timeval Timeout = { 5, 0 };
    fd_set ReadSet, WriteSet, ExceptSet;
    DWORD Start = GetTickCount();

    FD_ZERO(&ReadSet);
    FD_ZERO(&WriteSet);
    FD_ZERO(&ExceptSet);
    FD_SET(Context->Socket, &ReadSet);
    if (Context->Pending != INVALID_SOCKET)
    {
        FD_SET(Context->Pending, &WriteSet);
        FD_SET(Context->Pending, &ExceptSet);
    }
    Context->Result = select(0, &ReadSet, &WriteSet, &ExceptSet, &Timeout);
    Context->Elapsed = GetTickCount() - Start;
    Context->Readable = FD_ISSET(Context->Socket, &ReadSet);
    return 0;
}

static void test_wake(BOOL NonBlocking, BOOL WithPending, int Rounds)
{
    struct sockaddr_in Address = { AF_INET };
    int Length = sizeof(Address), i;
    SOCKET Listener, Client, Server;
    u_long Mode = 1;
    char Byte;

    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) == 0, "bind: %d\n", WSAGetLastError());
    ok(listen(Listener, 1) == 0, "listen: %d\n", WSAGetLastError());
    getsockname(Listener, (struct sockaddr *)&Address, &Length);
    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(connect(Client, (struct sockaddr *)&Address, sizeof(Address)) == 0, "connect: %d\n", WSAGetLastError());
    Server = accept(Listener, NULL, NULL);
    ok(Server != INVALID_SOCKET, "accept: %d\n", WSAGetLastError());
    closesocket(Listener);

    if (NonBlocking)
    {
        ioctlsocket(Client, FIONBIO, &Mode);
        ioctlsocket(Server, FIONBIO, &Mode);
    }

    for (i = 0; i < Rounds; i++)
    {
        WAKE_CONTEXT Context = { Server, INVALID_SOCKET, 0, -2, FALSE };
        SOCKET Pending = INVALID_SOCKET;

        if (WithPending)
        {
            /* A connection that does not complete for a while: a
               non-routable address of a test network */
            struct sockaddr_in Remote = { AF_INET };
            u_long On = 1;

            Remote.sin_port = htons(80);
            Remote.sin_addr.s_addr = htonl(0xC0000201); /* 192.0.2.1, TEST-NET-1 */
            Pending = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            ioctlsocket(Pending, FIONBIO, &On);
            ok(connect(Pending, (struct sockaddr *)&Remote, sizeof(Remote)) == SOCKET_ERROR &&
               WSAGetLastError() == WSAEWOULDBLOCK, "connect: %d\n", WSAGetLastError());
            Context.Pending = Pending;
        }

        {
        HANDLE Thread = CreateThread(NULL, 0, SelectThread, &Context, 0, NULL);

        Sleep(200);
        ok(send(Client, "x", 1, 0) == 1, "send: %d\n", WSAGetLastError());
        WaitForSingleObject(Thread, 10000);
        CloseHandle(Thread);

        ok(Context.Result >= 1, "%s%s round %d: select returned %d\n",
           NonBlocking ? "non-blocking" : "blocking", WithPending ? " with a pending connect" : "", i, Context.Result);
        ok(Context.Elapsed < 1500, "%s%s round %d: select woke after %lu ms\n",
           NonBlocking ? "non-blocking" : "blocking", WithPending ? " with a pending connect" : "", i, Context.Elapsed);
        ok(Context.Readable, "round %d: the socket is not reported readable\n", i);
        ok(recv(Server, &Byte, 1, 0) == 1, "recv: %d\n", WSAGetLastError());
        if (NonBlocking)
        {
            /* Drain it, as a pollable event does: until it would block */
            ok(recv(Server, &Byte, 1, 0) == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK,
               "draining recv: %d\n", WSAGetLastError());
        }
        if (Pending != INVALID_SOCKET)
            closesocket(Pending);
        }
    }

    closesocket(Client);
    closesocket(Server);
}

/*
 * The way NSPR's PR_Poll waits for a readable socket: the socket in the read
 * and the exception sets, no timeout. select() must sleep until data comes,
 * then report the socket readable and not exceptional.
 */
typedef struct _NSPR_CONTEXT
{
    SOCKET Socket;
    DWORD Elapsed;
    int Result;
    BOOL Readable, Exceptional;
} NSPR_CONTEXT;

static DWORD WINAPI NsprSelectThread(PVOID Parameter)
{
    NSPR_CONTEXT *Context = Parameter;
    fd_set ReadSet, ExceptSet;
    DWORD Start = GetTickCount();

    FD_ZERO(&ReadSet);
    FD_ZERO(&ExceptSet);
    FD_SET(Context->Socket, &ReadSet);
    FD_SET(Context->Socket, &ExceptSet);
    Context->Result = select(0, &ReadSet, NULL, &ExceptSet, NULL);
    Context->Elapsed = GetTickCount() - Start;
    Context->Readable = FD_ISSET(Context->Socket, &ReadSet);
    Context->Exceptional = FD_ISSET(Context->Socket, &ExceptSet);
    return 0;
}

static void test_nspr_poll(BOOL SmallRecvBuffer)
{
    struct sockaddr_in Address = { AF_INET };
    int Length = sizeof(Address), i;
    SOCKET Listener, Client, Server;
    u_long Mode = 1;
    char Byte;

    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (SmallRecvBuffer)
    {
        /* Firefox's pollable event: SO_RCVBUF 1024 on the listener */
        int Size = 1024;
        ok(setsockopt(Listener, SOL_SOCKET, SO_RCVBUF, (char *)&Size, sizeof(Size)) == 0,
           "SO_RCVBUF: %d\n", WSAGetLastError());
    }
    bind(Listener, (struct sockaddr *)&Address, sizeof(Address));
    listen(Listener, 1);
    getsockname(Listener, (struct sockaddr *)&Address, &Length);
    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(connect(Client, (struct sockaddr *)&Address, sizeof(Address)) == 0, "connect: %d\n", WSAGetLastError());
    Server = accept(Listener, NULL, NULL);
    closesocket(Listener);
    ioctlsocket(Client, FIONBIO, &Mode);
    ioctlsocket(Server, FIONBIO, &Mode);

    /* Data that is already there when select() starts */
    {
        NSPR_CONTEXT Context = { Server, 0, -2, FALSE, FALSE };
        HANDLE Thread;

        ok(send(Client, "M", 1, 0) == 1, "send: %d\n", WSAGetLastError());
        Sleep(100);
        Thread = CreateThread(NULL, 0, NsprSelectThread, &Context, 0, NULL);
        ok(WaitForSingleObject(Thread, 3000) == WAIT_OBJECT_0, "%s: select did not see the waiting data\n",
           SmallRecvBuffer ? "small buffer" : "default buffer");
        ok(Context.Result == 1 && Context.Readable && !Context.Exceptional,
           "%s: waiting data: select returned %d, readable %d, exceptional %d\n",
           SmallRecvBuffer ? "small buffer" : "default buffer", Context.Result, Context.Readable, Context.Exceptional);
        if (WaitForSingleObject(Thread, 0) == WAIT_TIMEOUT)
            send(Client, "x", 1, 0);
        WaitForSingleObject(Thread, 3000);
        CloseHandle(Thread);
        while (recv(Server, &Byte, 1, 0) == 1);
    }

    for (i = 0; i < 3; i++)
    {
        NSPR_CONTEXT Context = { Server, 0, -2, FALSE, FALSE };
        HANDLE Thread = CreateThread(NULL, 0, NsprSelectThread, &Context, 0, NULL);

        Sleep(1000);
        ok(WaitForSingleObject(Thread, 0) == WAIT_TIMEOUT,
           "round %d: select returned %d after %lu ms with nothing to read (readable %d, exceptional %d)\n",
           i, Context.Result, Context.Elapsed, Context.Readable, Context.Exceptional);
        ok(send(Client, "x", 1, 0) == 1, "send: %d\n", WSAGetLastError());
        WaitForSingleObject(Thread, 10000);
        CloseHandle(Thread);
        ok(Context.Result == 1 && Context.Readable && !Context.Exceptional,
           "round %d: select returned %d, readable %d, exceptional %d\n",
           i, Context.Result, Context.Readable, Context.Exceptional);
        recv(Server, &Byte, 1, 0);
        recv(Server, &Byte, 1, 0);
    }

    closesocket(Client);
    closesocket(Server);
}

START_TEST(loopwake)
{
    WSADATA Data;

    ok(WSAStartup(MAKEWORD(2, 2), &Data) == 0, "WSAStartup failed\n");
    test_wake(FALSE, FALSE, 3);
    test_wake(TRUE, FALSE, 3);
    test_wake(TRUE, TRUE, 3);
    test_nspr_poll(FALSE);
    test_nspr_poll(TRUE);
    WSACleanup();
}
