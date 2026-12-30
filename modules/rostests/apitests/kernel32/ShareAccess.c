/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for the share access of files
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <winioctl.h>

#ifndef FSCTL_REQUEST_BATCH_OPLOCK
#define FSCTL_REQUEST_BATCH_OPLOCK CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 2, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

#define SHARE_ALL (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)

static WCHAR FileName[MAX_PATH];
static WCHAR LinkName[MAX_PATH];
static volatile LONG Failures;
static volatile DWORD LastFailure;

static HANDLE OpenIt(PCWSTR Name, DWORD Access, DWORD Share, DWORD Flags)
{
    SetLastError(0xdeadbeef);
    return CreateFileW(Name, Access, Share, NULL, OPEN_EXISTING, Flags, NULL);
}

static VOID ExpectOpen(PCWSTR Name, DWORD Access, DWORD Share, DWORD Expected, int Line)
{
    HANDLE File = OpenIt(Name, Access, Share, 0);
    DWORD Error = (File == INVALID_HANDLE_VALUE) ? GetLastError() : ERROR_SUCCESS;

    ok_(__FILE__, Line)(Error == Expected, "Error %lu, expected %lu\n", Error, Expected);
    if (File != INVALID_HANDLE_VALUE)
        CloseHandle(File);
}

static VOID TestRefusedOpen(VOID)
{
    HANDLE File;

    File = OpenIt(FileName, GENERIC_READ, FILE_SHARE_READ, 0);
    ok(File != INVALID_HANDLE_VALUE, "Error %lu\n", GetLastError());
    ExpectOpen(FileName, GENERIC_READ, 0, ERROR_SHARING_VIOLATION, __LINE__);
    ExpectOpen(FileName, GENERIC_WRITE, SHARE_ALL, ERROR_SHARING_VIOLATION, __LINE__);
    ExpectOpen(FileName, GENERIC_READ, FILE_SHARE_READ, ERROR_SUCCESS, __LINE__);
    ExpectOpen(FileName, GENERIC_READ, 0, ERROR_SHARING_VIOLATION, __LINE__);
    CloseHandle(File);
    ExpectOpen(FileName, GENERIC_READ | GENERIC_WRITE, 0, ERROR_SUCCESS, __LINE__);
}

static VOID TestLinks(VOID)
{
    HANDLE File;

    /* Both names are the same file */
    File = OpenIt(FileName, GENERIC_READ, 0, 0);
    ok(File != INVALID_HANDLE_VALUE, "Error %lu\n", GetLastError());
    ExpectOpen(LinkName, GENERIC_READ, SHARE_ALL, ERROR_SHARING_VIOLATION, __LINE__);
    ExpectOpen(FileName, GENERIC_READ, SHARE_ALL, ERROR_SHARING_VIOLATION, __LINE__);
    CloseHandle(File);
    ExpectOpen(LinkName, GENERIC_READ, 0, ERROR_SUCCESS, __LINE__);
    ExpectOpen(FileName, GENERIC_READ, 0, ERROR_SUCCESS, __LINE__);
}

static DWORD WINAPI OplockThread(PVOID Parameter)
{
    return HandleToUlong(OpenIt(Parameter, GENERIC_READ, FILE_SHARE_READ, 0));
}

