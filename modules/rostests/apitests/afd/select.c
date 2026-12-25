/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for IOCTL_AFD_SELECT
 */

#include "precomp.h"

#define POLL_HANDLES 3

typedef struct _POLL_BUFFER
{
    AFD_POLL_INFO Info;
    AFD_HANDLE MoreHandles[POLL_HANDLES - 1];
} POLL_BUFFER;

static
HANDLE
CreateTcpSocket(void)
{
    NTSTATUS Status;
    HANDLE SocketHandle;

    Status = AfdCreateSocket(&SocketHandle, AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Status == STATUS_SUCCESS, "AfdCreateSocket failed with %lx\n", Status);
    if (!NT_SUCCESS(Status))
        return NULL;

    return SocketHandle;
}

/* Starts a poll on Count handles, all of them SocketHandle */
static
NTSTATUS
StartPoll(
    _In_ HANDLE SocketHandle,
    _In_ ULONG Count,
    _In_ LONGLONG Timeout,
    _In_ HANDLE Event,
    _Out_ PIO_STATUS_BLOCK IoStatus,
    _Out_ POLL_BUFFER *Poll)
{
    ULONG i, Length;

    ASSERT(Count <= POLL_HANDLES);
    RtlZeroMemory(Poll, sizeof(*Poll));
    Poll->Info.Timeout.QuadPart = Timeout;
    Poll->Info.HandleCount = Count;
    Poll->Info.Exclusive = FALSE;
    for (i = 0; i < Count; i++)
    {
        Poll->Info.Handles[i].Handle = (SOCKET)SocketHandle;
        /* What ws2_32 asks for a socket in readfds, writefds and exceptfds */
        Poll->Info.Handles[i].Events = (i == 0) ? (AFD_EVENT_RECEIVE | AFD_EVENT_DISCONNECT |
                                                   AFD_EVENT_ABORT | AFD_EVENT_CLOSE |
                                                   AFD_EVENT_ACCEPT) :
                                       (i == 1) ? AFD_EVENT_OOB_RECEIVE :
                                                  AFD_EVENT_CONNECT_FAIL;
    }
    Length = FIELD_OFFSET(AFD_POLL_INFO, Handles) + Count * sizeof(AFD_HANDLE);

    IoStatus->Status = 0xdeadbeef;
    IoStatus->Information = 0xdeadbeef;
    return NtDeviceIoControlFile(SocketHandle,
                                 Event,
                                 NULL,
                                 NULL,
                                 IoStatus,
                                 IOCTL_AFD_SELECT,
                                 &Poll->Info,
                                 Length,
                                 &Poll->Info,
                                 Length);
}

/* A socket named several times in one poll and closed while it waits */
static
void
TestCloseWakesPoll(ULONG Count)
{
    NTSTATUS Status;
    HANDLE SocketHandle, Event;
    IO_STATUS_BLOCK IoStatus;
    POLL_BUFFER Poll;
    LARGE_INTEGER Wait;
    ULONG i;

    SocketHandle = CreateTcpSocket();
    if (!SocketHandle)
        return;

    Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    ok(Status == STATUS_SUCCESS, "NtCreateEvent failed with %lx\n", Status);

    /* 10 s relative */
    Status = StartPoll(SocketHandle, Count, -100000000LL, Event, &IoStatus, &Poll);
    ok(Status == STATUS_PENDING, "[%lu] IOCTL_AFD_SELECT returned %lx\n", Count, Status);
    if (Status != STATUS_PENDING)
    {
        NtClose(SocketHandle);
        NtClose(Event);
        return;
    }

    Sleep(100);
    Status = NtClose(SocketHandle);
    ok(Status == STATUS_SUCCESS, "NtClose failed with %lx\n", Status);

    /* Closing the socket completes the poll at once, not after its timeout */
    Wait.QuadPart = -30000000LL;
    Status = NtWaitForSingleObject(Event, FALSE, &Wait);
    ok(Status == STATUS_SUCCESS, "[%lu] poll not completed by the close: %lx\n", Count, Status);
    if (Status != STATUS_SUCCESS)
    {
        /* Do not leave the kernel writing into our stack */
        NtWaitForSingleObject(Event, FALSE, NULL);
    }

    ok(IoStatus.Status == STATUS_SUCCESS, "[%lu] IoStatus.Status = %lx\n", Count, IoStatus.Status);
    ok(Poll.Info.HandleCount >= 1 && Poll.Info.HandleCount <= Count,
       "[%lu] HandleCount = %lu\n", Count, Poll.Info.HandleCount);
    ok(IoStatus.Information == FIELD_OFFSET(AFD_POLL_INFO, Handles) + Poll.Info.HandleCount * sizeof(AFD_HANDLE),
       "[%lu] Information = %Iu\n", Count, IoStatus.Information);

    /* The local close is reported for the closed socket in the read set */
    ok(Poll.Info.HandleCount >= 1 && (Poll.Info.Handles[0].Events & AFD_EVENT_CLOSE),
       "[%lu] Events[0] = %lx\n", Count, Poll.Info.Handles[0].Events);
    for (i = 0; i < Poll.Info.HandleCount && i < Count; i++)
    {
        ok(Poll.Info.Handles[i].Handle == (SOCKET)SocketHandle,
           "[%lu] Handles[%lu].Handle = %Ix\n", Count, i, Poll.Info.Handles[i].Handle);
    }

    NtClose(Event);
}

