/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for condition variable wakeups
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

/* Declared here so the test also builds for the NT 5 targets */
typedef struct _TEST_CONDITION_VARIABLE
{
    PVOID Ptr;
} TEST_CONDITION_VARIABLE;

typedef BOOL (WINAPI *FN_SleepConditionVariableCS)(TEST_CONDITION_VARIABLE *, PCRITICAL_SECTION, DWORD);
typedef VOID (WINAPI *FN_WakeConditionVariable)(TEST_CONDITION_VARIABLE *);

static FN_SleepConditionVariableCS pSleepConditionVariableCS;
static FN_WakeConditionVariable pWakeConditionVariable;
static FN_WakeConditionVariable pWakeAllConditionVariable;

#define ROUNDS 200

static CRITICAL_SECTION Cs;
static TEST_CONDITION_VARIABLE Cv;
static volatile LONG SleeperReady;
static volatile LONG WakeSent;
static volatile LONG LostWakeups;

/*
 * The sleeper leaves the critical section inside SleepConditionVariableCS
 * before it waits; the waker enters it right then and wakes it. A wakeup
 * sent in that window must not be lost: the sleeper has to return before
 * its timeout.
 */
static DWORD WINAPI SleeperThread(PVOID Param)
{
    ULONG i;

    UNREFERENCED_PARAMETER(Param);

    for (i = 0; i < ROUNDS; i++)
    {
        BOOL Ret;

        EnterCriticalSection(&Cs);
        InterlockedExchange(&SleeperReady, 1);
        while (!WakeSent)
        {
            Ret = pSleepConditionVariableCS(&Cv, &Cs, 1000);

            /* A timeout although the wakeup was sent while we were
               going to sleep */
            if (!Ret && WakeSent)
                InterlockedIncrement(&LostWakeups);
        }
        WakeSent = 0;
        LeaveCriticalSection(&Cs);

        /* Wait until the waker is done with this round */
        while (SleeperReady)
            YieldProcessor();
    }

    return 0;
}

static void Test_WakeWhileGoingToSleep(void)
{
    HANDLE Thread;
    ULONG i;

    InitializeCriticalSection(&Cs);
    Cv.Ptr = NULL;

    Thread = CreateThread(NULL, 0, SleeperThread, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!Thread)
        return;

    for (i = 0; i < ROUNDS; i++)
    {
        while (!SleeperReady)
            YieldProcessor();

        /* The sleeper released the critical section, so it is on its way
           to the wait, or already in it */
        EnterCriticalSection(&Cs);
        WakeSent = 1;
        pWakeConditionVariable(&Cv);
        LeaveCriticalSection(&Cs);

        /* Let the sleeper take the critical section back first */
        EnterCriticalSection(&Cs);
        while (WakeSent)
        {
            LeaveCriticalSection(&Cs);
            Sleep(0);
            EnterCriticalSection(&Cs);
        }
        LeaveCriticalSection(&Cs);
        InterlockedExchange(&SleeperReady, 0);
    }

    ok(WaitForSingleObject(Thread, 60000) == WAIT_OBJECT_0, "Sleeper thread did not finish\n");
    CloseHandle(Thread);

    ok(LostWakeups == 0, "%ld of %u wakeups were lost (the sleeper timed out)\n", LostWakeups, ROUNDS);
    DeleteCriticalSection(&Cs);
}

/*
 * ExitProcess terminates every other thread before it runs the
 * DLL_PROCESS_DETACH notifications. A thread that was sleeping on a condition
 * variable dies with its wait still queued, and a detach routine that then
 * wakes that condition variable (Mesa's util_queue does at exit) must return:
 * there is nobody left to wake, but that is no reason to wait for anybody.
 * The child wakes from the executable's TLS callback, which LdrShutdownProcess
 * calls with DLL_PROCESS_DETACH after the other threads are gone.
 */
static volatile LONG ExitWakeArmed;
static HANDLE ExitWakeDoneEvent;
static CRITICAL_SECTION ExitCs;
static TEST_CONDITION_VARIABLE ExitCv;
static volatile LONG ExitSleeperQueued;

