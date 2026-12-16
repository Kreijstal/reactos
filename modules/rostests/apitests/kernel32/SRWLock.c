/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for SRW locks
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

/* Declared here so the test also builds for the NT 5 targets */
typedef struct _TEST_SRWLOCK
{
    PVOID Ptr;
} TEST_SRWLOCK;

typedef VOID (WINAPI *FN_SRWLockFunction)(TEST_SRWLOCK *);
typedef BOOLEAN (WINAPI *FN_SRWLockTryFunction)(TEST_SRWLOCK *);

static FN_SRWLockFunction pAcquireSRWLockExclusive;
static FN_SRWLockFunction pReleaseSRWLockExclusive;
static FN_SRWLockFunction pAcquireSRWLockShared;
static FN_SRWLockFunction pReleaseSRWLockShared;
static FN_SRWLockTryFunction pTryAcquireSRWLockExclusive;
static FN_SRWLockTryFunction pTryAcquireSRWLockShared;

static void Test_TryAcquireShared(void)
{
    TEST_SRWLOCK Lock = { NULL };

    if (!pTryAcquireSRWLockShared || !pTryAcquireSRWLockExclusive)
    {
        skip("TryAcquireSRWLock* are not available\n");
        return;
    }

    /* Free: taken shared, twice, and given back */
    ok(pTryAcquireSRWLockShared(&Lock), "TryAcquireSRWLockShared failed on a free lock\n");
    ok(pTryAcquireSRWLockShared(&Lock), "TryAcquireSRWLockShared failed on a shared lock\n");
    ok(!pTryAcquireSRWLockExclusive(&Lock), "TryAcquireSRWLockExclusive succeeded on a shared lock\n");
    pReleaseSRWLockShared(&Lock);
    ok(!pTryAcquireSRWLockExclusive(&Lock), "TryAcquireSRWLockExclusive succeeded on a shared lock\n");
    pReleaseSRWLockShared(&Lock);
    ok(Lock.Ptr == NULL, "Lock is %p after the last shared release\n", Lock.Ptr);
    ok(pTryAcquireSRWLockExclusive(&Lock), "TryAcquireSRWLockExclusive failed on a free lock\n");

    /* Owned exclusively: no shared owner may join */
    ok(!pTryAcquireSRWLockShared(&Lock), "TryAcquireSRWLockShared succeeded on an exclusive lock\n");
    pReleaseSRWLockExclusive(&Lock);
    ok(Lock.Ptr == NULL, "Lock is %p after the exclusive release\n", Lock.Ptr);

    /* Mixed with the blocking acquire */
    pAcquireSRWLockShared(&Lock);
    ok(pTryAcquireSRWLockShared(&Lock), "TryAcquireSRWLockShared failed on a shared lock\n");
    pReleaseSRWLockShared(&Lock);
    pReleaseSRWLockShared(&Lock);
    ok(Lock.Ptr == NULL, "Lock is %p after the last shared release\n", Lock.Ptr);
}

/*
 * ExitProcess terminates every other thread before it runs the
 * DLL_PROCESS_DETACH notifications. The children below act from the
 * executable's TLS callback, which LdrShutdownProcess calls with
 * DLL_PROCESS_DETACH after the other threads are gone:
 *
 * "release": a thread died queued on an SRW lock the main thread holds. The
 * release hands the lock to that thread and has to return, although nobody is
 * left to take it.
 *
 * "acquire": a thread died owning an SRW lock. Waiting for it could never end,
 * so Windows terminates the process instead (STATUS_THREAD_IS_TERMINATING)
 * when a contended SRW acquire would wait during process shutdown.
 */
#define CHILD_NONE    0
#define CHILD_RELEASE 1
#define CHILD_ACQUIRE 2

static volatile LONG ChildMode;
static HANDLE ReachedEvent;
static HANDLE ReturnedEvent;
static TEST_SRWLOCK ExitLock;
static volatile LONG HelperRunning;

static VOID NTAPI SRWLockTlsCallback(PVOID Module, DWORD Reason, PVOID Reserved)
{
    UNREFERENCED_PARAMETER(Module);
    UNREFERENCED_PARAMETER(Reserved);

    if (Reason != DLL_PROCESS_DETACH || ChildMode == CHILD_NONE)
        return;

    SetEvent(ReachedEvent);
    if (ChildMode == CHILD_RELEASE)
        pReleaseSRWLockExclusive(&ExitLock);
    else
        pAcquireSRWLockExclusive(&ExitLock);
    SetEvent(ReturnedEvent);
}

#ifdef _MSC_VER
#ifdef _M_IX86
#pragma comment(linker, "/INCLUDE:__tls_used")
#else
#pragma comment(linker, "/INCLUDE:_tls_used")
#endif
#pragma section(".CRT$XLB", long, read)
__declspec(allocate(".CRT$XLB"))
#else
__attribute__((section(".CRT$XLB"), used))
#endif
PIMAGE_TLS_CALLBACK SRWLockTlsCallbackEntry = SRWLockTlsCallback;

static DWORD WINAPI WaiterThread(PVOID Param)
{
    UNREFERENCED_PARAMETER(Param);

    InterlockedExchange(&HelperRunning, 1);
    pAcquireSRWLockExclusive(&ExitLock);
    for (;;)
        Sleep(INFINITE);

    return 0;
}

static DWORD WINAPI OwnerThread(PVOID Param)
{
    UNREFERENCED_PARAMETER(Param);

    pAcquireSRWLockExclusive(&ExitLock);
    InterlockedExchange(&HelperRunning, 1);
    for (;;)
        Sleep(INFINITE);

    return 0;
}

