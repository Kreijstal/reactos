/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Threads of the same priority share a processor in turns, and a
 *              suspended thread's context is read without waiting for them
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Two threads that never wait, on one processor, must take turns: Windows
 * switches every quantum, 2 clock ticks on a client and 12 on a server. And a
 * thread in a short timed wait must not keep a debugger or profiler that
 * reads its context waiting much longer than that while the processors are
 * busy.
 */

#include "precomp.h"

static volatile LONG Stop, Owner;
static volatile LONG Turns;
static volatile LONGLONG LastTurn, LongestTurn;

static LONGLONG Now(void)
{
    LARGE_INTEGER Time;
    QueryPerformanceCounter(&Time);
    return Time.QuadPart;
}

static DWORD WINAPI Spinner(PVOID Parameter)
{
    LONG Me = (LONG)(ULONG_PTR)Parameter;
    LONGLONG Time;

    while (!Stop)
    {
        if (Owner != Me)
        {
            Time = Now();
            Owner = Me;
            if (LastTurn && (Time - LastTurn > LongestTurn))
                LongestTurn = Time - LastTurn;
            LastTurn = Time;
            Turns++;
        }
    }
    return 0;
}

static DWORD WINAPI TimedWaiter(PVOID Parameter)
{
    HANDLE Event = CreateEventW(NULL, FALSE, FALSE, NULL);
    while (!Stop)
        WaitForSingleObject(Event, 1);
    CloseHandle(Event);
    return 0;
}

static void Test_Turns(LARGE_INTEGER Frequency)
{
    HANDLE Threads[2];
    DWORD_PTR Mask = 1;
    double Longest;

    Stop = 0; Owner = -1; Turns = 0; LastTurn = 0; LongestTurn = 0;
    Threads[0] = CreateThread(NULL, 0, Spinner, (PVOID)0, CREATE_SUSPENDED, NULL);
    Threads[1] = CreateThread(NULL, 0, Spinner, (PVOID)1, CREATE_SUSPENDED, NULL);
    SetThreadAffinityMask(Threads[0], Mask);
    SetThreadAffinityMask(Threads[1], Mask);
    ResumeThread(Threads[0]);
    ResumeThread(Threads[1]);

    Sleep(3000);
    Stop = 1;
    WaitForMultipleObjects(2, Threads, TRUE, 10000);
    CloseHandle(Threads[0]);
    CloseHandle(Threads[1]);

    Longest = LongestTurn * 1000.0 / Frequency.QuadPart;
    ok(Turns >= 8, "The threads took only %ld turns in 3 s\n", Turns);
    ok(Longest < 400, "A thread kept the processor for %.0f ms\n", Longest);
    trace("%ld turns, longest %.1f ms\n", Turns, Longest);
}

static void Test_ContextLatency(LARGE_INTEGER Frequency, ULONG Processors)
{
    HANDLE Spinners[2], Waiter;
    ULONG i, Count = 0;
    LONGLONG Start, Before, Longest = 0;
    CONTEXT Context;

    /* Keep two processors busy, as at least one is in this test */
    Stop = 0; Owner = -1;
    for (i = 0; i < 2; i++)
    {
        Spinners[i] = CreateThread(NULL, 0, Spinner, (PVOID)(ULONG_PTR)i, CREATE_SUSPENDED, NULL);
        SetThreadAffinityMask(Spinners[i], (DWORD_PTR)1 << (i % Processors));
        ResumeThread(Spinners[i]);
    }
    Waiter = CreateThread(NULL, 0, TimedWaiter, NULL, 0, NULL);
    Sleep(100);

    Start = Now();
    while ((Now() - Start) < 3 * Frequency.QuadPart && Count < 1000)
    {
        Before = Now();
        SuspendThread(Waiter);
        Context.ContextFlags = CONTEXT_CONTROL;
        ok(GetThreadContext(Waiter, &Context), "GetThreadContext failed: %lu\n", GetLastError());
        ResumeThread(Waiter);
        if (Now() - Before > Longest)
            Longest = Now() - Before;
        Count++;
    }

    Stop = 1;
    WaitForMultipleObjects(2, Spinners, TRUE, 10000);
    WaitForSingleObject(Waiter, 10000);
    CloseHandle(Spinners[0]);
    CloseHandle(Spinners[1]);
    CloseHandle(Waiter);

    ok(Count >= 12, "Only %lu suspend and context reads in 3 s\n", Count);
    ok(Longest * 1000.0 / Frequency.QuadPart < 400, "Reading the context took %.0f ms\n",
       Longest * 1000.0 / Frequency.QuadPart);
    trace("%lu reads, longest %.1f ms\n", Count, Longest * 1000.0 / Frequency.QuadPart);
}

START_TEST(TimeSlice)
{
    LARGE_INTEGER Frequency;
    SYSTEM_INFO Info;
    DWORD_PTR ProcessMask, SystemMask;

    QueryPerformanceFrequency(&Frequency);
    GetSystemInfo(&Info);

    /* At most two processors, so that the busy threads fill them */
    GetProcessAffinityMask(GetCurrentProcess(), &ProcessMask, &SystemMask);
    SetProcessAffinityMask(GetCurrentProcess(), ProcessMask & 3);

    Test_Turns(Frequency);
    Test_ContextLatency(Frequency, min(Info.dwNumberOfProcessors, 2));

    SetProcessAffinityMask(GetCurrentProcess(), ProcessMask);
}
