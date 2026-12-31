/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test what the completion routine or port of an overlapped request gets
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "ws2_32.h"

#include <mswsock.h>
#include <mstcpip.h>
#include <ndk/psfuncs.h>

#ifndef SIO_BASE_HANDLE
#define SIO_BASE_HANDLE _WSAIOR(IOC_WS2, 34)
#endif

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

/* The completion port of a socket gets a packet for every overlapped request
 * that did not fail at once, unless the lowest bit of the event is set */
#define PORT_KEY 0x1234

static void ExpectPacket_(int Line, HANDLE Port, LPOVERLAPPED Overlapped, DWORD Bytes)
{
    LPOVERLAPPED Returned = NULL;
    ULONG_PTR Key = 0;
    DWORD Count = 0xdeadbeef;
    BOOL Ret;

    Ret = GetQueuedCompletionStatus(Port, &Count, &Key, &Returned, 3000);
    ok_(__FILE__, Line)(Ret, "No packet: %lu\n", GetLastError());
    ok_(__FILE__, Line)(Returned == Overlapped, "Overlapped %p, expected %p\n", Returned, Overlapped);
    ok_(__FILE__, Line)(Key == PORT_KEY, "Key 0x%Ix\n", Key);
    ok_(__FILE__, Line)(Count == Bytes, "%lu bytes, expected %lu\n", Count, Bytes);
}
#define ExpectPacket(Port, Overlapped, Bytes) ExpectPacket_(__LINE__, Port, Overlapped, Bytes)

static void ExpectNoPacket_(int Line, HANDLE Port)
{
    LPOVERLAPPED Returned = NULL;
    ULONG_PTR Key;
    DWORD Count;
    BOOL Ret;

    Ret = GetQueuedCompletionStatus(Port, &Count, &Key, &Returned, 100);
    ok_(__FILE__, Line)(!Ret && Returned == NULL && GetLastError() == WAIT_TIMEOUT,
                        "Got %d, overlapped %p, error %lu\n", Ret, Returned, GetLastError());
}
#define ExpectNoPacket(Port) ExpectNoPacket_(__LINE__, Port)

