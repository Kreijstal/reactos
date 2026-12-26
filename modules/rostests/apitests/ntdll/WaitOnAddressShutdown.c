/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Test for RtlWaitOnAddress and RtlWakeAddress* during process shutdown
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

/*
 * ExitProcess ends all other threads first, also those that wait on an address,
 * and then runs the callbacks and the DLL entry points. These may still wake
 * the threads that waited.
 */

#define WAITERS     16
#define EXIT_GOOD   0x1234
#define EXIT_TIMED  0x1235

static NTSTATUS (NTAPI *pRtlWaitOnAddress)(volatile VOID *, PVOID, SIZE_T, PLARGE_INTEGER);
static VOID (NTAPI *pRtlWakeAddressAll)(PVOID);
static VOID (NTAPI *pRtlWakeAddressSingle)(PVOID);
static DWORD (WINAPI *pFlsAlloc)(PFLS_CALLBACK_FUNCTION);
static BOOL (WINAPI *pFlsSetValue)(DWORD, PVOID);

static volatile LONG Values[WAITERS];
static volatile LONG WaitingThreads;

static
DWORD
WINAPI
WaitThread(
    _In_ PVOID Parameter)
{
    LONG Zero = 0;

    InterlockedIncrement(&WaitingThreads);
    for (;;)
        pRtlWaitOnAddress((PVOID)Parameter, &Zero, sizeof(Zero), NULL);
    return 0;
}

static
VOID
WINAPI
ShutdownCallback(
    _In_ PVOID Data)
{
    LARGE_INTEGER Timeout;
    LONG Zero = 0;
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < WAITERS; i++)
    {
        pRtlWakeAddressSingle((PVOID)&Values[i]);
        pRtlWakeAddressAll((PVOID)&Values[i]);
    }

    /* This does not wait for ever, either */
    Timeout.QuadPart = -10 * 1000 * 10;
    Status = pRtlWaitOnAddress(&Values[0], &Zero, sizeof(Zero), &Timeout);
    TerminateProcess(GetCurrentProcess(), (Status == STATUS_TIMEOUT) ? EXIT_GOOD : EXIT_TIMED);
}

static
VOID
RunChild(VOID)
{
    HANDLE Thread;
    ULONG i;

    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    for (i = 0; i < WAITERS; i++)
    {
        Thread = CreateThread(NULL, 0, WaitThread, (PVOID)&Values[i], 0, NULL);
        if (Thread == NULL)
            ExitProcess(1);
        CloseHandle(Thread);
    }
    while (WaitingThreads < WAITERS)
        Sleep(10);
    Sleep(200);

    if (!pFlsSetValue(pFlsAlloc(ShutdownCallback), (PVOID)1))
        ExitProcess(2);
    ExitProcess(3);
}

START_TEST(WaitOnAddressShutdown)
{
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    HMODULE Kernel32 = GetModuleHandleW(L"kernel32.dll");
    PROCESS_INFORMATION ProcessInfo;
    STARTUPINFOA StartupInfo = { sizeof(StartupInfo) };
    CHAR CommandLine[MAX_PATH + 40];
    DWORD Wait, ExitCode;
    char **Arguments;

    pRtlWaitOnAddress = (PVOID)GetProcAddress(Ntdll, "RtlWaitOnAddress");
    pRtlWakeAddressAll = (PVOID)GetProcAddress(Ntdll, "RtlWakeAddressAll");
    pRtlWakeAddressSingle = (PVOID)GetProcAddress(Ntdll, "RtlWakeAddressSingle");
    pFlsAlloc = (PVOID)GetProcAddress(Kernel32, "FlsAlloc");
    pFlsSetValue = (PVOID)GetProcAddress(Kernel32, "FlsSetValue");
    if (!pRtlWaitOnAddress || !pRtlWakeAddressAll || !pRtlWakeAddressSingle || !pFlsAlloc || !pFlsSetValue)
    {
        skip("No RtlWaitOnAddress or no fiber local storage\n");
        return;
    }

    if (winetest_get_mainargs(&Arguments) >= 3)
    {
        RunChild();
        return;
    }

    StringCbPrintfA(CommandLine, sizeof(CommandLine), "\"%s\" WaitOnAddressShutdown child", Arguments[0]);
    if (!CreateProcessA(NULL, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
        return;
    }
    Wait = WaitForSingleObject(ProcessInfo.hProcess, 15000);
    ok(Wait == WAIT_OBJECT_0, "The process did not end: %lu\n", Wait);
    if (Wait != WAIT_OBJECT_0)
    {
        TerminateProcess(ProcessInfo.hProcess, 0);
        WaitForSingleObject(ProcessInfo.hProcess, 5000);
    }
    ExitCode = 0;
    GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode);
    ok(ExitCode == EXIT_GOOD, "Exit code 0x%lx\n", ExitCode);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
}
