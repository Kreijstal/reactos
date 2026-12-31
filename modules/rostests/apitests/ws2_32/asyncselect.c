/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a WSAAsyncSelect() socket reports all data that arrives
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "ws2_32.h"

#include <winuser.h>
#include <ws2spi.h>

/*
 * recv() enables the next FD_READ message. That must also work if the program
 * calls it while Winsock is still busy with sending the message.
 */

#define ASYNC_ROUNDS 2000
#define WM_ASYNC (WM_USER + 1)

static BOOL WaitForMessage(HWND hwnd, WORD Event, DWORD Timeout)
{
    DWORD Start = GetTickCount(), Elapsed;
    MSG msg;

    for (;;)
    {
        while (PeekMessageW(&msg, hwnd, WM_ASYNC, WM_ASYNC, PM_REMOVE))
        {
            if (WSAGETSELECTEVENT(msg.lParam) == Event)
                return TRUE;
        }
        Elapsed = GetTickCount() - Start;
        if (Elapsed >= Timeout)
            return FALSE;
        MsgWaitForMultipleObjects(0, NULL, FALSE, Timeout - Elapsed, QS_ALLINPUT);
    }
}

static BOOL CreatePair(SOCKET *Client, SOCKET *Server)
{
    struct sockaddr_in Address;
    int Length = sizeof(Address);
    BOOL NoDelay = TRUE;
    SOCKET Listener;

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ok(bind(Listener, (struct sockaddr *)&Address, sizeof(Address)) == 0, "bind: %d\n", WSAGetLastError());
    ok(listen(Listener, 1) == 0, "listen: %d\n", WSAGetLastError());
    ok(getsockname(Listener, (struct sockaddr *)&Address, &Length) == 0, "getsockname: %d\n", WSAGetLastError());
    *Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(connect(*Client, (struct sockaddr *)&Address, sizeof(Address)) == 0, "connect: %d\n", WSAGetLastError());
    /* Do not wait for the acknowledgement of the previous byte */
    ok(setsockopt(*Client, IPPROTO_TCP, TCP_NODELAY, (char *)&NoDelay, sizeof(NoDelay)) == 0,
       "setsockopt: %d\n", WSAGetLastError());
    *Server = accept(Listener, NULL, NULL);
    ok(*Server != INVALID_SOCKET, "accept: %d\n", WSAGetLastError());
    closesocket(Listener);
    return *Client != INVALID_SOCKET && *Server != INVALID_SOCKET;
}

static HANDLE PostedEvent, ReadEvent;

/* Gives the program the time to handle the message before it returns */
static BOOL WSPAPI PostMessageUpcall(HWND hwnd, UINT Msg, WPARAM wParam, LPARAM lParam)
{
    if (WSAGETSELECTEVENT(lParam) == FD_READ)
    {
        SetEvent(PostedEvent);
        WaitForSingleObject(ReadEvent, 5000);
    }
    return TRUE;
}

static SOCKET WSPAPI ModifyHandleUpcall(DWORD dwCatalogEntryId, SOCKET ProposedHandle, LPINT lpErrno)
{
    *lpErrno = 0;
    return ProposedHandle;
}

static BOOL StartProvider(WSPPROC_TABLE *Table, WSAPROTOCOL_INFOW *Provider)
{
    WCHAR Path[MAX_PATH], FullPath[MAX_PATH];
    INT Protocols[] = { IPPROTO_TCP, 0 };
    INT Length = ARRAYSIZE(Path), Error = 0, Count, i;
    WSAPROTOCOL_INFOW *Info;
    WSPUPCALLTABLE Upcalls;
    LPWSPSTARTUP Startup;
    WSPDATA Data;
    DWORD Size = 0;
    BOOL Ret = FALSE;
    GUID NoProvider = { 0x12345678 };

    ok(WSCGetProviderPath(&NoProvider, Path, &Length, &Error) == SOCKET_ERROR && Error == WSAEINVAL,
       "An unknown provider: error %d\n", Error);

    WSAEnumProtocolsW(Protocols, NULL, &Size);
    Info = malloc(Size);
    Count = WSAEnumProtocolsW(Protocols, Info, &Size);
    for (i = 0; i < Count; i++)
    {
        if (Info[i].iAddressFamily == AF_INET && Info[i].ProtocolChain.ChainLen == BASE_PROTOCOL)
            break;
    }
    ok(i < Count, "There is no TCP provider\n");
    if (i < Count)
    {
        Length = 1;
        ok(WSCGetProviderPath(&Info[i].ProviderId, Path, &Length, &Error) == SOCKET_ERROR && Error == WSAEFAULT,
           "A short buffer: error %d\n", Error);
        ok(Length > 1 && Length <= ARRAYSIZE(Path), "The path needs %d characters\n", Length);
        Length = ARRAYSIZE(Path);
        Path[0] = UNICODE_NULL;
        Error = 0;
        ok(WSCGetProviderPath(&Info[i].ProviderId, Path, &Length, &Error) == 0,
           "WSCGetProviderPath failed: %d\n", Error);
        ExpandEnvironmentStringsW(Path, FullPath, ARRAYSIZE(FullPath));
        Startup = (LPWSPSTARTUP)GetProcAddress(LoadLibraryW(Path[0] ? FullPath : L"msafd.dll"), "WSPStartup");
        ok(Startup != NULL, "%ls has no WSPStartup\n", FullPath);
        if (Startup)
        {
            ZeroMemory(&Upcalls, sizeof(Upcalls));
            Upcalls.lpWPUModifyIFSHandle = ModifyHandleUpcall;
            Upcalls.lpWPUPostMessage = PostMessageUpcall;
            Error = Startup(MAKEWORD(2, 2), &Data, &Info[i], Upcalls, Table);
            ok(Error == 0, "WSPStartup failed: %d\n", Error);
            *Provider = Info[i];
            Ret = (Error == 0);
        }
    }
    free(Info);
    return Ret;
}

