/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the commit charge of a process that has ended
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#include <ndk/psfuncs.h>

#define CHILD_MEGABYTES 64

/* The memory that can still be committed, in megabytes */
static int Available(void)
{
    MEMORYSTATUSEX Status = { sizeof(Status) };

    ok(GlobalMemoryStatusEx(&Status), "GlobalMemoryStatusEx failed: %lu\n", GetLastError());
    return (int)(Status.ullAvailPageFile >> 20);
}

static void Test_Ended(BOOL Terminate)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 50];
    STARTUPINFOW Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Info;
    HANDLE Ready, Exit;
    int Before, Running, Ended;
    BOOL Ret;

    Ready = CreateEventW(NULL, FALSE, FALSE, L"EndedProcessMemoryReady");
    Exit = CreateEventW(NULL, FALSE, FALSE, L"EndedProcessMemoryExit");
    ok(Ready && Exit, "CreateEvent failed: %lu\n", GetLastError());

    Before = Available();
    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" EndedProcessMemory child", Path);
    Ret = CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &Startup, &Info);
    ok(Ret, "CreateProcess failed: %lu\n", GetLastError());
    if (!Ret)
        return;

    ok(WaitForSingleObject(Ready, 10000) == WAIT_OBJECT_0, "The process has no memory\n");
    Running = Available();
    ok(Before - Running > CHILD_MEGABYTES / 2, "The process took %d MB\n", Before - Running);

    if (Terminate)
        TerminateProcess(Info.hProcess, 0);
    else
        SetEvent(Exit);
    ok(WaitForSingleObject(Info.hProcess, 10000) == WAIT_OBJECT_0, "The process did not end\n");
    CloseHandle(Info.hThread);
    Sleep(500);

    /* The handle keeps the process object, but not the memory */
    Ended = Available();
    ok(Ended - Running > CHILD_MEGABYTES / 2, "%d: the process returned only %d MB\n",
       Terminate, Ended - Running);

    CloseHandle(Info.hProcess);
    CloseHandle(Ready);
    CloseHandle(Exit);
}

static DWORD WINAPI AllocThread(PVOID Parameter)
{
    PVOID Memory;
    int i;

    for (i = 0; i < 20000; i++)
    {
        Memory = VirtualAlloc(NULL, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (Memory)
            VirtualFree(Memory, 0, MEM_RELEASE);
        else
            InterlockedIncrement((PLONG)Parameter);
    }
    return 0;
}

/* The pages the process has committed */
static LONG_PTR Committed(void)
{
    VM_COUNTERS Counters;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessVmCounters,
                                       &Counters, sizeof(Counters), NULL);
    ok_hex(Status, STATUS_SUCCESS);
    return (LONG_PTR)Counters.PagefileUsage / 0x1000;
}

/* Several threads that commit and free memory leave the counter as it was */
static void Test_Threads(void)
{
    HANDLE Threads[4];
    LONG Failures = 0;
    LONG_PTR Before, After;
    int i;

    Before = Committed();
    for (i = 0; i < ARRAYSIZE(Threads); i++)
    {
        Threads[i] = CreateThread(NULL, 0, AllocThread, &Failures, 0, NULL);
        ok(Threads[i] != NULL, "CreateThread failed: %lu\n", GetLastError());
    }
    WaitForMultipleObjects(ARRAYSIZE(Threads), Threads, TRUE, INFINITE);
    for (i = 0; i < ARRAYSIZE(Threads); i++)
        CloseHandle(Threads[i]);
    Sleep(200);
    After = Committed();

    ok(Failures == 0, "%ld allocations failed\n", Failures);
    ok(After - Before < 64 && Before - After < 64, "%ld pages before, %ld after\n",
       (LONG)Before, (LONG)After);
}

START_TEST(EndedProcessMemory)
{
    if (wcsstr(GetCommandLineW(), L" child"))
    {
        HANDLE Exit = OpenEventW(SYNCHRONIZE, FALSE, L"EndedProcessMemoryExit");

        if (Exit && VirtualAlloc(NULL, CHILD_MEGABYTES << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE))
        {
            SetEvent(OpenEventW(EVENT_MODIFY_STATE, FALSE, L"EndedProcessMemoryReady"));
            WaitForSingleObject(Exit, 20000);
        }
        ExitProcess(0);
    }

    Test_Ended(TRUE);
    Test_Ended(FALSE);
    Test_Threads();
}