/* A poll that names a socket several times times out normally */
static
void
TestPollTimeout(ULONG Count)
{
    NTSTATUS Status;
    HANDLE SocketHandle, Event;
    IO_STATUS_BLOCK IoStatus;
    POLL_BUFFER Poll;
    LARGE_INTEGER Wait;
    DWORD Ticks;

    SocketHandle = CreateTcpSocket();
    if (!SocketHandle)
        return;

    Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    ok(Status == STATUS_SUCCESS, "NtCreateEvent failed with %lx\n", Status);

    Ticks = GetTickCount();
    /* 200 ms relative */
    Status = StartPoll(SocketHandle, Count, -2000000LL, Event, &IoStatus, &Poll);
    ok(Status == STATUS_PENDING, "[%lu] IOCTL_AFD_SELECT returned %lx\n", Count, Status);
    if (Status == STATUS_PENDING)
    {
        Wait.QuadPart = -50000000LL;
        Status = NtWaitForSingleObject(Event, FALSE, &Wait);
        ok(Status == STATUS_SUCCESS, "[%lu] poll did not time out: %lx\n", Count, Status);
        if (Status != STATUS_SUCCESS)
            NtWaitForSingleObject(Event, FALSE, NULL);
        Ticks = GetTickCount() - Ticks;
        ok(IoStatus.Status == STATUS_TIMEOUT, "[%lu] IoStatus.Status = %lx\n", Count, IoStatus.Status);
        ok(Ticks >= 150, "[%lu] timed out after %lu ms\n", Count, Ticks);
    }

    NtClose(SocketHandle);
    NtClose(Event);
}

/* What Windows takes, as programs that poll sockets through AFD themselves
 * declare it (libuv, wepoll, mio) */
typedef struct _WINDOWS_POLL_INFO
{
    LARGE_INTEGER Timeout;
    ULONG NumberOfHandles;
    ULONG Exclusive;
    struct
    {
        HANDLE Handle;
        ULONG PollEvents;
        NTSTATUS Status;
    } Handles[1];
} WINDOWS_POLL_INFO;

