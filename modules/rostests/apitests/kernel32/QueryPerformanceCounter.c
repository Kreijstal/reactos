/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that QueryPerformanceCounter never goes backwards
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define HOPS 2000

typedef DWORD (WINAPI *FN_GetCurrentProcessorNumber)(VOID);

/*
 * Windows guarantees that the performance counter is monotonic across
 * processors: a thread that reads it, is moved to another processor and
 * reads it again never gets a smaller value. Hop between the first
 * processor and each of the others and check every reading.
 */
static
VOID
TestMonotonicAcrossProcessors(VOID)
{
    SYSTEM_INFO SystemInfo;
    DWORD_PTR ProcessAffinity, SystemAffinity, OldAffinity;
    LARGE_INTEGER Frequency, Last, Now;
    DWORD Processor, Hop, Backwards, Moved;
    LONGLONG MaxBack;
    HANDLE Thread = GetCurrentThread();
    FN_GetCurrentProcessorNumber pGetCurrentProcessorNumber;

    pGetCurrentProcessorNumber = (FN_GetCurrentProcessorNumber)
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetCurrentProcessorNumber");

    GetSystemInfo(&SystemInfo);
    if (SystemInfo.dwNumberOfProcessors < 2)
    {
        skip("Only one processor\n");
        return;
    }

    ok(QueryPerformanceFrequency(&Frequency), "QueryPerformanceFrequency failed\n");
    ok(GetProcessAffinityMask(GetCurrentProcess(), &ProcessAffinity, &SystemAffinity),
       "GetProcessAffinityMask failed with %lu\n", GetLastError());

    OldAffinity = SetThreadAffinityMask(Thread, 1);
    ok(OldAffinity != 0, "SetThreadAffinityMask failed with %lu\n", GetLastError());

    for (Processor = 1;
         Processor < SystemInfo.dwNumberOfProcessors && Processor < sizeof(DWORD_PTR) * 8;
         Processor++)
    {
        if (!(ProcessAffinity & ((DWORD_PTR)1 << Processor)))
            continue;

        Backwards = 0;
        Moved = 0;
        MaxBack = 0;
        SetThreadAffinityMask(Thread, 1);
        QueryPerformanceCounter(&Last);

        for (Hop = 0; Hop < HOPS; Hop++)
        {
            DWORD Target = (Hop & 1) ? 0 : Processor;

            SetThreadAffinityMask(Thread, (DWORD_PTR)1 << Target);
            if (!pGetCurrentProcessorNumber || pGetCurrentProcessorNumber() == Target)
                Moved++;

            QueryPerformanceCounter(&Now);
            if (Now.QuadPart < Last.QuadPart)
            {
                Backwards++;
                MaxBack = max(MaxBack, Last.QuadPart - Now.QuadPart);
            }
            Last = Now;
        }

        ok(Moved == HOPS, "Processor %lu: only %lu of %u hops landed on the requested processor\n",
           Processor, Moved, HOPS);
        ok(Backwards == 0,
           "Processor %lu: the counter went backwards %lu times in %u hops, by up to %I64d ticks (%I64d us)\n",
           Processor, Backwards, HOPS, MaxBack, MaxBack * 1000000 / Frequency.QuadPart);
    }

    SetThreadAffinityMask(Thread, OldAffinity);
}

START_TEST(QueryPerformanceCounter)
{
    TestMonotonicAcrossProcessors();
}