static void Child(const char *Mode, const char *ReachedName, const char *ReturnedName)
{
    LONG Mine = !strcmp(Mode, "release") ? CHILD_RELEASE : CHILD_ACQUIRE;

    ReachedEvent = OpenEventA(EVENT_MODIFY_STATE, FALSE, ReachedName);
    ReturnedEvent = OpenEventA(EVENT_MODIFY_STATE, FALSE, ReturnedName);
    if (!ReachedEvent || !ReturnedEvent)
        ExitProcess(2);

    ExitLock.Ptr = NULL;

    if (Mine == CHILD_RELEASE)
    {
        pAcquireSRWLockExclusive(&ExitLock);
        if (!CreateThread(NULL, 0, WaiterThread, NULL, 0, NULL))
            ExitProcess(3);
    }
    else
    {
        if (!CreateThread(NULL, 0, OwnerThread, NULL, 0, NULL))
            ExitProcess(3);
    }

    while (!HelperRunning)
        Sleep(1);

    /* Let the waiter stop spinning and block, or the owner settle */
    Sleep(500);

    InterlockedExchange(&ChildMode, Mine);
    ExitProcess(0);
}

static void RunChild(const char *Mode, BOOL ExpectReturn)
{
    WCHAR FileName[MAX_PATH];
    WCHAR CommandLine[MAX_PATH + 160];
    CHAR ReachedName[64], ReturnedName[64];
    STARTUPINFOW StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    HANDLE Reached, Returned;
    DWORD Wait;

    StringCbPrintfA(ReachedName, sizeof(ReachedName), "kernel32_apitest_SRWExit_%s_r_%lu", Mode, GetCurrentProcessId());
    StringCbPrintfA(ReturnedName, sizeof(ReturnedName), "kernel32_apitest_SRWExit_%s_d_%lu", Mode, GetCurrentProcessId());
    Reached = CreateEventA(NULL, TRUE, FALSE, ReachedName);
    Returned = CreateEventA(NULL, TRUE, FALSE, ReturnedName);
    ok(Reached != NULL && Returned != NULL, "CreateEvent failed: %lu\n", GetLastError());
    if (!Reached || !Returned)
        goto Cleanup;

    GetModuleFileNameW(NULL, FileName, _countof(FileName));
    StringCbPrintfW(CommandLine, sizeof(CommandLine), L"\"%ls\" SRWLock %hs %hs %hs",
                    FileName, Mode, ReachedName, ReturnedName);

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (!CreateProcessW(FileName, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
        goto Cleanup;
    }
    CloseHandle(ProcessInfo.hThread);

    Wait = WaitForSingleObject(ProcessInfo.hProcess, 10000);
    ok(Wait == WAIT_OBJECT_0, "%s: the child did not exit (wait %lu)\n", Mode, Wait);
    if (Wait != WAIT_OBJECT_0)
    {
        TerminateProcess(ProcessInfo.hProcess, 1);
        WaitForSingleObject(ProcessInfo.hProcess, 10000);
    }

    ok(WaitForSingleObject(Reached, 0) == WAIT_OBJECT_0, "%s: the TLS callback did not run at process detach\n", Mode);
    if (ExpectReturn)
        ok(WaitForSingleObject(Returned, 0) == WAIT_OBJECT_0, "%s: the SRW call did not return at process detach\n", Mode);
    else
        ok(WaitForSingleObject(Returned, 0) == WAIT_TIMEOUT, "%s: the SRW call returned at process detach\n", Mode);

    CloseHandle(ProcessInfo.hProcess);

Cleanup:
    if (Reached)
        CloseHandle(Reached);
    if (Returned)
        CloseHandle(Returned);
}

START_TEST(SRWLock)
{
    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    char **argv;
    int argc;

    pAcquireSRWLockExclusive = (FN_SRWLockFunction)GetProcAddress(hKernel32, "AcquireSRWLockExclusive");
    pReleaseSRWLockExclusive = (FN_SRWLockFunction)GetProcAddress(hKernel32, "ReleaseSRWLockExclusive");
    pAcquireSRWLockShared = (FN_SRWLockFunction)GetProcAddress(hKernel32, "AcquireSRWLockShared");
    pReleaseSRWLockShared = (FN_SRWLockFunction)GetProcAddress(hKernel32, "ReleaseSRWLockShared");
    pTryAcquireSRWLockExclusive = (FN_SRWLockTryFunction)GetProcAddress(hKernel32, "TryAcquireSRWLockExclusive");
    pTryAcquireSRWLockShared = (FN_SRWLockTryFunction)GetProcAddress(hKernel32, "TryAcquireSRWLockShared");
    if (!pAcquireSRWLockExclusive || !pReleaseSRWLockExclusive ||
        !pAcquireSRWLockShared || !pReleaseSRWLockShared)
    {
        skip("SRW locks are not available\n");
        return;
    }

    argc = winetest_get_mainargs(&argv);
    if (argc >= 5)
    {
        Child(argv[2], argv[3], argv[4]);
        return;
    }

    Test_TryAcquireShared();

    /* Windows 8 and later wake SRW waiters by thread id, which does not wait
       for the waiter; Vista and 7 release it through a keyed event. */
    if (GetNTVersion() >= _WIN32_WINNT_WIN8)
        RunChild("release", TRUE);
    else
        skip("SRW locks wake through a keyed event before Windows 8\n");

    /* Seen in the Windows 8.1 and 10 ntdll */
    if (GetNTVersion() >= _WIN32_WINNT_WINBLUE)
        RunChild("acquire", FALSE);
    else
        skip("Contended SRW acquires at process shutdown are not checked before Windows 8.1\n");
}
