/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for opportunistic locks
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <winioctl.h>

/* Not in the headers of the older versions */
#define OPLOCK_CODE(Function) CTL_CODE(FILE_DEVICE_FILE_SYSTEM, Function, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define REQUEST_LEVEL_1     OPLOCK_CODE(0)
#define REQUEST_LEVEL_2     OPLOCK_CODE(1)
#define REQUEST_BATCH       OPLOCK_CODE(2)
#define BREAK_ACKNOWLEDGE   OPLOCK_CODE(3)
#define REQUEST_FILTER      OPLOCK_CODE(23)

#define BROKEN_TO_LEVEL_2   7
#define BROKEN_TO_NONE      8

#define SHARE_ALL (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)

typedef struct _REQUEST
{
    OVERLAPPED Overlapped;
} REQUEST, *PREQUEST;

static WCHAR FileName[MAX_PATH];

static HANDLE Open(DWORD Access, DWORD Flags)
{
    HANDLE File = CreateFileW(FileName, Access, SHARE_ALL, NULL, OPEN_EXISTING, Flags, NULL);
    ok(File != INVALID_HANDLE_VALUE, "Error %lu\n", GetLastError());
    return File;
}

static DWORD Send(HANDLE File, DWORD Code, PREQUEST Request)
{
    DWORD Error = ERROR_SUCCESS, Bytes;

    ZeroMemory(Request, sizeof(*Request));
    Request->Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!DeviceIoControl(File, Code, NULL, 0, NULL, 0, &Bytes, &Request->Overlapped))
        Error = GetLastError();
    return Error;
}

static VOID ExpectEnd(PREQUEST Request, DWORD Status, ULONG_PTR Information, int Line)
{
    DWORD Wait = WaitForSingleObject(Request->Overlapped.hEvent, 5000);

    ok_(__FILE__, Line)(Wait == WAIT_OBJECT_0, "The request does not end, %lu\n", Wait);
    if (Wait == WAIT_OBJECT_0)
    {
        ok_(__FILE__, Line)(Request->Overlapped.Internal == Status, "Status 0x%Ix\n", Request->Overlapped.Internal);
        if (Status == 0)
            ok_(__FILE__, Line)(Request->Overlapped.InternalHigh == Information, "Information %Iu\n", Request->Overlapped.InternalHigh);
    }
    CloseHandle(Request->Overlapped.hEvent);
}

static VOID ExpectWaiting(PREQUEST Request, int Line)
{
    DWORD Wait = WaitForSingleObject(Request->Overlapped.hEvent, 100);
    ok_(__FILE__, Line)(Wait == WAIT_TIMEOUT, "The request has ended, status 0x%Ix, information %Iu\n",
                        Request->Overlapped.Internal, Request->Overlapped.InternalHigh);
}

static DWORD WINAPI OpenerThread(PVOID Parameter)
{
    HANDLE File = CreateFileW(FileName, PtrToUlong(Parameter), SHARE_ALL, NULL, OPEN_EXISTING, 0, NULL);

    if (File == INVALID_HANDLE_VALUE)
        return GetLastError();
    CloseHandle(File);
    return ERROR_SUCCESS;
}

static HANDLE StartOpen(DWORD Access)
{
    return CreateThread(NULL, 0, OpenerThread, ULongToPtr(Access), 0, NULL);
}

static VOID ExpectOpened(HANDLE Thread, int Line)
{
    DWORD Error = 0xdeadbeef, Wait = WaitForSingleObject(Thread, 5000);

    ok_(__FILE__, Line)(Wait == WAIT_OBJECT_0, "The open does not end, %lu\n", Wait);
    GetExitCodeThread(Thread, &Error);
    ok_(__FILE__, Line)(Error == ERROR_SUCCESS, "Error %lu\n", Error);
    CloseHandle(Thread);
}

