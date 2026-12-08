/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     A ready thread must not wait for a busy processor while another
 *              processor it may run on is idle
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Two ways a thread ends up waiting for a busy processor:
 * - it is readied while every processor is busy, and is queued on one of them;
 *   when another processor goes idle afterwards, that one must take it;
 * - it is preempted by a thread that may only run on its processor; it must
 *   move on to an idle processor rather than wait there.
 * Both are measured in milliseconds on Windows: a fraction of one.
 */

#include "precomp.h"

#define ROUNDS 40
#define SLOW_MS 8.0

static LARGE_INTEGER Frequency;
static HANDLE WaiterEvent, WaiterReady, HelperGo, HelperIdle, PreemptGo, PreemptDone;
static volatile LONGLONG IdleAt;
static volatile LONG HelperSpin, Stop;
static double Latency[ROUNDS];

static LONGLONG Now(void)
{
    LARGE_INTEGER Time;
    QueryPerformanceCounter(&Time);
    return Time.QuadPart;
}

static double Milliseconds(LONGLONG Ticks)
{
    return Ticks * 1000.0 / Frequency.QuadPart;
}

static void SpinFor(double Ms)
{
    LONGLONG End = Now() + (LONGLONG)(Frequency.QuadPart * Ms / 1000);
    while (Now() < End)
        YieldProcessor();
}

/* Run on processor 0 for a moment, then allow processors 0 and 1 */
static void StartOnProcessor0(void)
{
    SetThreadAffinityMask(GetCurrentThread(), 1);
    SetThreadAffinityMask(GetCurrentThread(), 3);
}

static DWORD WINAPI Waiter(PVOID Parameter)
{
    ULONG Round = 0;
    LONGLONG At, Woken;

    while (!Stop)
    {
        StartOnProcessor0();
        SetEvent(WaiterReady);
        WaitForSingleObject(WaiterEvent, INFINITE);
        Woken = Now();
        if (Stop || Round >= ROUNDS)
            break;
        At = IdleAt;
        /* No time means it ran before processor 1 went idle */
        Latency[Round++] = At ? Milliseconds(Woken - At) : 0;
    }
    return Round;
}

/* Keeps processor 1 busy until told to block */
static DWORD WINAPI Helper(PVOID Parameter)
{
    SetThreadAffinityMask(GetCurrentThread(), 2);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    for (;;)
    {
        WaitForSingleObject(HelperGo, INFINITE);
        if (Stop)
            break;
        while (HelperSpin)
            YieldProcessor();
        IdleAt = Now();
        /* Block: processor 1 goes idle */
        SetEvent(HelperIdle);
    }
    return 0;
}

static ULONG CountSlow(ULONG Count, double *Max)
{
    ULONG i, Slow = 0;

    *Max = 0;
    for (i = 0; i < Count; i++)
    {
        if (Latency[i] > SLOW_MS)
            Slow++;
        if (Latency[i] > *Max)
            *Max = Latency[i];
    }
    return Slow;
}