static void Test_ReadWhilePosting(void)
{
    WSPPROC_TABLE Table;
    WSAPROTOCOL_INFOW Provider;
    struct sockaddr_in Address;
    SOCKET Listener, Client, Server;
    WSATHREADID ThreadId;
    INT Length = sizeof(Address), Error = 0, Ret, i;
    DWORD Bytes, Flags;
    WSABUF Buffer;
    char Byte;

    ZeroMemory(&Table, sizeof(Table));
    if (!StartProvider(&Table, &Provider))
    {
        skip("No provider\n");
        return;
    }

    PostedEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    ReadEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    ThreadId.ThreadHandle = GetCurrentThread();
    ThreadId.Reserved = 0;
    Buffer.buf = &Byte;
    Buffer.len = 1;

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Listener = Table.lpWSPSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP, &Provider, 0, 0, &Error);
    ok(Listener != INVALID_SOCKET, "WSPSocket: %d\n", Error);
    ok(Table.lpWSPBind(Listener, (struct sockaddr *)&Address, sizeof(Address), &Error) == 0, "WSPBind: %d\n", Error);
    ok(Table.lpWSPListen(Listener, 1, &Error) == 0, "WSPListen: %d\n", Error);
    ok(Table.lpWSPGetSockName(Listener, (struct sockaddr *)&Address, &Length, &Error) == 0,
       "WSPGetSockName: %d\n", Error);
    Client = Table.lpWSPSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP, &Provider, 0, 0, &Error);
    ok(Client != INVALID_SOCKET, "WSPSocket: %d\n", Error);
    ok(Table.lpWSPConnect(Client, (struct sockaddr *)&Address, sizeof(Address), NULL, NULL, NULL, NULL, &Error) == 0,
       "WSPConnect: %d\n", Error);
    Server = Table.lpWSPAccept(Listener, NULL, NULL, NULL, 0, &Error);
    ok(Server != INVALID_SOCKET, "WSPAccept: %d\n", Error);

    Ret = Table.lpWSPAsyncSelect(Server, GetDesktopWindow(), WM_ASYNC, FD_READ, &Error);
    ok(Ret == 0, "WSPAsyncSelect: %d\n", Error);
    for (i = 0; i < 5; i++)
    {
        Byte = (char)i;
        Ret = Table.lpWSPSend(Client, &Buffer, 1, &Bytes, 0, NULL, NULL, &ThreadId, &Error);
        ok(Ret == 0 && Bytes == 1, "%d: WSPSend: %d\n", i, Error);
        Ret = WaitForSingleObject(PostedEvent, 3000);
        ok(Ret == WAIT_OBJECT_0, "%d: no FD_READ message\n", i);
        if (Ret != WAIT_OBJECT_0)
            break;

        Byte = (char)~i;
        Flags = 0;
        Ret = Table.lpWSPRecv(Server, &Buffer, 1, &Bytes, &Flags, NULL, NULL, &ThreadId, &Error);
        ok(Ret == 0 && Bytes == 1 && Byte == (char)i, "%d: WSPRecv returned %d, byte %d, error %d\n",
           i, Ret, Byte, Error);

        /* Now the upcall returns */
        SetEvent(ReadEvent);
    }

    Table.lpWSPCloseSocket(Client, &Error);
    Table.lpWSPCloseSocket(Server, &Error);
    Table.lpWSPCloseSocket(Listener, &Error);
}

/*
 * WSACleanup() unloads the provider. The request that waits for the events of
 * the socket ends with the last handle of the socket, on a thread of the
 * provider. A second handle makes sure that this is after the cleanup.
 */