static VOID NTAPI ExitWakeTlsCallback(PVOID Module, DWORD Reason, PVOID Reserved)
{
    UNREFERENCED_PARAMETER(Module);
    UNREFERENCED_PARAMETER(Reserved);

    if (Reason != DLL_PROCESS_DETACH || !ExitWakeArmed)
        return;

    pWakeAllConditionVariable(&ExitCv);
    SetEvent(ExitWakeDoneEvent);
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
PIMAGE_TLS_CALLBACK ConditionVariableTlsCallback = ExitWakeTlsCallback;

static DWORD WINAPI ExitSleeperThread(PVOID Param)
{
    UNREFERENCED_PARAMETER(Param);

    EnterCriticalSection(&ExitCs);
    InterlockedExchange(&ExitSleeperQueued, 1);
    for (;;)
        pSleepConditionVariableCS(&ExitCv, &ExitCs, INFINITE);

    return 0;
}

static void ExitWakeChild(const char *EventName)
{
    HANDLE Thread;

    ExitWakeDoneEvent = OpenEventA(EVENT_MODIFY_STATE, FALSE, EventName);
    if (!ExitWakeDoneEvent)
        ExitProcess(2);

    InitializeCriticalSection(&ExitCs);
    ExitCv.Ptr = NULL;

    Thread = CreateThread(NULL, 0, ExitSleeperThread, NULL, 0, NULL);
    if (!Thread)
        ExitProcess(3);

    while (!ExitSleeperQueued)
        Sleep(1);

    /* The critical section is free again only once the sleeper has queued
       itself on the condition variable and left it */
    EnterCriticalSection(&ExitCs);
    LeaveCriticalSection(&ExitCs);
    Sleep(100);

    InterlockedExchange(&ExitWakeArmed, 1);
    ExitProcess(0);
}

static void Test_WakeAtProcessDetach(void)
{
    WCHAR FileName[MAX_PATH];
    WCHAR CommandLine[MAX_PATH + 128];
    CHAR EventName[64];
    STARTUPINFOW StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    HANDLE DoneEvent;
    DWORD Wait, ExitCode;

    StringCbPrintfA(EventName, sizeof(EventName), "kernel32_apitest_CondVarExit_%lu", GetCurrentProcessId());
    DoneEvent = CreateEventA(NULL, TRUE, FALSE, EventName);
    ok(DoneEvent != NULL, "CreateEvent failed: %lu\n", GetLastError());
    if (!DoneEvent)
        return;

    GetModuleFileNameW(NULL, FileName, _countof(FileName));
    StringCbPrintfW(CommandLine, sizeof(CommandLine), L"\"%ls\" ConditionVariable exitwake %hs", FileName, EventName);

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (!CreateProcessW(FileName, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        ok(0, "CreateProcess failed: %lu\n", GetLastError());
        CloseHandle(DoneEvent);
        return;
    }
    CloseHandle(ProcessInfo.hThread);

    Wait = WaitForSingleObject(ProcessInfo.hProcess, 10000);
    ok(Wait == WAIT_OBJECT_0, "The child did not exit after waking a condition variable at process detach (wait %lu)\n", Wait);
    if (Wait != WAIT_OBJECT_0)
    {
        TerminateProcess(ProcessInfo.hProcess, 1);
        WaitForSingleObject(ProcessInfo.hProcess, 10000);
    }

    ok(WaitForSingleObject(DoneEvent, 0) == WAIT_OBJECT_0, "WakeAllConditionVariable did not return at process detach\n");
    ok(GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode), "GetExitCodeProcess failed: %lu\n", GetLastError());
    ok(ExitCode == 0, "Child exit code %lu\n", ExitCode);

    CloseHandle(ProcessInfo.hProcess);
    CloseHandle(DoneEvent);
}

START_TEST(ConditionVariable)
{
    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    char **argv;
    int argc;

    pSleepConditionVariableCS = (FN_SleepConditionVariableCS)GetProcAddress(hKernel32, "SleepConditionVariableCS");
    pWakeConditionVariable = (FN_WakeConditionVariable)GetProcAddress(hKernel32, "WakeConditionVariable");
    pWakeAllConditionVariable = (FN_WakeConditionVariable)GetProcAddress(hKernel32, "WakeAllConditionVariable");
    if (!pSleepConditionVariableCS || !pWakeConditionVariable || !pWakeAllConditionVariable)
    {
        skip("Condition variables are not available\n");
        return;
    }

    argc = winetest_get_mainargs(&argv);
    if (argc >= 4 && !strcmp(argv[2], "exitwake"))
    {
        ExitWakeChild(argv[3]);
        return;
    }

    Test_WakeWhileGoingToSleep();

    /* Windows 8 and later wake by thread id, which does not wait for the
       sleeper; Vista and 7 release it through a keyed event. */
    if (GetNTVersion() >= _WIN32_WINNT_WIN8)
        Test_WakeAtProcessDetach();
    else
        skip("Condition variables wake through a keyed event before Windows 8\n");
}
