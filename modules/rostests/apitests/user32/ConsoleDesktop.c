/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a console can be created on a desktop while the
 *              only other console there is going away
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#include "precomp.h"
#include <strsafe.h>

/*
 * The console server serves all the console windows of one desktop from one
 * input thread, which goes away with the last console window of its desktop.
 * A process that starts a child with a new console and exits at once (cmd's
 * "start", a launcher) closes the last console of the desktop while the
 * child's console is being created: the child's console must still come up.
 * It used to hang in its console connection for good (ASUS bug 65): the
 * window request was posted to the input thread that was quitting.
 *
 * A desktop of its own makes the parent's console the only one there, and
 * cmd.exe as the child connects to its console about as fast as anything
 * does.  The child is in the job of the parent; the job empties when the
 * child has run.
 *
 * The parent is this test in mode "parent <flags>", which starts
 * "cmd /c exit" with CREATE_NEW_CONSOLE or CREATE_NO_WINDOW and exits, or
 * cmd itself running "start cmd /c exit" (flags 0).
 *
 * The window is a race: on the ASUS it was hit by every such launch from a
 * console-less process (luagent) while no other console was open on the
 * desktop, and not at all while one was.
 */

#define ROUNDS 10

static BOOL
StartProcess(
    _In_ PSTR CommandLine,
    _In_ DWORD CreationFlags,
    _In_opt_ PSTR Desktop,
    _In_opt_ HANDLE Job)
{
    STARTUPINFOA StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;

    StartupInfo.lpDesktop = Desktop;
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE,
                        CreationFlags | (Job ? CREATE_SUSPENDED : 0),
                        NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        return FALSE;
    }
    if (Job)
    {
        ok(AssignProcessToJobObject(Job, ProcessInfo.hProcess),
           "AssignProcessToJobObject failed: %lu\n", GetLastError());
        ResumeThread(ProcessInfo.hThread);
    }
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
    return TRUE;
}

static VOID
TestRounds(
    _In_ PSTR DesktopName,
    _In_ DWORD ChildFlags)
{
    CHAR Path[MAX_PATH], CommandLine[MAX_PATH * 2];
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION Accounting;
    HANDLE Job;
    ULONG Round, Wait, Finished = 0;

    GetModuleFileNameA(NULL, Path, ARRAYSIZE(Path));
    StringCbPrintfA(CommandLine, sizeof(CommandLine), "\"%s\" ConsoleDesktop parent %lu",
                    Path, ChildFlags);
    if (ChildFlags == 0)
    {
        GetSystemDirectoryA(Path, MAX_PATH);
        StringCbPrintfA(CommandLine, sizeof(CommandLine), "%s\\cmd.exe /c start %s\\cmd.exe /c exit",
                        Path, Path);
    }

    for (Round = 0; Round < ROUNDS; Round++)
    {
        Job = CreateJobObjectA(NULL, NULL);
        ok(Job != NULL, "CreateJobObject failed: %lu\n", GetLastError());
        if (!Job)
            return;

        if (!StartProcess(CommandLine, CREATE_NEW_CONSOLE, DesktopName, Job))
        {
            ok(0, "CreateProcess failed: %lu\n", GetLastError());
            CloseHandle(Job);
            return;
        }

        /* Parent and child have both run when the job is empty again */
        for (Wait = 0; Wait < 150; Wait++)
        {
            if (!QueryInformationJobObject(Job, JobObjectBasicAccountingInformation,
                                           &Accounting, sizeof(Accounting), NULL))
            {
                ok(0, "QueryInformationJobObject failed: %lu\n", GetLastError());
                break;
            }
            if (Accounting.TotalProcesses >= 2 && Accounting.ActiveProcesses == 0)
                break;
            Sleep(100);
        }
        ok(Accounting.TotalProcesses == 2 && Accounting.ActiveProcesses == 0,
           "round %lu, flags 0x%lx: %lu of %lu processes still running\n",
           Round, ChildFlags, Accounting.ActiveProcesses, Accounting.TotalProcesses);
        if (Accounting.TotalProcesses == 2 && Accounting.ActiveProcesses == 0)
            Finished++;

        /* A child stuck in its console connection goes with the job */
        TerminateJobObject(Job, 1);
        CloseHandle(Job);
    }
    trace("flags 0x%lx: %lu of %d rounds finished\n", ChildFlags, Finished, ROUNDS);
}

START_TEST(ConsoleDesktop)
{
    PSTR *Argv;
    INT Argc;
    CHAR DesktopName[MAX_PATH], Child[MAX_PATH + 32];
    HDESK Desktop;

    Argc = winetest_get_mainargs(&Argv);
    if (Argc >= 4 && !strcmp(Argv[2], "parent"))
    {
        /* Start the child and leave at once: our console goes while the
         * child's is being created. */
        GetSystemDirectoryA(Child, MAX_PATH);
        StringCbCatA(Child, sizeof(Child), "\\cmd.exe /c exit");
        StartProcess(Child, strtoul(Argv[3], NULL, 10), NULL, NULL);
        ExitProcess(0);
    }

    StringCbPrintfA(DesktopName, sizeof(DesktopName), "ConsoleDesktop%lu", GetCurrentProcessId());
    Desktop = CreateDesktopA(DesktopName, NULL, NULL, 0, GENERIC_ALL, NULL);
    ok(Desktop != NULL, "CreateDesktop failed: %lu\n", GetLastError());
    if (!Desktop)
        return;

    TestRounds(DesktopName, CREATE_NEW_CONSOLE);
    TestRounds(DesktopName, CREATE_NO_WINDOW);
    TestRounds(DesktopName, 0);

    CloseDesktop(Desktop);
}
