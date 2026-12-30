/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for BindIoCompletionCallback
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static HANDLE CallbackEvent;
static volatile LONG CallbackCount;
static DWORD CallbackError;
static DWORD CallbackBytes;
static LPOVERLAPPED CallbackOverlapped;
static DWORD CallbackThread;

static
VOID
WINAPI
IoCallback(DWORD ErrorCode, DWORD Bytes, LPOVERLAPPED Overlapped)
{
    CallbackError = ErrorCode;
    CallbackBytes = Bytes;
    CallbackOverlapped = Overlapped;
    CallbackThread = GetCurrentThreadId();
    InterlockedIncrement(&CallbackCount);
    SetEvent(CallbackEvent);
}

/* The first use of the thread pool in this process: nothing else may have
   started a worker thread */
static
void
TestFile(void)
{
    char Directory[MAX_PATH], FileName[MAX_PATH];
    OVERLAPPED Overlapped;
    HANDLE File;
    DWORD Written, Wait;
    BOOL Ret;

    GetTempPathA(sizeof(Directory), Directory);
    Ret = GetTempFileNameA(Directory, "bic", 0, FileName) != 0;
    ok(Ret, "GetTempFileNameA failed with %lu\n", GetLastError());

    File = CreateFileA(FileName, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_FLAG_OVERLAPPED | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFileA failed with %lu\n", GetLastError());
    if (File == INVALID_HANDLE_VALUE)
        return;

    Ret = BindIoCompletionCallback(File, IoCallback, 0);
    ok(Ret, "BindIoCompletionCallback failed with %lu\n", GetLastError());

    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Ret = WriteFile(File, "test", 4, &Written, &Overlapped);
    ok(Ret || GetLastError() == ERROR_IO_PENDING, "WriteFile failed with %lu\n", GetLastError());

    Wait = WaitForSingleObject(CallbackEvent, 5000);
    ok(Wait == WAIT_OBJECT_0, "The callback was not called\n");
    if (Wait == WAIT_OBJECT_0)
    {
        ok(CallbackCount == 1, "The callback was called %ld times\n", CallbackCount);
        ok(CallbackError == ERROR_SUCCESS, "Got error %lx\n", CallbackError);
        ok(CallbackBytes == 4, "Got %lu bytes\n", CallbackBytes);
        ok(CallbackOverlapped == &Overlapped, "Got %p, expected %p\n", CallbackOverlapped, &Overlapped);
        ok(CallbackThread != GetCurrentThreadId(), "Called in the wrong thread\n");
    }

    CloseHandle(File);
}

/* A request that fails later tells the callback about it */
static
void
TestFailure(void)
{
    static const char PipeName[] = "\\\\.\\pipe\\BindIoCompletionCallback_test";
    OVERLAPPED Overlapped;
    HANDLE Server, Client;
    char Buffer[16];
    DWORD Read, Wait;
    BOOL Ret;

    Server = CreateNamedPipeA(PipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                              PIPE_TYPE_BYTE, 1, 512, 512, 0, NULL);
    ok(Server != INVALID_HANDLE_VALUE, "CreateNamedPipeA failed with %lu\n", GetLastError());
    if (Server == INVALID_HANDLE_VALUE)
        return;
    Client = CreateFileA(PipeName, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(Client != INVALID_HANDLE_VALUE, "CreateFileA failed with %lu\n", GetLastError());

    Ret = BindIoCompletionCallback(Server, IoCallback, 0);
    ok(Ret, "BindIoCompletionCallback failed with %lu\n", GetLastError());

    ResetEvent(CallbackEvent);
    CallbackCount = 0;
    CallbackError = 0xdeadbeef;
    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Ret = ReadFile(Server, Buffer, sizeof(Buffer), &Read, &Overlapped);
    ok(!Ret && GetLastError() == ERROR_IO_PENDING, "ReadFile returned %d, error %lu\n", Ret, GetLastError());
    ok(WaitForSingleObject(CallbackEvent, 200) == WAIT_TIMEOUT, "The callback was called too early\n");

    CloseHandle(Client);

    Wait = WaitForSingleObject(CallbackEvent, 5000);
    ok(Wait == WAIT_OBJECT_0, "The callback was not called\n");
    if (Wait == WAIT_OBJECT_0)
    {
        ok(CallbackCount == 1, "The callback was called %ld times\n", CallbackCount);
        ok(CallbackError == 0xC000014B /* STATUS_PIPE_BROKEN, not a Win32 error */, "Got error %lx\n", CallbackError);
        ok(CallbackBytes == 0, "Got %lu bytes\n", CallbackBytes);
        ok(CallbackOverlapped == &Overlapped, "Got %p, expected %p\n", CallbackOverlapped, &Overlapped);
    }

    CloseHandle(Server);
}

START_TEST(BindIoCompletionCallback)
{
    CallbackEvent = CreateEventW(NULL, FALSE, FALSE, NULL);

    TestFile();
    TestFailure();

    SetLastError(0xdeadbeef);
    ok(!BindIoCompletionCallback(NULL, IoCallback, 0), "NULL handle accepted\n");
    ok(GetLastError() == ERROR_INVALID_PARAMETER, "Got error %lu\n", GetLastError());

    CloseHandle(CallbackEvent);
}
