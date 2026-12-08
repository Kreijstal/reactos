/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     DLLs that want the same base: relocated once, shared
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * reloc_a.dll and reloc_b.dll are linked at the same base. Loaded together,
 * one of them moves; its pointers must follow. Like Windows (with ASLR), the
 * moved image keeps the base it got in another process that loads it alone.
 */

#include "precomp.h"

typedef BOOL (WINAPI *PRELOC_CHECK)(VOID);

static BOOL CheckModule(HMODULE Module)
{
    PRELOC_CHECK Check = (PRELOC_CHECK)GetProcAddress(Module, "RelocCheck");

    return Check && Check();
}

static int Child(PCSTR Expected)
{
    HMODULE B = LoadLibraryW(L"reloc_b.dll");
    ULONGLONG ExpectedBase = _strtoui64(Expected, NULL, 16);

    if (!B)
        return 2;
    if (!CheckModule(B))
        return 3;
    if ((ULONG_PTR)B != ExpectedBase)
        return 4;
    return 0;
}

START_TEST(SharedRelocation)
{
    HMODULE A, B;
    CHAR Value[32];
    WCHAR Path[MAX_PATH], CommandLine[MAX_PATH + 32];
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;
    DWORD ExitCode = 0xdead;

    if (GetEnvironmentVariableA("SHARED_RELOC_BASE", Value, sizeof(Value)))
    {
        /* We are the child: report through the exit code */
        ExitProcess(Child(Value));
    }

    A = LoadLibraryW(L"reloc_a.dll");
    B = LoadLibraryW(L"reloc_b.dll");
    ok(A != NULL && B != NULL, "LoadLibrary failed: %p %p, %lu\n", A, B, GetLastError());
    if (!A || !B)
        return;

    /* They cannot both have their base; both must work */
    ok(A != B, "Same base %p\n", A);
    ok(CheckModule(A), "reloc_a.dll points to the wrong place\n");
    ok(CheckModule(B), "reloc_b.dll points to the wrong place\n");
    trace("reloc_a.dll at %p, reloc_b.dll at %p\n", A, B);

    /* Another process loading only the moved one gets it where we have it */
    sprintf(Value, "%Ix", (ULONG_PTR)B);
    SetEnvironmentVariableA("SHARED_RELOC_BASE", Value);
    GetModuleFileNameW(NULL, Path, MAX_PATH);
    _snwprintf(CommandLine, RTL_NUMBER_OF(CommandLine), L"\"%s\" SharedRelocation", Path);
    if (CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        WaitForSingleObject(ProcessInfo.hProcess, 60000);
        GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode);
        CloseHandle(ProcessInfo.hThread);
        CloseHandle(ProcessInfo.hProcess);
    }
    SetEnvironmentVariableA("SHARED_RELOC_BASE", NULL);
    ok(ExitCode == 0, "Child: %lu (2: no DLL, 3: wrong pointers, 4: another base)\n", ExitCode);

    FreeLibrary(B);
    FreeLibrary(A);
}
