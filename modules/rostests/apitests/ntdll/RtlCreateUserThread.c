/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test the start and the unhandled exceptions of RtlCreateUserThread threads
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#include <winbase.h>

static PVOID ThreadParameter;

static
ULONG
NTAPI
ParameterThread(PVOID Parameter)
{
    ThreadParameter = Parameter;
    return 0x1234;
}

static
ULONG
NTAPI
FaultingThread(PVOID Parameter)
{
    *(volatile LONG *)Parameter = 1;
    return 0;
}

static
VOID
TestParameter(SIZE_T StackReserve, SIZE_T StackCommit)
{
    THREAD_BASIC_INFORMATION Info;
    NTSTATUS Status;
    HANDLE Thread;

    ThreadParameter = NULL;
    Status = RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, StackReserve, StackCommit,
                                 ParameterThread, UlongToPtr(0x5678), &Thread, NULL);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    ok_long(WaitForSingleObject(Thread, 10000), WAIT_OBJECT_0);
    ok_ptr(ThreadParameter, UlongToPtr(0x5678));
    Status = NtQueryInformationThread(Thread, ThreadBasicInformation, &Info, sizeof(Info), NULL);
    ok_hex(Status, STATUS_SUCCESS);
    ok_hex(Info.ExitStatus, 0x1234);
    NtClose(Thread);
}

/* The process has two threads, the other one sleeps */
static
VOID
RunChild(VOID)
{
    HANDLE Thread;

    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, FaultingThread, UlongToPtr(8), &Thread, NULL);
    Sleep(30000);
    ExitProcess(1);
}

static
VOID
TestUnhandledException(PCSTR Program)
{
    PROCESS_INFORMATION ProcessInfo;
    STARTUPINFOA StartupInfo;
    CHAR CommandLine[MAX_PATH + 40];
    DWORD ExitCode = 0;
    BOOL Success;

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    sprintf(CommandLine, "\"%s\" RtlCreateUserThread child", Program);
    Success = CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo);
    ok(Success, "CreateProcess failed, error %lu\n", GetLastError());
    if (!Success)
        return;

    ok_long(WaitForSingleObject(ProcessInfo.hProcess, 15000), WAIT_OBJECT_0);
    ok(GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode), "No exit code, error %lu\n", GetLastError());
    ok_hex(ExitCode, STATUS_ACCESS_VIOLATION);
    TerminateProcess(ProcessInfo.hProcess, 0);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
}

START_TEST(RtlCreateUserThread)
{
    char **Arguments;

    if (winetest_get_mainargs(&Arguments) >= 3)
    {
        RunChild();
        return;
    }

    TestParameter(0, 0);
    TestParameter(0x200000, 0x1000);
    TestUnhandledException(Arguments[0]);
}
