/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a system call returns with a usable stack segment
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

/*
 * The SYSRET instruction of AMD processors does not load the attributes of SS.
 * If the kernel leaves a NULL segment there, 64-bit code does not notice, but
 * 32-bit code gets a stack fault, which is reported as an access violation at
 * the address -1. It takes a thread in a system call that continues on a
 * processor which was interrupted in user mode before. The test only finds
 * something as a 32-bit program on such a processor.
 */

#define TEST_TIME 3000
#define MAX_FAULTS 100

static volatile LONG s_Faults, s_Others;
static volatile BOOL s_Stop;

static LONG CALLBACK VectoredHandler(PEXCEPTION_POINTERS Info)
{
    PEXCEPTION_RECORD Record = Info->ExceptionRecord;

    if (Record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        Record->NumberParameters >= 2 &&
        Record->ExceptionInformation[1] == (ULONG_PTR)-1)
    {
        /* Try again, but do not fault forever if the segment stays unusable */
        if (InterlockedIncrement(&s_Faults) >= MAX_FAULTS)
        {
            s_Stop = TRUE;
            TerminateProcess(GetCurrentProcess(), EXCEPTION_ACCESS_VIOLATION);
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    InterlockedIncrement(&s_Others);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Gets interrupted in user mode */
static DWORD WINAPI BusyThread(PVOID Param)
{
    volatile LONG *Counter = Param;
    ULONG Start = GetTickCount();

    /* The time limit is for the case that nobody can set s_Stop any more */
    while (!s_Stop && GetTickCount() - Start < 2 * TEST_TIME)
        ++*Counter;
    return 0;
}

/* Continues in system calls */
static DWORD WINAPI WaitThread(PVOID Param)
{
    volatile LONG *Counter = Param;
    ULONG Start = GetTickCount();

    while (!s_Stop && GetTickCount() - Start < 2 * TEST_TIME)
    {
        Sleep(1);
        SwitchToThread();
        InterlockedIncrement(Counter);
    }
    return 0;
}

START_TEST(SyscallStackSegment)
{
    HANDLE Threads[MAXIMUM_WAIT_OBJECTS];
    volatile LONG Busy = 0, Waits = 0;
    SYSTEM_INFO SystemInfo;
    ULONG i, Count;
    PVOID Handler;
    DWORD Ret;

    GetSystemInfo(&SystemInfo);
    Count = min(SystemInfo.dwNumberOfProcessors * 3, MAXIMUM_WAIT_OBJECTS);

    Handler = AddVectoredExceptionHandler(TRUE, VectoredHandler);
    ok(Handler != NULL, "No handler, error %lu\n", GetLastError());

    for (i = 0; i < Count; i++)
    {
        /* One busy thread for two that wait */
        BOOL IsBusy = (i % 3) == 0;

        Threads[i] = CreateThread(NULL, 0, IsBusy ? BusyThread : WaitThread,
                                  (PVOID)(IsBusy ? &Busy : &Waits), 0, NULL);
        ok(Threads[i] != NULL, "No thread %lu, error %lu\n", i, GetLastError());
        if (!Threads[i])
        {
            Count = i;
            break;
        }
        /* Leave the processors to the rest of the system */
        SetThreadPriority(Threads[i], THREAD_PRIORITY_LOWEST);
    }

    Sleep(TEST_TIME);
    s_Stop = TRUE;
    Ret = WaitForMultipleObjects(Count, Threads, TRUE, 30000);
    ok(Ret < Count, "The threads did not end: %lu, error %lu\n", Ret, GetLastError());
    for (i = 0; i < Count; i++)
        CloseHandle(Threads[i]);
    RemoveVectoredExceptionHandler(Handler);

    trace("%lu threads, %ld waits\n", Count, Waits);
    ok(Waits > 0, "No system calls\n");
    ok(s_Faults == 0, "%ld stack faults\n", s_Faults);
    ok(s_Others == 0, "%ld other exceptions\n", s_Others);
}
