/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for VirtualProtect on pages that were in the page file
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define MB (1024 * 1024)
#define PAGES_CHECKED (64 * MB / 4096)

START_TEST(ProtectPagedOut)
{
    MEMORYSTATUSEX Status = { sizeof(Status) };
    ULONGLONG Size, i;
    ULONG Wrong = 0, Failed = 0;
    PBYTE pb;
    DWORD Old;

    /* This needs more memory than the machine has, but not a lot more */
    GlobalMemoryStatusEx(&Status);
    Size = Status.ullAvailPhys + 128 * MB;
    if ((Status.ullTotalPhys > 4096ull * MB) || (Status.ullAvailPageFile < Size + 128 * MB))
    {
        skip("Too much memory or no page file: %I64u MB, %I64u MB\n",
             Status.ullTotalPhys / MB, Status.ullAvailPageFile / MB);
        return;
    }

    pb = VirtualAlloc(NULL, (SIZE_T)Size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ok(pb != NULL, "No memory: %lu\n", GetLastError());
    if (!pb)
        return;
    for (i = 0; i < Size / 4096; i++)
        *(PULONGLONG)(pb + i * 4096) = i + 1;

    /* Commit pages again while they are in the page file */
    for (i = PAGES_CHECKED; i < 2 * PAGES_CHECKED; i++)
    {
        PULONGLONG Page = (PULONGLONG)(pb + i * 4096);

        if (VirtualAlloc(Page, 4096, MEM_COMMIT, PAGE_READONLY) != (PVOID)Page)
            Failed++;
        else if (*Page != i + 1)
            Wrong++;
        if (VirtualAlloc(Page, 4096, MEM_COMMIT, PAGE_READWRITE) != (PVOID)Page)
            Failed++;
    }
    ok(Failed == 0, "VirtualAlloc failed %lu times\n", Failed);
    ok(Wrong == 0, "%lu pages were wrong after they were committed again\n", Wrong);
    Failed = Wrong = 0;

    /* The oldest pages are in the page file now. Reading brings them back. */
    for (i = 0; i < PAGES_CHECKED; i++)
    {
        volatile ULONGLONG *Page = (PULONGLONG)(pb + i * 4096);

        if (*Page != i + 1)
            Wrong++;
        if (!VirtualProtect((PVOID)Page, 4096, PAGE_NOACCESS, &Old))
            Failed++;
    }
    ok(Wrong == 0, "%lu pages were wrong after they were read back\n", Wrong);

    /* Take their memory away, if the system lets us */
    for (i = PAGES_CHECKED; i < Size / 4096; i++)
        *(PULONGLONG)(pb + i * 4096) = i + 1;

    for (Wrong = 0, i = 0; i < PAGES_CHECKED; i++)
    {
        PULONGLONG Page = (PULONGLONG)(pb + i * 4096);

        if (!VirtualProtect(Page, 4096, PAGE_READONLY, &Old))
            Failed++;
        else if (*Page != i + 1)
            Wrong++;
    }
    ok(Wrong == 0, "%lu pages lost their contents\n", Wrong);
    ok(Failed == 0, "VirtualProtect failed %lu times\n", Failed);
    VirtualFree(pb, 0, MEM_RELEASE);
}
