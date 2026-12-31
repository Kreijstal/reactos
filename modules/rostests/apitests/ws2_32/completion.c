/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test what the completion routine of an overlapped request gets
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "ws2_32.h"

#include <ndk/psfuncs.h>

#define FAILING_CALLS 20000

static ULONG Calls;
static DWORD LastError, LastBytes;
static LPWSAOVERLAPPED LastOverlapped;

static void CALLBACK Routine(DWORD Error, DWORD Bytes, LPWSAOVERLAPPED Overlapped, DWORD Flags)
{
    Calls++;
    LastError = Error;
    LastBytes = Bytes;
    LastOverlapped = Overlapped;
}

static SOCKET CreateBound(int Type, struct sockaddr_in *Address)
{
    int Length = sizeof(*Address);
    SOCKET Socket;

    Socket = socket(AF_INET, Type, 0);
    ok(Socket != INVALID_SOCKET, "socket: %d\n", WSAGetLastError());
    ZeroMemory(Address, sizeof(*Address));
    Address->sin_family = AF_INET;
    Address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok(bind(Socket, (struct sockaddr *)Address, sizeof(*Address)) == 0, "bind: %d\n", WSAGetLastError());
    ok(getsockname(Socket, (struct sockaddr *)Address, &Length) == 0, "getsockname: %d\n", WSAGetLastError());
    return Socket;
}

static void CreatePair(SOCKET *Client, SOCKET *Server)
{
    struct sockaddr_in Address;
    SOCKET Listener;

    Listener = CreateBound(SOCK_STREAM, &Address);
    ok(listen(Listener, 1) == 0, "listen: %d\n", WSAGetLastError());
    *Client = socket(AF_INET, SOCK_STREAM, 0);
    ok(connect(*Client, (struct sockaddr *)&Address, sizeof(Address)) == 0, "connect: %d\n", WSAGetLastError());
    *Server = accept(Listener, NULL, NULL);
    ok(*Server != INVALID_SOCKET, "accept: %d\n", WSAGetLastError());
    closesocket(Listener);
}

/* Starts a read that has to wait */
static void StartRead(SOCKET Socket, char *Data, ULONG Size, LPWSAOVERLAPPED Overlapped)
{
    DWORD Flags = 0;
    WSABUF Buffer;
    int Ret;

    Calls = 0;
    LastError = LastBytes = 0xdeadbeef;
    LastOverlapped = NULL;
    ZeroMemory(Overlapped, sizeof(*Overlapped));
    Buffer.buf = Data;
    Buffer.len = Size;
    Ret = WSARecv(Socket, &Buffer, 1, NULL, &Flags, Overlapped, Routine);
    ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSA_IO_PENDING, "WSARecv: %d, error %d\n", Ret, WSAGetLastError());
}

#define ExpectCall(Error, Bytes, Overlapped) \
do { \
    SleepEx(3000, TRUE); \
    ok(Calls == 1, "%lu calls\n", Calls); \
    ok(LastError == (Error), "Error %lu (0x%lx), expected %u\n", LastError, LastError, (UINT)(Error)); \
    ok(LastBytes == (Bytes), "%lu bytes\n", LastBytes); \
    ok(LastOverlapped == (Overlapped), "Overlapped %p, expected %p\n", LastOverlapped, (Overlapped)); \
} while (0)

static void Test_Results(void)
{
    struct sockaddr_in Address;
    SOCKET Client, Server;
    WSAOVERLAPPED Overlapped;
    struct linger Linger;
    char Data[16];

    /* Data */
    CreatePair(&Client, &Server);
    StartRead(Server, Data, sizeof(Data), &Overlapped);
    ok(send(Client, "abc", 3, 0) == 3, "send: %d\n", WSAGetLastError());
    ExpectCall(NO_ERROR, 3, &Overlapped);

    /* The other side resets the connection */
    StartRead(Server, Data, sizeof(Data), &Overlapped);
    Linger.l_onoff = 1;
    Linger.l_linger = 0;
    ok(setsockopt(Client, SOL_SOCKET, SO_LINGER, (char *)&Linger, sizeof(Linger)) == 0,
       "setsockopt: %d\n", WSAGetLastError());
    closesocket(Client);
    ExpectCall(WSAECONNRESET, 0, &Overlapped);
    closesocket(Server);

    /* The program closes the socket */
    CreatePair(&Client, &Server);
    StartRead(Server, Data, sizeof(Data), &Overlapped);
    closesocket(Server);
    ExpectCall(WSA_OPERATION_ABORTED, 0, &Overlapped);
    closesocket(Client);

    /* A datagram that is too long */
    Server = CreateBound(SOCK_DGRAM, &Address);
    Client = socket(AF_INET, SOCK_DGRAM, 0);
    StartRead(Server, Data, 4, &Overlapped);
    ok(sendto(Client, "abcdefgh", 8, 0, (struct sockaddr *)&Address, sizeof(Address)) == 8,
       "sendto: %d\n", WSAGetLastError());
    ExpectCall(WSAEMSGSIZE, 4, &Overlapped);
    closesocket(Client);
    closesocket(Server);
}