static void Test_Port(void)
{
    static const char *Names[] = { "no event", "event", "event with its lowest bit set" };
    GUID AcceptExGuid = WSAID_ACCEPTEX, ConnectExGuid = WSAID_CONNECTEX;
    LPFN_ACCEPTEX pAcceptEx = NULL;
    LPFN_CONNECTEX pConnectEx = NULL;
    struct sockaddr_in Address, Any;
    SOCKET Client, Server, Listener;
    WSAOVERLAPPED Overlapped, Overlapped2;
    HANDLE Event, Event2, Port, Port2;
    char Data[16], Addresses[2 * (sizeof(struct sockaddr_in) + 16)];
    DWORD Flags, Bytes;
    WSABUF Buffer;
    ULONG i;
    int Ret;

    Event = CreateEventW(NULL, TRUE, FALSE, NULL);
    Event2 = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < RTL_NUMBER_OF(Names); i++)
    {
        winetest_push_context("%s", Names[i]);
        CreatePair(&Client, &Server);
        Port = CreateIoCompletionPort((HANDLE)Server, NULL, PORT_KEY, 0);
        ok(Port != NULL, "CreateIoCompletionPort: %lu\n", GetLastError());

        /* A read that has to wait */
        ZeroMemory(&Overlapped, sizeof(Overlapped));
        if (i != 0)
            Overlapped.hEvent = (HANDLE)((ULONG_PTR)Event | (i == 2));
        ResetEvent(Event);
        Flags = 0;
        Buffer.buf = Data;
        Buffer.len = sizeof(Data);
        Ret = WSARecv(Server, &Buffer, 1, NULL, &Flags, &Overlapped, NULL);
        ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSA_IO_PENDING, "WSARecv: %d, error %d\n", Ret, WSAGetLastError());
        ok(send(Client, "abc", 3, 0) == 3, "send: %d\n", WSAGetLastError());
        if (i == 2)
        {
            ok(WaitForSingleObject(Event, 3000) == WAIT_OBJECT_0, "Event not set\n");
            ExpectNoPacket(Port);
        }
        else
        {
            ExpectPacket(Port, &Overlapped, 3);
        }
        if (i == 1)
            ok(WaitForSingleObject(Event, 0) == WAIT_OBJECT_0, "Event not set\n");

        /* A write */
        ResetEvent(Event);
        Buffer.len = 4;
        Ret = WSASend(Server, &Buffer, 1, NULL, 0, &Overlapped, NULL);
        ok(Ret == 0 || WSAGetLastError() == WSA_IO_PENDING, "WSASend: %d, error %d\n", Ret, WSAGetLastError());
        if (i == 2)
            ExpectNoPacket(Port);
        else
            ExpectPacket(Port, &Overlapped, 4);

        CloseHandle(Port);
        closesocket(Client);
        closesocket(Server);
        winetest_pop_context();
    }

    /* AcceptEx and ConnectEx, with events */
    Listener = CreateBound(SOCK_STREAM, &Address);
    ok(listen(Listener, 1) == 0, "listen: %d\n", WSAGetLastError());
    Server = socket(AF_INET, SOCK_STREAM, 0);
    Client = CreateBound(SOCK_STREAM, &Any);
    Port = CreateIoCompletionPort((HANDLE)Listener, NULL, PORT_KEY, 0);
    ok(Port != NULL, "CreateIoCompletionPort: %lu\n", GetLastError());
    Port2 = CreateIoCompletionPort((HANDLE)Client, NULL, PORT_KEY, 0);
    ok(Port2 != NULL, "CreateIoCompletionPort: %lu\n", GetLastError());
    ok(WSAIoctl(Listener, SIO_GET_EXTENSION_FUNCTION_POINTER, &AcceptExGuid, sizeof(AcceptExGuid),
                &pAcceptEx, sizeof(pAcceptEx), &Bytes, NULL, NULL) == 0, "WSAIoctl: %d\n", WSAGetLastError());
    ok(WSAIoctl(Client, SIO_GET_EXTENSION_FUNCTION_POINTER, &ConnectExGuid, sizeof(ConnectExGuid),
                &pConnectEx, sizeof(pConnectEx), &Bytes, NULL, NULL) == 0, "WSAIoctl: %d\n", WSAGetLastError());
    ZeroMemory(&Overlapped, sizeof(Overlapped));
    ZeroMemory(&Overlapped2, sizeof(Overlapped2));
    Overlapped.hEvent = Event;
    Overlapped2.hEvent = Event2;
    ResetEvent(Event);
    ResetEvent(Event2);
    if (pAcceptEx && pConnectEx)
    {
        Ret = pAcceptEx(Listener, Server, Addresses, 0, sizeof(Addresses) / 2, sizeof(Addresses) / 2, &Bytes, &Overlapped);
        ok(!Ret && WSAGetLastError() == WSA_IO_PENDING, "AcceptEx: %d, error %d\n", Ret, WSAGetLastError());
        Ret = pConnectEx(Client, (struct sockaddr *)&Address, sizeof(Address), NULL, 0, NULL, &Overlapped2);
        ok(Ret || WSAGetLastError() == WSA_IO_PENDING, "ConnectEx: %d, error %d\n", Ret, WSAGetLastError());
        ExpectPacket(Port, &Overlapped, 0);
        ExpectPacket(Port2, &Overlapped2, 0);
        ok(WaitForSingleObject(Event, 0) == WAIT_OBJECT_0, "Event not set\n");
        ok(WaitForSingleObject(Event2, 0) == WAIT_OBJECT_0, "Event not set\n");
    }
    closesocket(Client);
    closesocket(Server);
    closesocket(Listener);
    CloseHandle(Port);
    CloseHandle(Port2);
    CloseHandle(Event);
    CloseHandle(Event2);
}