/* The oplock ends with its handle, or when it is canceled */
static VOID TestEnd(DWORD Code)
{
    REQUEST Request;
    HANDLE File;
    ULONG i;

    for (i = 0; i < 20; i++)
    {
        File = Open(GENERIC_READ, FILE_FLAG_OVERLAPPED);
        ok_long(Send(File, Code, &Request), ERROR_IO_PENDING);
        ExpectWaiting(&Request, __LINE__);
        CloseHandle(File);
        ExpectEnd(&Request, 0, BROKEN_TO_NONE, __LINE__);

        File = Open(GENERIC_READ, FILE_FLAG_OVERLAPPED);
        ok_long(Send(File, Code, &Request), ERROR_IO_PENDING);
        ok(CancelIo(File), "Error %lu\n", GetLastError());
        ExpectEnd(&Request, 0xC0000120 /* STATUS_CANCELLED */, 0, __LINE__);
        CloseHandle(File);
    }
}

static VOID TestRefused(VOID)
{
    REQUEST Request;
    HANDLE File, File2;

    /* A synchronous handle can't have one */
    File = Open(GENERIC_READ, 0);
    ok_long(Send(File, REQUEST_BATCH, &Request), ERROR_OPLOCK_NOT_GRANTED);
    CloseHandle(Request.Overlapped.hEvent);
    CloseHandle(File);

    /* An exclusive one is for the only handle */
    File = Open(GENERIC_READ, FILE_FLAG_OVERLAPPED);
    File2 = Open(GENERIC_READ, FILE_FLAG_OVERLAPPED);
    ok_long(Send(File, REQUEST_LEVEL_1, &Request), ERROR_OPLOCK_NOT_GRANTED);
    CloseHandle(Request.Overlapped.hEvent);
    CloseHandle(File2);

    /* There is nothing to acknowledge */
    ok_long(Send(File, BREAK_ACKNOWLEDGE, &Request), ERROR_INVALID_OPLOCK_PROTOCOL);
    CloseHandle(Request.Overlapped.hEvent);
    CloseHandle(File);
}

static VOID TestBreak(DWORD Code)
{
    REQUEST Request, Acknowledge;
    HANDLE File, File2, Threads[3];
    ULONG i;

    File = Open(GENERIC_READ, FILE_FLAG_OVERLAPPED);
    ok_long(Send(File, Code, &Request), ERROR_IO_PENDING);

    /* There is no break yet */
    ok_long(Send(File, BREAK_ACKNOWLEDGE, &Acknowledge), ERROR_INVALID_OPLOCK_PROTOCOL);
    CloseHandle(Acknowledge.Overlapped.hEvent);

    /* The attributes don't matter */
    File2 = Open(FILE_READ_ATTRIBUTES, 0);
    ExpectWaiting(&Request, __LINE__);
    CloseHandle(File2);

    /* All these wait for the acknowledge */
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
        Threads[i] = StartOpen(GENERIC_READ);
    ExpectEnd(&Request, 0, BROKEN_TO_LEVEL_2, __LINE__);
    ok(WaitForMultipleObjects(RTL_NUMBER_OF(Threads), Threads, FALSE, 200) == WAIT_TIMEOUT, "An open did not wait\n");
    ok_long(Send(File, BREAK_ACKNOWLEDGE, &Acknowledge), ERROR_IO_PENDING);
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
        ExpectOpened(Threads[i], __LINE__);

    /* Now it is a shared one, which also ends */
    ExpectWaiting(&Acknowledge, __LINE__);
    CloseHandle(File);
    ExpectEnd(&Acknowledge, 0, BROKEN_TO_NONE, __LINE__);
}