static SIZE_T GetCommit(void)
{
    VM_COUNTERS Counters;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessVmCounters, &Counters, sizeof(Counters), NULL);
    ok(Status == STATUS_SUCCESS, "NtQueryInformationProcess: 0x%lx\n", Status);
    return Counters.PagefileUsage;
}

/* A request that fails at once calls no routine, and leaves nothing behind */
static void Test_Failing(void)
{
    WSAOVERLAPPED Overlapped;
    SIZE_T Before = 0, After;
    ULONG i, Good = 0;
    WSABUF Buffer;
    SOCKET Socket;
    char Byte = 0;

    Socket = socket(AF_INET, SOCK_STREAM, 0);
    ok(Socket != INVALID_SOCKET, "socket: %d\n", WSAGetLastError());
    Buffer.buf = &Byte;
    Buffer.len = 1;
    Calls = 0;
    for (i = 0; i < FAILING_CALLS + 100; i++)
    {
        if (i == 100)
            Before = GetCommit();
        ZeroMemory(&Overlapped, sizeof(Overlapped));
        if (WSASend(Socket, &Buffer, 1, NULL, 0, &Overlapped, Routine) == SOCKET_ERROR &&
            WSAGetLastError() == WSAENOTCONN)
        {
            Good++;
        }
    }
    After = GetCommit();
    ok(Good == i, "%lu of %lu calls failed with WSAENOTCONN, last error %d\n", Good, i, WSAGetLastError());
    ok(After < Before + 256 * 1024, "%Iu bytes before, %Iu after\n", Before, After);
    SleepEx(0, TRUE);
    ok(Calls == 0, "%lu calls\n", Calls);
    closesocket(Socket);
}

/* Reading from a datagram socket without an address does not bind it */
static void Test_Unbound(void)
{
    struct sockaddr_in Address;
    int Length = sizeof(Address), Ret;
    SOCKET Socket;
    ULONG NonBlocking = 1;
    char Byte;

    Socket = socket(AF_INET, SOCK_DGRAM, 0);
    ok(Socket != INVALID_SOCKET, "socket: %d\n", WSAGetLastError());
    ok(ioctlsocket(Socket, FIONBIO, &NonBlocking) == 0, "ioctlsocket: %d\n", WSAGetLastError());

    WSASetLastError(0xdeadbeef);
    Ret = recvfrom(Socket, &Byte, 1, 0, (struct sockaddr *)&Address, &Length);
    ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL, "recvfrom: %d, error %d\n", Ret, WSAGetLastError());
    ok(Length == sizeof(Address), "Length %d\n", Length);
    Ret = getsockname(Socket, (struct sockaddr *)&Address, &Length);
    ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL, "getsockname: %d, error %d\n", Ret, WSAGetLastError());

    WSASetLastError(0xdeadbeef);
    Ret = recvfrom(Socket, &Byte, 1, 0, NULL, NULL);
    ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL, "recvfrom: %d, error %d\n", Ret, WSAGetLastError());
    closesocket(Socket);
}

/* The thread waits alertably only after WSACleanup() */
static void Test_Cleanup(void)
{
    WSAOVERLAPPED Overlapped;
    SOCKET Client, Server;
    char Data[16];

    CreatePair(&Client, &Server);
    StartRead(Server, Data, sizeof(Data), &Overlapped);
    /* Closing a socket can run the routines of earlier requests, so this one
     * is the last, and WSACleanup() gets the other */
    closesocket(Server);
    ok(WSACleanup() == 0, "WSACleanup: %d\n", WSAGetLastError());
    SleepEx(100, TRUE);
    ok(Calls == 1, "%lu calls\n", Calls);
}

static void RunChild(PCSTR Name)
{
    char Path[MAX_PATH], CommandLine[MAX_PATH + 30];
    STARTUPINFOA Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Info;

    GetModuleFileNameA(NULL, Path, sizeof(Path));
    sprintf(CommandLine, "\"%s\" completion %s", Path, Name);
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, TRUE, 0, NULL, NULL, &Startup, &Info))
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
        return;
    }
    winetest_wait_child_process(Info.hProcess);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
}

START_TEST(completion)
{
    WSADATA Data;

    ok(WSAStartup(MAKEWORD(2, 2), &Data) == 0, "WSAStartup failed\n");
    if (strstr(GetCommandLineA(), " cleanup"))
    {
        Test_Cleanup();
        return;
    }
    if (strstr(GetCommandLineA(), " unbound"))
    {
        Test_Unbound();
        WSACleanup();
        return;
    }

    /* Processes of their own, as these crashed */
    RunChild("cleanup");
    RunChild("unbound");

    Test_Results();
    Test_Failing();
    WSACleanup();
}
