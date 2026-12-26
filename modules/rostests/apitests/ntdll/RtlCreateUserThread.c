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

static volatile LONG LoopRuns;

static
ULONG
NTAPI
LoopThread(PVOID Parameter)
{
    for (;;)
        LoopRuns = 1;
    return 0;
}

/* Without a stack, the thread cannot get the exception itself */
static
VOID
TakeStackAway(HANDLE Thread)
{
    CONTEXT Context;

    while (!LoopRuns)
        Sleep(10);
    SuspendThread(Thread);
    Context.ContextFlags = CONTEXT_CONTROL;
    GetThreadContext(Thread, &Context);
#ifdef _M_AMD64
    Context.Rip = 8;
    Context.Rsp = 0x1000;
#elif defined(_M_IX86)
    Context.Eip = 8;
    Context.Esp = 0x1000;
#endif
    SetThreadContext(Thread, &Context);
    ResumeThread(Thread);
}

/* The process has two threads, the other one sleeps */
static
VOID
RunChild(PCSTR Mode)
{
    HANDLE Thread;

    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    if (strcmp(Mode, "child") == 0)
    {
        RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, FaultingThread, UlongToPtr(8), &Thread, NULL);
    }
    else if (strcmp(Mode, "nostack") == 0)
    {
        RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, LoopThread, NULL, &Thread, NULL);
        TakeStackAway(Thread);
    }
    else
    {
        Thread = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)LoopThread, NULL, 0, NULL);
        TakeStackAway(Thread);
    }
    Sleep(30000);
    ExitProcess(1);
}

static
VOID
TestUnhandledException(PCSTR Program, PCSTR Mode)
{
    PROCESS_INFORMATION ProcessInfo;
    STARTUPINFOA StartupInfo;
    CHAR CommandLine[MAX_PATH + 40];
    DWORD ExitCode = 0;
    BOOL Success;

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    sprintf(CommandLine, "\"%s\" RtlCreateUserThread %s", Program, Mode);
    Success = CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo);
    ok(Success, "CreateProcess failed, error %lu\n", GetLastError());
    if (!Success)
        return;

    ok(WaitForSingleObject(ProcessInfo.hProcess, 15000) == WAIT_OBJECT_0, "%s: The process does not end\n", Mode);
    ok(GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode), "No exit code, error %lu\n", GetLastError());
    ok(ExitCode == STATUS_ACCESS_VIOLATION, "%s: Exit code 0x%lx\n", Mode, ExitCode);
    TerminateProcess(ProcessInfo.hProcess, 0);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
}

START_TEST(RtlCreateUserThread)
{
    char **Arguments;

    if (winetest_get_mainargs(&Arguments) >= 3)
    {
        RunChild(Arguments[2]);
        return;
    }

    TestParameter(0, 0);
    TestParameter(0x200000, 0x1000);
    TestUnhandledException(Arguments[0], "child");
#if defined(_M_AMD64) || defined(_M_IX86)
    TestUnhandledException(Arguments[0], "nostack");
    TestUnhandledException(Arguments[0], "nostackcsr");
#endif
}