static VOID TestOplock(PCWSTR SecondName)
{
    OVERLAPPED Overlapped;
    HANDLE File, Second, Thread;
    DWORD Bytes, Wait, Handle = 0;
    BOOL Ret;

    ZeroMemory(&Overlapped, sizeof(Overlapped));
    Overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    File = OpenIt(FileName, GENERIC_READ, SHARE_ALL, FILE_FLAG_OVERLAPPED);
    ok(File != INVALID_HANDLE_VALUE, "Error %lu\n", GetLastError());

    Ret = DeviceIoControl(File, FSCTL_REQUEST_BATCH_OPLOCK, NULL, 0, NULL, 0, &Bytes, &Overlapped);
    if (Ret || GetLastError() != ERROR_IO_PENDING)
    {
        skip("No oplock, error %lu\n", GetLastError());
        CloseHandle(File);
        CloseHandle(Overlapped.hEvent);
        return;
    }

    /* The second open waits until the first handle is closed */
    Thread = CreateThread(NULL, 0, OplockThread, (PVOID)SecondName, 0, NULL);
    Wait = WaitForSingleObject(Overlapped.hEvent, 5000);
    ok(Wait == WAIT_OBJECT_0, "The oplock was not broken\n");
    Wait = WaitForSingleObject(Thread, 200);
    ok(Wait == WAIT_TIMEOUT, "The open did not wait, %lu\n", Wait);
    CloseHandle(File);
    Wait = WaitForSingleObject(Thread, 10000);
    ok(Wait == WAIT_OBJECT_0, "The open does not end, %lu\n", Wait);
    GetExitCodeThread(Thread, &Handle);
    CloseHandle(Thread);
    Second = LongToHandle(Handle);
    ok(Second != INVALID_HANDLE_VALUE, "The open failed\n");

    /* It counts like any other open */
    ExpectOpen(FileName, GENERIC_WRITE, SHARE_ALL, ERROR_SHARING_VIOLATION, __LINE__);
    CloseHandle(Second);
    ExpectOpen(FileName, GENERIC_READ | GENERIC_WRITE, 0, ERROR_SUCCESS, __LINE__);
    CloseHandle(Overlapped.hEvent);
}

static DWORD WINAPI OpenCloseThread(PVOID Parameter)
{
    HANDLE File;
    ULONG i;

    for (i = 0; i < 3000; i++)
    {
        File = OpenIt((i & 1) ? FileName : Parameter, GENERIC_READ, FILE_SHARE_READ, 0);
        if (File == INVALID_HANDLE_VALUE)
        {
            LastFailure = GetLastError();
            InterlockedIncrement(&Failures);
        }
        else
        {
            CloseHandle(File);
        }
    }
    return 0;
}

static VOID TestRace(PCWSTR SecondName)
{
    HANDLE Threads[4];
    ULONG i;

    Failures = 0;
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
        Threads[i] = CreateThread(NULL, 0, OpenCloseThread, (PVOID)SecondName, 0, NULL);
    WaitForMultipleObjects(RTL_NUMBER_OF(Threads), Threads, TRUE, INFINITE);
    for (i = 0; i < RTL_NUMBER_OF(Threads); i++)
        CloseHandle(Threads[i]);
    ok(Failures == 0, "%ld opens failed, last error %lu\n", Failures, LastFailure);
    ExpectOpen(FileName, GENERIC_READ | GENERIC_WRITE, 0, ERROR_SUCCESS, __LINE__);
}

START_TEST(ShareAccess)
{
    WCHAR TempPath[MAX_PATH];
    WCHAR FileSystem[32] = L"";
    WCHAR Root[4];
    HANDLE File;
    BOOL HasLink;

    GetTempPathW(RTL_NUMBER_OF(TempPath), TempPath);
    lstrcpynW(Root, TempPath, RTL_NUMBER_OF(Root));
    GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, RTL_NUMBER_OF(FileSystem));
    trace("%S is %S\n", Root, FileSystem);

    GetTempFileNameW(TempPath, L"shr", 0, FileName);
    lstrcpyW(LinkName, FileName);
    lstrcatW(LinkName, L".lnk");
    File = CreateFileW(FileName, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    ok(File != INVALID_HANDLE_VALUE, "Error %lu\n", GetLastError());
    CloseHandle(File);
    HasLink = CreateHardLinkW(LinkName, FileName, NULL);
    if (!HasLink)
        skip("No hard links, error %lu\n", GetLastError());

    TestRefusedOpen();
    TestOplock(FileName);
    TestRace(FileName);
    if (HasLink)
    {
        TestLinks();
        TestOplock(LinkName);
        TestRace(LinkName);
        ok(DeleteFileW(LinkName), "Error %lu\n", GetLastError());
    }
    ok(DeleteFileW(FileName), "Error %lu\n", GetLastError());
}
