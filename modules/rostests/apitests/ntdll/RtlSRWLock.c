/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Stress test for slim reader/writer locks
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <process.h>

#define THREADS 6
#define DURATION 4000

typedef VOID (NTAPI *PFN_SRWLOCK)(PVOID *Lock);

static PFN_SRWLOCK pAcquireShared, pReleaseShared, pAcquireExclusive, pReleaseExclusive;
static PVOID Lock;
static volatile LONG Stop, Readers, Writers;
static volatile LONG Raised, Overlaps, Rounds;

static VOID Reader(VOID)
{
    /* Releasing at once is the point: the owner before may still be waking us */
    pAcquireShared(&Lock);
    pReleaseShared(&Lock);

    pAcquireShared(&Lock);
    InterlockedIncrement(&Readers);
    if (Writers != 0)
        InterlockedIncrement(&Overlaps);
    InterlockedDecrement(&Readers);
    pReleaseShared(&Lock);
}

static VOID Writer(VOID)
{
    pAcquireExclusive(&Lock);
    if (InterlockedIncrement(&Writers) != 1 || Readers != 0)
        InterlockedIncrement(&Overlaps);
    InterlockedDecrement(&Writers);
    pReleaseExclusive(&Lock);
}

static unsigned __stdcall ThreadProc(void *Parameter)
{
    ULONG Kind = PtrToUlong(Parameter);

    while (!Stop)
    {
        _SEH2_TRY
        {
            if (Kind & 1)
                Writer();
            else
                Reader();
            InterlockedIncrement(&Rounds);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            /* The state of the lock is unknown now */
            InterlockedIncrement(&Raised);
            Stop = TRUE;
        }
        _SEH2_END;
    }
    return 0;
}

START_TEST(RtlSRWLock)
{
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    HANDLE Threads[THREADS];
    DWORD Wait;
    ULONG i;

    pAcquireShared = (PFN_SRWLOCK)GetProcAddress(Ntdll, "RtlAcquireSRWLockShared");
    pReleaseShared = (PFN_SRWLOCK)GetProcAddress(Ntdll, "RtlReleaseSRWLockShared");
    pAcquireExclusive = (PFN_SRWLOCK)GetProcAddress(Ntdll, "RtlAcquireSRWLockExclusive");
    pReleaseExclusive = (PFN_SRWLOCK)GetProcAddress(Ntdll, "RtlReleaseSRWLockExclusive");
    if (!pAcquireShared || !pReleaseShared || !pAcquireExclusive || !pReleaseExclusive)
    {
        skip("No SRW locks\n");
        return;
    }

    for (i = 0; i < THREADS; i++)
    {
        Threads[i] = (HANDLE)_beginthreadex(NULL, 0, ThreadProc, UlongToPtr(i), 0, NULL);
        ok(Threads[i] != NULL, "No thread %lu\n", i);
    }
    for (i = 0; i < DURATION / 50 && !Stop; i++)
        Sleep(50);
    Stop = TRUE;

    Wait = WaitForMultipleObjects(THREADS, Threads, TRUE, 10000);
    ok(Raised == 0, "Releasing a lock raised an exception after %ld rounds\n", Rounds);
    ok(Raised != 0 || Wait == WAIT_OBJECT_0, "The threads hang after %ld rounds\n", Rounds);
    ok(Overlaps == 0, "%ld times others had the lock too\n", Overlaps);
    ok(Raised != 0 || Lock == NULL, "The lock is still %p\n", Lock);

    if (Wait != WAIT_OBJECT_0)
    {
        for (i = 0; i < THREADS; i++)
            TerminateThread(Threads[i], 0);
    }
    for (i = 0; i < THREADS; i++)
        CloseHandle(Threads[i]);
}
