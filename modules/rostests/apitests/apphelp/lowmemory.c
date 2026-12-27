/*
 * PROJECT:     apphelp_apitest
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for loading apphelp.dll when no memory is left
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <stdio.h>
#include <windows.h>
#include <wine/test.h>

#define MAX_PAGES 1024

static void LowMemoryChild(void)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits = { { { { 0 } } } };
    HMODULE hModule;
    HANDLE hJob;
    PUCHAR Memory;
    ULONG i;

    ok(GetModuleHandleW(L"apphelp.dll") == NULL, "apphelp.dll is loaded already\n");

    Memory = VirtualAlloc(NULL, MAX_PAGES * 4096, MEM_RESERVE, PAGE_READWRITE);
    ok(Memory != NULL, "VirtualAlloc failed with %lu\n", GetLastError());

    hJob = CreateJobObjectW(NULL, NULL);
    ok(AssignProcessToJobObject(hJob, GetCurrentProcess()), "Assign failed with %lu\n", GetLastError());
    ok(QueryInformationJobObject(hJob, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits), NULL),
       "Query failed with %lu\n", GetLastError());
    Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    Limits.ProcessMemoryLimit = Limits.PeakProcessMemoryUsed + 64 * 4096;
    ok(SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits)),
       "Set failed with %lu\n", GetLastError());

    /* Leave some pages for the loader, but not enough for the heap of apphelp.dll */
    for (i = 0; i < MAX_PAGES; ++i)
    {
        if (!VirtualAlloc(Memory + i * 4096, 4096, MEM_COMMIT, PAGE_READWRITE))
            break;
    }
    ok(i > 12 && i < MAX_PAGES, "Got %lu pages\n", i);
    VirtualFree(Memory, 12 * 4096, MEM_DECOMMIT);

    hModule = LoadLibraryW(L"apphelp.dll");
    ok(hModule == NULL, "apphelp.dll was loaded without its heap\n");

    VirtualFree(Memory, MAX_PAGES * 4096, MEM_DECOMMIT);
    hModule = LoadLibraryW(L"apphelp.dll");
    ok(hModule != NULL, "LoadLibrary failed with %lu\n", GetLastError());
}

START_TEST(lowmemory)
{
    STARTUPINFOA StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;
    CHAR CommandLine[MAX_PATH + 32];
    char **argv;

    if (winetest_get_mainargs(&argv) > 2)
    {
        LowMemoryChild();
        return;
    }

    /* This process may have used apphelp.dll already */
    sprintf(CommandLine, "\"%s\" lowmemory child", argv[0]);
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        ok(FALSE, "CreateProcess failed with %lu\n", GetLastError());
        return;
    }
    wait_child_process(ProcessInfo.hProcess);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
}
