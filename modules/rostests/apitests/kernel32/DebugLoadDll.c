/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a debugger hears of DLLs that are not at their preferred address
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define REPORT_CODE 0xE0525444
#define MAX_BASES 128

static struct
{
    PVOID Base;
    ULONG Loads;
    ULONG Unloads;
} Bases[MAX_BASES];
static ULONG BaseCount;

static
VOID
CountEvent(PVOID Base, BOOL Load)
{
    ULONG i;

    for (i = 0; i < BaseCount; i++)
    {
        if (Bases[i].Base == Base)
            break;
    }
    if (i == MAX_BASES)
        return;
    if (i == BaseCount)
        Bases[BaseCount++].Base = Base;

    if (Load)
        Bases[i].Loads++;
    else
        Bases[i].Unloads++;
}

static
VOID
CheckEvents(const char *Which, ULONG_PTR Base, ULONG Unloads)
{
    ULONG i, FoundLoads = 0, FoundUnloads = 0;

    for (i = 0; i < BaseCount; i++)
    {
        if ((ULONG_PTR)Bases[i].Base == Base)
        {
            FoundLoads = Bases[i].Loads;
            FoundUnloads = Bases[i].Unloads;
        }
    }
    ok(FoundLoads == 1, "%s: %lu load events\n", Which, FoundLoads);
    ok(FoundUnloads == Unloads, "%s: %lu unload events, expected %lu\n", Which, FoundUnloads, Unloads);
}

/* Loads the same DLL twice, the second time its address is taken */
static
VOID
RunChild(VOID)
{
    ULONG_PTR Arguments[3];
    HMODULE First, Second;

    First = LoadLibraryW(L"cabinet.dll");
    if (!First)
        ExitProcess(1);
    FreeLibrary(First);
    if (!VirtualAlloc(First, 1, MEM_RESERVE, PAGE_NOACCESS))
        ExitProcess(2);
    Second = LoadLibraryW(L"cabinet.dll");
    if (!Second)
        ExitProcess(3);

    /* Tell the debugger where it was */
    Arguments[0] = (ULONG_PTR)First;
    Arguments[1] = (ULONG_PTR)Second;
    Arguments[2] = 0;
    RaiseException(REPORT_CODE, 0, 3, Arguments);
    FreeLibrary(Second);
    Arguments[2] = 1;
    RaiseException(REPORT_CODE, 0, 3, Arguments);
    ExitProcess(0);
}

START_TEST(DebugLoadDll)
{
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;
    DEBUG_EVENT Event;
    DWORD Continue, ExitCode = 0xdead;
    ULONG_PTR First, Second;
    ULONG Reports = 0;
    BOOL Success, Running = TRUE;
    char **argv;
    int argc;

    argc = winetest_get_mainargs(&argv);
    if (argc >= 3 && strcmp(argv[2], "child") == 0)
    {
        RunChild();
        return;
    }

    GetModuleFileNameW(NULL, Path, RTL_NUMBER_OF(Path));
    StringCbPrintfW(CommandLine, sizeof(CommandLine), L"\"%s\" DebugLoadDll child", Path);
    Success = CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, DEBUG_ONLY_THIS_PROCESS,
                             NULL, NULL, &StartupInfo, &ProcessInfo);
    ok(Success, "CreateProcessW failed with %lu\n", GetLastError());
    if (!Success)
        return;

    while (Running)
    {
        if (!WaitForDebugEvent(&Event, 20000))
        {
            ok(0, "No debug event, error %lu\n", GetLastError());
            TerminateProcess(ProcessInfo.hProcess, 99);
            break;
        }

        Continue = DBG_CONTINUE;
        switch (Event.dwDebugEventCode)
        {
            case CREATE_PROCESS_DEBUG_EVENT:
                CloseHandle(Event.u.CreateProcessInfo.hFile);
                break;

            case LOAD_DLL_DEBUG_EVENT:
                CountEvent(Event.u.LoadDll.lpBaseOfDll, TRUE);
                CloseHandle(Event.u.LoadDll.hFile);
                break;

            case UNLOAD_DLL_DEBUG_EVENT:
                CountEvent(Event.u.UnloadDll.lpBaseOfDll, FALSE);
                break;

            case EXCEPTION_DEBUG_EVENT:
                if (Event.u.Exception.ExceptionRecord.ExceptionCode == REPORT_CODE)
                {
                    First = Event.u.Exception.ExceptionRecord.ExceptionInformation[0];
                    Second = Event.u.Exception.ExceptionRecord.ExceptionInformation[1];
                    ok(First != Second, "The DLL did not move from %p\n", (PVOID)First);
                    CheckEvents("At its address", First, 1);
                    CheckEvents("Moved", Second,
                                (ULONG)Event.u.Exception.ExceptionRecord.ExceptionInformation[2]);
                    Reports++;
                }
                else if (Event.u.Exception.ExceptionRecord.ExceptionCode != EXCEPTION_BREAKPOINT &&
                         Event.u.Exception.ExceptionRecord.ExceptionCode != 0x4000001F /* STATUS_WX86_BREAKPOINT */)
                {
                    Continue = DBG_EXCEPTION_NOT_HANDLED;
                }
                break;

            case EXIT_PROCESS_DEBUG_EVENT:
                ExitCode = Event.u.ExitProcess.dwExitCode;
                Running = FALSE;
                break;
        }
        ContinueDebugEvent(Event.dwProcessId, Event.dwThreadId, Continue);
    }

    ok(ExitCode == 0, "The child ended with %lu\n", ExitCode);
    ok(Reports == 2, "%lu reports\n", Reports);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
}