/* Returns the events of a poll that a program with its own declaration makes */
static
ULONG
PollLikeWindows(SOCKET Socket, ULONG Events, LONG Milliseconds, NTSTATUS *PollStatus)
{
    WINDOWS_POLL_INFO In, Out;
    IO_STATUS_BLOCK IoStatus;
    HANDLE Event;
    NTSTATUS Status;

    Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    ok(Status == STATUS_SUCCESS, "NtCreateEvent failed with %lx\n", Status);

    In.Timeout.QuadPart = Milliseconds * -10000LL;
    In.NumberOfHandles = 1;
    In.Exclusive = 0;
    In.Handles[0].Handle = (HANDLE)Socket;
    In.Handles[0].PollEvents = Events;
    In.Handles[0].Status = 0;
    RtlFillMemory(&Out, sizeof(Out), 0xcc);

    Status = NtDeviceIoControlFile((HANDLE)Socket, Event, NULL, NULL, &IoStatus, IOCTL_AFD_SELECT,
                                   &In, sizeof(In), &Out, sizeof(Out));
    if (Status == STATUS_PENDING)
    {
        NtWaitForSingleObject(Event, FALSE, NULL);
        Status = IoStatus.Status;
    }
    NtClose(Event);

    *PollStatus = Status;
    if (Status != STATUS_SUCCESS)
        return 0;
    ok(Out.NumberOfHandles == 1, "NumberOfHandles = %lu\n", Out.NumberOfHandles);
    ok(Out.Handles[0].Handle == (HANDLE)Socket, "Handle = %p\n", Out.Handles[0].Handle);
    return Out.Handles[0].PollEvents;
}

/* Connects without blocking, waits for the end of it and asks the socket how it went */
static
void
TestPollConnect(BOOLEAN Listening)
{
    struct sockaddr_in Address;
    int Length = sizeof(Address), Ret, Error;
    SOCKET Listener, Socket;
    u_long NonBlocking = 1;
    NTSTATUS Status;
    ULONG Events;

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Listener != INVALID_SOCKET, "socket failed: %d\n", WSAGetLastError());
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Address.sin_port = 0;
    ok(bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) == 0, "bind failed: %d\n", WSAGetLastError());
    ok(getsockname(Listener, (struct sockaddr *)&Address, &Length) == 0, "getsockname failed: %d\n", WSAGetLastError());
    if (Listening)
        ok(listen(Listener, 5) == 0, "listen failed: %d\n", WSAGetLastError());

    Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Socket != INVALID_SOCKET, "socket failed: %d\n", WSAGetLastError());
    ok(ioctlsocket(Socket, FIONBIO, &NonBlocking) == 0, "ioctlsocket failed: %d\n", WSAGetLastError());

    Ret = recv(Socket, NULL, 0, 0);
    Error = WSAGetLastError();
    ok(Ret == SOCKET_ERROR && Error == WSAENOTCONN, "[%d] recv returned %d, %d\n", Listening, Ret, Error);

    Ret = connect(Socket, (struct sockaddr *)&Address, sizeof(Address));
    ok(Ret == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK, "connect returned %d, %d\n", Ret, WSAGetLastError());

    Events = PollLikeWindows(Socket, AFD_EVENT_SEND | AFD_EVENT_CONNECT_FAIL, 10000, &Status);
    ok(Status == STATUS_SUCCESS, "[%d] The poll returned %lx\n", Listening, Status);
    ok(Events == (Listening ? AFD_EVENT_SEND : AFD_EVENT_CONNECT_FAIL), "[%d] Events = %lx\n", Listening, Events);

    Ret = recv(Socket, NULL, 0, 0);
    Error = WSAGetLastError();
    if (Listening)
        ok(Ret == 0 || Error == WSAEWOULDBLOCK, "recv returned %d, %d\n", Ret, Error);
    else
        ok(Ret == SOCKET_ERROR && Error == WSAENOTCONN, "recv returned %d, %d\n", Ret, Error);

    if (Listening)
    {
        /* Nothing to read: the poll times out */
        Events = PollLikeWindows(Socket, AFD_EVENT_RECEIVE, 100, &Status);
        ok(Status == STATUS_TIMEOUT, "The poll returned %lx, events %lx\n", Status, Events);
    }

    closesocket(Socket);
    closesocket(Listener);
}

START_TEST(select)
{
    WSADATA WsaData;
    ULONG Count;

    ok(WSAStartup(MAKEWORD(2, 2), &WsaData) == 0, "WSAStartup failed\n");

    for (Count = 1; Count <= POLL_HANDLES; Count++)
    {
        TestPollTimeout(Count);
        TestCloseWakesPoll(Count);
    }

    TestPollConnect(TRUE);
    TestPollConnect(FALSE);

    WSACleanup();
}