static void Test_Ioctl(void)
{
    struct tcp_keepalive KeepAlive = { 1, 10000, 1000 };
    struct sockaddr_in Address;
    WSAOVERLAPPED Overlapped;
    HANDLE Event, Port;
    SOCKET Client, Server, Socket;
    DWORD Bytes, Size;
    ULONG Value;
    u_long Mode;
    char Byte;
    int Ret;

    Event = CreateEventW(NULL, TRUE, FALSE, NULL);

    /* With a completion port */
    CreatePair(&Client, &Server);
    Port = CreateIoCompletionPort((HANDLE)Server, NULL, PORT_KEY, 0);
    ok(Port != NULL, "CreateIoCompletionPort: %lu\n", GetLastError());
    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Overlapped.hEvent = Event;
    Mode = 1;
    Ret = WSAIoctl(Server, FIONBIO, &Mode, sizeof(Mode), NULL, 0, &Bytes, &Overlapped, NULL);
    ok(Ret == 0, "FIONBIO: %d, error %d\n", Ret, WSAGetLastError());
    ExpectPacket(Port, &Overlapped, 0);
    ok(WaitForSingleObject(Event, 0) == WAIT_OBJECT_0, "Event not set\n");
    /* Not blocking now; if it were, this would time out */
    Size = 2000;
    setsockopt(Server, SOL_SOCKET, SO_RCVTIMEO, (char *)&Size, sizeof(Size));
    Ret = recv(Server, &Byte, 1, 0);
    ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK, "recv: %d, error %d\n", Ret, WSAGetLastError());

    ok(send(Client, "abc", 3, 0) == 3, "send: %d\n", WSAGetLastError());
    Sleep(200);
    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Value = Bytes = 0xdeadbeef;
    Ret = WSAIoctl(Server, FIONREAD, NULL, 0, &Value, sizeof(Value), &Bytes, &Overlapped, NULL);
    ok(Ret == 0, "FIONREAD: %d, error %d\n", Ret, WSAGetLastError());
    ok(Value == 3, "%lu bytes to read\n", Value);
    ok(Bytes == sizeof(Value), "%lu bytes returned\n", Bytes);
    ExpectPacket(Port, &Overlapped, sizeof(Value));

    Socket = INVALID_SOCKET;
    Ret = WSAIoctl(Server, SIO_BASE_HANDLE, NULL, 0, &Socket, sizeof(Socket), &Bytes, &Overlapped, NULL);
    ok(Ret == 0, "SIO_BASE_HANDLE: %d, error %d\n", Ret, WSAGetLastError());
    ok(Socket == Server, "Got 0x%Ix, expected 0x%Ix\n", (ULONG_PTR)Socket, (ULONG_PTR)Server);
    ok(Bytes == sizeof(Socket), "%lu bytes returned\n", Bytes);
    ExpectPacket(Port, &Overlapped, sizeof(Socket));

    Ret = WSAIoctl(Server, SIO_KEEPALIVE_VALS, &KeepAlive, sizeof(KeepAlive), NULL, 0, &Bytes, &Overlapped, NULL);
    ok(Ret == 0, "SIO_KEEPALIVE_VALS: %d, error %d\n", Ret, WSAGetLastError());
    ExpectPacket(Port, &Overlapped, 0);

    /* One that fails returns its error and does not complete */
    Overlapped.Internal = 0xdeadbeef;
    Ret = WSAIoctl(Server, SIO_BASE_HANDLE, NULL, 0, NULL, 0, &Bytes, &Overlapped, NULL);
    ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT, "SIO_BASE_HANDLE: %d, error %d\n", Ret, WSAGetLastError());
    ok(Overlapped.Internal == 0xdeadbeef, "Status 0x%Ix\n", Overlapped.Internal);
    ExpectNoPacket(Port);
    CloseHandle(Port);
    closesocket(Client);
    closesocket(Server);

    /* The routine runs when the thread waits, not inside the call */
    Server = CreateBound(SOCK_DGRAM, &Address);
    Calls = 0;
    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Ret = WSAIoctl(Server, SIO_BASE_HANDLE, NULL, 0, &Socket, sizeof(Socket), &Bytes, &Overlapped, Routine);
    ok(Ret == 0, "SIO_BASE_HANDLE: %d, error %d\n", Ret, WSAGetLastError());
    ok(Calls == 0, "%lu calls\n", Calls);
    ExpectCall(NO_ERROR, sizeof(Socket), &Overlapped);
    closesocket(Server);

    /* A socket without WSA_FLAG_OVERLAPPED ignores the OVERLAPPED, not the request */
    Server = WSASocketW(AF_INET, SOCK_DGRAM, 0, NULL, 0, 0);
    ok(Server != INVALID_SOCKET, "WSASocketW: %d\n", WSAGetLastError());
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok(bind(Server, (struct sockaddr *)&Address, sizeof(Address)) == 0, "bind: %d\n", WSAGetLastError());
    setsockopt(Server, SOL_SOCKET, SO_RCVTIMEO, (char *)&Size, sizeof(Size));
    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Mode = 1;
    Ret = WSAIoctl(Server, FIONBIO, &Mode, sizeof(Mode), NULL, 0, &Bytes, &Overlapped, NULL);
    ok(Ret == 0, "FIONBIO: %d, error %d\n", Ret, WSAGetLastError());
    Ret = recv(Server, &Byte, 1, 0);
    ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK, "recv: %d, error %d\n", Ret, WSAGetLastError());
    closesocket(Server);
    CloseHandle(Event);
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
    Test_Port();
    Test_Ioctl();
    WSACleanup();
}
