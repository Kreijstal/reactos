/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that giving pages back stays fast in a large working set
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#define TEST_PAGE_SIZE 4096

/*
 * Touch Pages pages, then give back every other one, in ascending order. Each
 * leaves a hole in the working set list that is not next to the last one.
 * Returns the milliseconds that took, the best of three.
 */
static
double
TimeHoles(
    _In_ ULONG Pages)
{
    LARGE_INTEGER Frequency, Start, End;
    double Best = 0, Time;
    PUCHAR Memory;
    ULONG i, Round, Failed = 0;

    QueryPerformanceFrequency(&Frequency);
    for (Round = 0; Round < 3; Round++)
    {
        Memory = VirtualAlloc(NULL, (SIZE_T)Pages * TEST_PAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!Memory)
        {
            skip("Not enough memory for %lu pages\n", Pages);
            return 0;
        }
        for (i = 0; i < Pages; i++)
            Memory[(SIZE_T)i * TEST_PAGE_SIZE] = 1;

        QueryPerformanceCounter(&Start);
        for (i = 0; i < Pages; i += 2)
        {
            if (!VirtualFree(Memory + (SIZE_T)i * TEST_PAGE_SIZE, TEST_PAGE_SIZE, MEM_DECOMMIT))
                Failed++;
        }
        QueryPerformanceCounter(&End);

        ok(VirtualFree(Memory, 0, MEM_RELEASE), "VirtualFree failed: %lu\n", GetLastError());
        Time = (End.QuadPart - Start.QuadPart) * 1000.0 / Frequency.QuadPart;
        if (Round == 0 || Time < Best)
            Best = Time;
    }
    ok(Failed == 0, "%lu pages could not be decommitted\n", Failed);
    return Best;
}

START_TEST(VirtualFreeHoles)
{
    MEMORYSTATUSEX Status = { sizeof(Status) };
    double Small = 0, Large = 0;
    ULONG Try;

    if (!GlobalMemoryStatusEx(&Status) || Status.ullAvailPhys < 768 * 1024 * 1024)
    {
        skip("Needs 768 MB of free memory\n");
        return;
    }

    /* Eight times the pages take eight times as long, not 64 times */
    for (Try = 0; Try < 4; Try++)
    {
        Small = TimeHoles(16384);
        Large = TimeHoles(8 * 16384);
        trace("8192 pages: %u us, 65536 pages: %u us\n", (UINT)(Small * 1000), (UINT)(Large * 1000));

        /* Other load can disturb one measurement, but not hide a quadratic time in all of them */
        if (Large < Small * 20)
            break;
    }
    ok(Large < Small * 20, "8192 pages took %u us, 65536 pages %u us\n",
       (UINT)(Small * 1000), (UINT)(Large * 1000));
}
