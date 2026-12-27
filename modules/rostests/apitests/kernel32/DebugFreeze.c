/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for two debug events that freeze a process at the same time
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define EVENT_NAME L"DebugFreezeAlive"

static void Child(void)
{
    HANDLE Alive = OpenEventW(EVENT_MODIFY_STATE, FALSE, EVENT_NAME);

    while (Alive)
    {
        SetEvent(Alive);
        Sleep(10);
    }
}

/* Continues events until the one of the thread was read, or none comes */
static BOOL WaitForThread(DWORD ThreadId, DWORD Timeout, LPDEBUG_EVENT Event)
{
    while (WaitForDebugEvent(Event, Timeout))
    {
        if (Event->dwDebugEventCode == CREATE_THREAD_DEBUG_EVENT && Event->dwThreadId == ThreadId)
            return TRUE;
        if (Event->dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT)
            CloseHandle(Event->u.CreateProcessInfo.hFile);
        else if (Event->dwDebugEventCode == LOAD_DLL_DEBUG_EVENT)
            CloseHandle(Event->u.LoadDll.hFile);
        ContinueDebugEvent(Event->dwProcessId, Event->dwThreadId, DBG_CONTINUE);
    }
    return FALSE;
}

static void Test_Freeze(int Count)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 50];
    STARTUPINFOW Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Info;
    LPTHREAD_START_ROUTINE Start;
    DEBUG_EVENT Event;
    HANDLE Alive, Threads[4];
    DWORD Ids[4];
    BOOL Ret;
    int i;

    Alive = CreateEventW(NULL, FALSE, FALSE, EVENT_NAME);
    ok(Alive != NULL, "CreateEvent failed: %lu\n", GetLastError());

    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" DebugFreeze child", Path);
    Ret = CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, DEBUG_ONLY_THIS_PROCESS,
                         NULL, NULL, &Startup, &Info);
    ok(Ret, "CreateProcess failed: %lu\n", GetLastError());
    if (!Ret)
        return;

    WaitForThread(0, 1000, &Event);
    ok(WaitForSingleObject(Alive, 2000) == WAIT_OBJECT_0, "The process does not run\n");

    /* The first thread stops the process. The others are created after that,
       so they run, and each of them stops the process, too. */
    Start = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetCurrentThreadId");
    for (i = 0; i < Count; i++)
    {
        Threads[i] = CreateRemoteThread(Info.hProcess, NULL, 0, Start, NULL, 0, &Ids[i]);
        ok(Threads[i] != NULL, "CreateRemoteThread failed: %lu\n", GetLastError());
        if (i == 0)
            ok(WaitForThread(Ids[0], 5000, &Event), "No event for the first thread\n");
        else
            Sleep(200);
    }

    ResetEvent(Alive);
    ok(WaitForSingleObject(Alive, 300) == WAIT_TIMEOUT, "%d threads: the process is not stopped\n", Count);

    for (i = 1; i < Count; i++)
    {
        ok(ContinueDebugEvent(Info.dwProcessId, Ids[i - 1], DBG_CONTINUE), "Error %lu\n", GetLastError());
        ok(WaitForThread(Ids[i], 5000, &Event), "No event for thread %d\n", i);

        /* This one still has it stopped */
        ResetEvent(Alive);
        ok(WaitForSingleObject(Alive, 300) == WAIT_TIMEOUT, "%d threads: runs after %d events\n", Count, i);
    }
    ok(ContinueDebugEvent(Info.dwProcessId, Ids[Count - 1], DBG_CONTINUE), "Error %lu\n", GetLastError());
    WaitForThread(0, 500, &Event);

    /* All of them were continued */
    ResetEvent(Alive);
    ok(WaitForSingleObject(Alive, 2000) == WAIT_OBJECT_0, "%d threads: the process is stuck\n", Count);
    for (i = 0; i < Count; i++)
    {
        ok(WaitForSingleObject(Threads[i], 2000) == WAIT_OBJECT_0, "%d threads: %d is stuck\n", Count, i);
        CloseHandle(Threads[i]);
    }

    TerminateProcess(Info.hProcess, 0);
    DebugActiveProcessStop(Info.dwProcessId);
    WaitForSingleObject(Info.hProcess, 5000);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
    CloseHandle(Alive);
}

START_TEST(DebugFreeze)
{
    if (wcsstr(GetCommandLineW(), L" child"))
    {
        Child();
        return;
    }

    Test_Freeze(1);
    Test_Freeze(2);
    Test_Freeze(3);
    Test_Freeze(4);
}
