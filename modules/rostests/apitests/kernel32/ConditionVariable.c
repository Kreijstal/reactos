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

START_TEST(ConditionVariable)
{
    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");

    pSleepConditionVariableCS = (FN_SleepConditionVariableCS)GetProcAddress(hKernel32, "SleepConditionVariableCS");
    pWakeConditionVariable = (FN_WakeConditionVariable)GetProcAddress(hKernel32, "WakeConditionVariable");
    if (!pSleepConditionVariableCS || !pWakeConditionVariable)
    {
        skip("Condition variables are not available\n");
        return;
    }

    Test_WakeWhileGoingToSleep();
}