static void Test_QueuedWhileBusy(void)
{
    HANDLE WaiterThread, HelperThread;
    ULONG i, Count, Slow;
    DWORD Exit = 0;
    double Max;

    Stop = 0;
    WaiterEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    WaiterReady = CreateEventW(NULL, FALSE, FALSE, NULL);
    HelperGo = CreateEventW(NULL, FALSE, FALSE, NULL);
    HelperIdle = CreateEventW(NULL, FALSE, FALSE, NULL);

    /* This thread and the helper outrank the waiter, so it can not preempt
     * either when it is readied: it has to be queued */
    SetThreadAffinityMask(GetCurrentThread(), 1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    WaiterThread = CreateThread(NULL, 0, Waiter, NULL, 0, NULL);
    HelperThread = CreateThread(NULL, 0, Helper, NULL, 0, NULL);
    ok(WaiterThread && HelperThread, "CreateThread failed: %lu\n", GetLastError());

    for (i = 0; i < ROUNDS; i++)
    {
        WaitForSingleObject(WaiterReady, INFINITE);
        HelperSpin = 1;
        SetEvent(HelperGo);
        SpinFor(10);        /* both processors busy, the waiter blocked */
        IdleAt = 0;
        SetEvent(WaiterEvent);
        HelperSpin = 0;     /* processor 1 goes idle now */
        SpinFor(50);        /* while processor 0 stays busy */
        WaitForSingleObject(HelperIdle, INFINITE);
    }

    Stop = 1;
    SetEvent(WaiterEvent);
    SetEvent(HelperGo);
    WaitForSingleObject(WaiterThread, 5000);
    WaitForSingleObject(HelperThread, 5000);
    GetExitCodeThread(WaiterThread, &Exit);
    Count = Exit;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    SetThreadAffinityMask(GetCurrentThread(), ~(DWORD_PTR)0 >> 1);

    ok(Count == ROUNDS, "Waiter woke %lu times\n", Count);
    Slow = CountSlow(Count, &Max);
    ok(Slow <= Count / 10,
       "Queued thread waited over %.0f ms for the busy processor %lu of %lu times (max %.1f ms)\n",
       SLOW_MS, Slow, Count, Max);
    trace("Queued while busy: %lu of %lu over %.0f ms, max %.2f ms\n", Slow, Count, SLOW_MS, Max);

    CloseHandle(WaiterThread);
    CloseHandle(HelperThread);
    CloseHandle(WaiterEvent);
    CloseHandle(WaiterReady);
    CloseHandle(HelperGo);
    CloseHandle(HelperIdle);
}

/* Runs on processor 0 only, above the spinner */
static DWORD WINAPI Preemptor(PVOID Parameter)
{
    SetThreadAffinityMask(GetCurrentThread(), 1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    for (;;)
    {
        WaitForSingleObject(PreemptGo, INFINITE);
        if (Stop)
            break;
        SpinFor(40);
        SetEvent(PreemptDone);
    }
    return 0;
}

/* Spins on processor 0 and notes how long it was kept off a processor */
static volatile LONG SpinnerRound = -1;
static DWORD WINAPI Spinner(PVOID Parameter)
{
    LONGLONG Last, Time, Gap;
    LONG Round;

    StartOnProcessor0();
    Last = Now();
    while (!Stop)
    {
        Time = Now();
        Gap = Time - Last;
        Last = Time;
        Round = SpinnerRound;
        if (Round >= 0 && Round < ROUNDS && Milliseconds(Gap) > Latency[Round])
            Latency[Round] = Milliseconds(Gap);
    }
    return 0;
}

static void Test_Preempted(void)
{
    HANDLE SpinnerThread, PreemptorThread;
    ULONG i, Slow;
    double Max;

    Stop = 0;
    ZeroMemory(Latency, sizeof(Latency));
    PreemptGo = CreateEventW(NULL, FALSE, FALSE, NULL);
    PreemptDone = CreateEventW(NULL, FALSE, FALSE, NULL);

    /* This thread only signals and waits, from processor 1: otherwise both
     * processors are free to the spinner */
    SetThreadAffinityMask(GetCurrentThread(), 2);
    PreemptorThread = CreateThread(NULL, 0, Preemptor, NULL, 0, NULL);
    SpinnerThread = CreateThread(NULL, 0, Spinner, NULL, 0, NULL);
    ok(SpinnerThread && PreemptorThread, "CreateThread failed: %lu\n", GetLastError());
    Sleep(50);

    for (i = 0; i < ROUNDS; i++)
    {
        /* Put the spinner back on processor 0: it moves away when preempted */
        SuspendThread(SpinnerThread);
        SetThreadAffinityMask(SpinnerThread, 1);
        ResumeThread(SpinnerThread);
        Sleep(5);
        SetThreadAffinityMask(SpinnerThread, 3);
        Sleep(5);

        SpinnerRound = i;
        SetEvent(PreemptGo);
        WaitForSingleObject(PreemptDone, INFINITE);
        SpinnerRound = -1;
    }

    Stop = 1;
    SetEvent(PreemptGo);
    WaitForSingleObject(SpinnerThread, 5000);
    WaitForSingleObject(PreemptorThread, 5000);
    SetThreadAffinityMask(GetCurrentThread(), ~(DWORD_PTR)0 >> 1);

    Slow = CountSlow(ROUNDS, &Max);
    ok(Slow <= ROUNDS / 10,
       "Preempted thread stayed off both processors over %.0f ms %lu of %d times (max %.1f ms)\n",
       SLOW_MS, Slow, ROUNDS, Max);
    trace("Preempted: %lu of %d over %.0f ms, max %.2f ms\n", Slow, ROUNDS, SLOW_MS, Max);

    CloseHandle(SpinnerThread);
    CloseHandle(PreemptorThread);
    CloseHandle(PreemptGo);
    CloseHandle(PreemptDone);
}

START_TEST(IdleProcessor)
{
    SYSTEM_INFO Info;

    GetSystemInfo(&Info);
    if (Info.dwNumberOfProcessors < 2)
    {
        skip("Needs two processors\n");
        return;
    }

    QueryPerformanceFrequency(&Frequency);
    Test_QueuedWhileBusy();
    Test_Preempted();
}