static VOID TestFilter(VOID)
{
    REQUEST Request, Acknowledge;
    HANDLE File, File2, Thread;

    File = Open(FILE_READ_ATTRIBUTES, FILE_FLAG_OVERLAPPED);
    ok_long(Send(File, REQUEST_FILTER, &Request), ERROR_IO_PENDING);

    /* Readers don't break it, writers do */
    File2 = Open(GENERIC_READ, 0);
    ExpectWaiting(&Request, __LINE__);
    CloseHandle(File2);
    Thread = StartOpen(GENERIC_WRITE);
    ExpectEnd(&Request, 0, BROKEN_TO_NONE, __LINE__);
    ok(WaitForSingleObject(Thread, 200) == WAIT_TIMEOUT, "The open did not wait\n");
    ok_long(Send(File, BREAK_ACKNOWLEDGE, &Acknowledge), ERROR_SUCCESS);
    CloseHandle(Acknowledge.Overlapped.hEvent);
    ExpectOpened(Thread, __LINE__);
    CloseHandle(File);
}

static VOID TestShared(VOID)
{
    REQUEST Requests[4], Exclusive;
    HANDLE File, File2, Writer;
    DWORD Bytes;
    ULONG i;

    File = Open(GENERIC_READ, FILE_FLAG_OVERLAPPED);
    File2 = Open(GENERIC_READ, FILE_FLAG_OVERLAPPED);
    for (i = 0; i < RTL_NUMBER_OF(Requests); i++)
        ok_long(Send((i & 1) ? File : File2, REQUEST_LEVEL_2, &Requests[i]), ERROR_IO_PENDING);
    Writer = Open(GENERIC_WRITE, 0);
    for (i = 0; i < RTL_NUMBER_OF(Requests); i++)
        ExpectWaiting(&Requests[i], __LINE__);

    /* A write ends them all, without waiting for anybody */
    ok(WriteFile(Writer, "x", 1, &Bytes, NULL), "Error %lu\n", GetLastError());
    for (i = 0; i < RTL_NUMBER_OF(Requests); i++)
        ExpectEnd(&Requests[i], 0, BROKEN_TO_NONE, __LINE__);
    CloseHandle(Writer);
    CloseHandle(File2);

    /* An exclusive one replaces those of the same handle */
    ok_long(Send(File, REQUEST_LEVEL_2, &Requests[0]), ERROR_IO_PENDING);
    ok_long(Send(File, REQUEST_LEVEL_2, &Requests[1]), ERROR_IO_PENDING);
    ok_long(Send(File, REQUEST_LEVEL_1, &Exclusive), ERROR_IO_PENDING);
    ExpectEnd(&Requests[0], 0, BROKEN_TO_NONE, __LINE__);
    ExpectEnd(&Requests[1], 0, BROKEN_TO_NONE, __LINE__);
    ExpectWaiting(&Exclusive, __LINE__);
    CloseHandle(File);
    ExpectEnd(&Exclusive, 0, BROKEN_TO_NONE, __LINE__);
}

START_TEST(Oplock)
{
    WCHAR TempPath[MAX_PATH];
    REQUEST Request;
    HANDLE File;
    DWORD Error;

    GetTempPathW(RTL_NUMBER_OF(TempPath), TempPath);
    GetTempFileNameW(TempPath, L"opl", 0, FileName);

    File = Open(GENERIC_READ, FILE_FLAG_OVERLAPPED);
    Error = Send(File, REQUEST_LEVEL_1, &Request);
    CloseHandle(File);
    if (Error == ERROR_IO_PENDING)
        ExpectEnd(&Request, 0, BROKEN_TO_NONE, __LINE__);
    if (Error == ERROR_INVALID_FUNCTION)
    {
        skip("This file system has no oplocks\n");
        DeleteFileW(FileName);
        return;
    }
    ok_long(Error, ERROR_IO_PENDING);

    TestRefused();
    TestEnd(REQUEST_LEVEL_1);
    TestEnd(REQUEST_BATCH);
    TestEnd(REQUEST_LEVEL_2);
    TestBreak(REQUEST_LEVEL_1);
    TestBreak(REQUEST_BATCH);
    TestFilter();
    TestShared();
    ok(DeleteFileW(FileName), "Error %lu\n", GetLastError());
}