static void Test_Cleanup(void)
{
    SOCKET Client, Server;
    HANDLE Handle;
    WSADATA Data;
    HWND hwnd;
    char Byte;
    int i;

    hwnd = CreateWindowExW(0, L"static", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    ok(hwnd != NULL, "CreateWindowEx failed: %lu\n", GetLastError());

    for (i = 0; i < 3; i++)
    {
        /* The first time it is started already */
        if (i > 0)
            ok(WSAStartup(MAKEWORD(2, 2), &Data) == 0, "%d: WSAStartup failed\n", i);

        Handle = NULL;
        if (CreatePair(&Client, &Server))
        {
            ok(WSAAsyncSelect(Server, hwnd, WM_ASYNC, FD_READ) == 0, "%d: WSAAsyncSelect: %d\n", i, WSAGetLastError());
            Byte = (char)i;
            ok(send(Client, &Byte, 1, 0) == 1, "%d: send: %d\n", i, WSAGetLastError());
            ok(WaitForMessage(hwnd, FD_READ, 3000), "%d: no FD_READ message\n", i);
            Byte = (char)~i;
            ok(recv(Server, &Byte, 1, 0) == 1 && Byte == (char)i, "%d: recv: %d\n", i, WSAGetLastError());
            ok(DuplicateHandle(GetCurrentProcess(), (HANDLE)Server, GetCurrentProcess(), &Handle,
                               0, FALSE, DUPLICATE_SAME_ACCESS), "%d: DuplicateHandle: %lu\n", i, GetLastError());
            closesocket(Client);
            closesocket(Server);
        }
        ok(WSACleanup() == 0, "%d: WSACleanup: %d\n", i, WSAGetLastError());
        Sleep(100);
        if (Handle)
            CloseHandle(Handle);
        Sleep(200);
    }
    DestroyWindow(hwnd);
}

static void RunChild(PCSTR Name)
{
    char Path[MAX_PATH], CommandLine[MAX_PATH + 30];
    STARTUPINFOA Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Info;

    GetModuleFileNameA(NULL, Path, sizeof(Path));
    sprintf(CommandLine, "\"%s\" asyncselect %s", Path, Name);
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, TRUE, 0, NULL, NULL, &Startup, &Info))
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
        return;
    }
    winetest_wait_child_process(Info.hProcess);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
}

START_TEST(asyncselect)
{
    DWORD_PTR ProcessMask, SystemMask;
    DWORD Start;
    SOCKET Client, Server;
    WSADATA Data;
    HWND hwnd;
    char Byte;
    int i, Ret;

    ok(WSAStartup(MAKEWORD(2, 2), &Data) == 0, "WSAStartup failed\n");

    /* A process of its own, as it replaces the upcalls of Winsock */
    if (strstr(GetCommandLineA(), " posting"))
    {
        Test_ReadWhilePosting();
        WSACleanup();
        return;
    }
    if (strstr(GetCommandLineA(), " cleanup"))
    {
        Test_Cleanup();
        return;
    }
    RunChild("posting");
    RunChild("cleanup");

    hwnd = CreateWindowExW(0, L"static", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    ok(hwnd != NULL, "CreateWindowEx failed: %lu\n", GetLastError());

    if (hwnd && CreatePair(&Client, &Server))
    {
        GetProcessAffinityMask(GetCurrentProcess(), &ProcessMask, &SystemMask);
        SetProcessAffinityMask(GetCurrentProcess(), 1);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

        ok(WSAAsyncSelect(Server, hwnd, WM_ASYNC, FD_READ) == 0, "WSAAsyncSelect: %d\n", WSAGetLastError());
        Start = GetTickCount();
        for (i = 0; i < ASYNC_ROUNDS && GetTickCount() - Start < 60000; i++)
        {
            Byte = (char)i;
            Ret = send(Client, &Byte, 1, 0);
            if (Ret != 1)
            {
                ok(0, "Round %d: send returned %d, error %d\n", i, Ret, WSAGetLastError());
                break;
            }
            if (!WaitForMessage(hwnd, FD_READ, 3000))
            {
                ok(0, "Round %d: no FD_READ message\n", i);
                break;
            }
            Byte = (char)~i;
            Ret = recv(Server, &Byte, 1, 0);
            if (Ret != 1 || Byte != (char)i)
            {
                ok(0, "Round %d: recv returned %d, byte %d, error %d\n", i, Ret, Byte, WSAGetLastError());
                break;
            }
        }
        ok(i == ASYNC_ROUNDS, "Stopped after %d rounds, %lu ms\n", i, GetTickCount() - Start);
        trace("%d rounds, %lu ms\n", i, GetTickCount() - Start);

        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
        SetProcessAffinityMask(GetCurrentProcess(), ProcessMask);
        closesocket(Client);
        closesocket(Server);
    }

    DestroyWindow(hwnd);
    WSACleanup();
}
