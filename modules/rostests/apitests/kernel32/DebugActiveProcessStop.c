/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for DebugActiveProcessStop
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

/* Attaches, handles some events, and detaches. The process has to go on. */
static void Test_Detach(BOOL CloseHandles, int Events)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 50];
    STARTUPINFOW Startup = { sizeof(Startup) };
    PROCESS_INFORMATION Info;
    HANDLE hProcess = NULL, hThread = NULL;
    DEBUG_EVENT Event;
    BOOL Ret, Debugged = FALSE;
    int i;

    GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    _snwprintf(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" DebugActiveProcessStop child", Path);
    Ret = CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &Startup, &Info);
    ok(Ret, "CreateProcess failed: %lu\n", GetLastError());
    if (!Ret)
        return;
    Sleep(500);

    Ret = DebugActiveProcess(Info.dwProcessId);
    ok(Ret, "DebugActiveProcess failed: %lu\n", GetLastError());
    for (i = 0; Ret && (i < Events); i++)
    {
        if (!WaitForDebugEvent(&Event, 5000))
        {
            ok(i > 1, "No event %d: %lu\n", i, GetLastError());
            break;
        }
        if (Event.dwDebugEventCode == CREATE_PROCESS_DEBUG_EVENT)
        {
            hProcess = Event.u.CreateProcessInfo.hProcess;
            hThread = Event.u.CreateProcessInfo.hThread;
            CloseHandle(Event.u.CreateProcessInfo.hFile);
        }
        else if (Event.dwDebugEventCode == LOAD_DLL_DEBUG_EVENT)
        {
            CloseHandle(Event.u.LoadDll.hFile);
        }
        ContinueDebugEvent(Event.dwProcessId, Event.dwThreadId, DBG_CONTINUE);
    }

    /* The system closes these, but there are debuggers that do it themselves */
    if (CloseHandles)
    {
        ok(hProcess && hThread, "No handles\n");
        CloseHandle(hThread);
        CloseHandle(hProcess);
    }

    SetLastError(0xDEAD);
    Ret = DebugActiveProcessStop(Info.dwProcessId);
    ok(Ret, "%d, %d: DebugActiveProcessStop failed: %lu\n", CloseHandles, Events, GetLastError());

    ok(CheckRemoteDebuggerPresent(Info.hProcess, &Debugged), "Error %lu\n", GetLastError());
    ok(!Debugged, "%d, %d: still debugged\n", CloseHandles, Events);
    ok(WaitForSingleObject(Info.hProcess, 300) == WAIT_TIMEOUT, "%d, %d: the process ended\n", CloseHandles, Events);
    if (!CloseHandles && hProcess)
        ok(!GetProcessId(hProcess), "The handle of the event was not closed\n");

    ok(!DebugActiveProcessStop(Info.dwProcessId), "It worked twice\n");

    TerminateProcess(Info.hProcess, 0);
    WaitForSingleObject(Info.hProcess, 5000);
    CloseHandle(Info.hThread);
    CloseHandle(Info.hProcess);
}

START_TEST(DebugActiveProcessStop)
{
    if (wcsstr(GetCommandLineW(), L" child"))
    {
        Sleep(60000);
        return;
    }

    Test_Detach(FALSE, 0);
    Test_Detach(FALSE, 1);
    Test_Detach(FALSE, 1000);
    Test_Detach(TRUE, 1);
    Test_Detach(TRUE, 1000);
}
