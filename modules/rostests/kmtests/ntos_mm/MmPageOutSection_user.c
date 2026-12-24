/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that the pages of a section backed by the page file can be paged out
 */

#include <kmt_test.h>
#include <ndk/exfuncs.h>

/*
 * The commit limit counts the page file for sections, too. So a section can be
 * larger than the memory, and has to be usable.
 */

#define CHECK_STEP 16

static ULONGLONG
PageValue(ULONGLONG Page, ULONG Round)
{
    return (Page * 0x9E3779B97F4A7C15ULL) ^ Round;
}

static VOID
FillPages(PUCHAR Base, ULONGLONG Count, ULONG Round)
{
    ULONGLONG i;

    for (i = 0; i < Count; i++)
    {
        PULONGLONG Page = (PULONGLONG)(Base + i * PAGE_SIZE);
        Page[0] = PageValue(i, Round);
        Page[PAGE_SIZE / sizeof(*Page) - 1] = ~PageValue(i, Round);
    }
}

static VOID
CheckPages(PCSTR What, PUCHAR Base, ULONGLONG Count, ULONG Round)
{
    ULONGLONG i, Bad = 0, First = 0;

    /* Reading back a page takes a while. This many show it as well. */
    for (i = Round % CHECK_STEP; i < Count; i += CHECK_STEP)
    {
        PULONGLONG Page = (PULONGLONG)(Base + i * PAGE_SIZE);
        if (Page[0] != PageValue(i, Round) || Page[PAGE_SIZE / sizeof(*Page) - 1] != ~PageValue(i, Round))
        {
            if (Bad++ == 0)
                First = i;
        }
    }
    ok(Bad == 0, "%s: %I64u of %I64u pages are wrong, the first is %I64u\n", What, Bad, Count / CHECK_STEP, First);
}

/* In MB */
static ULONG
PageFileUsed(VOID)
{
    UCHAR Buffer[2048];
    ULONG Length;
    PSYSTEM_PAGEFILE_INFORMATION Info = (PVOID)Buffer;

    if (!NT_SUCCESS(NtQuerySystemInformation(SystemPageFileInformation, Buffer, sizeof(Buffer), &Length)))
        return 0;
    return Info->TotalInUse / (1024 * 1024 / PAGE_SIZE);
}

START_TEST(MmPageOutSection)
{
    MEMORYSTATUSEX Memory;
    ULONGLONG Size, Pages, CowPages;
    ULONG UsedBefore, UsedFull, UsedAfter;
    PUCHAR View, CowView;
    HANDLE Section;

    Memory.dwLength = sizeof(Memory);
    ok(GlobalMemoryStatusEx(&Memory), "GlobalMemoryStatusEx failed\n");
    Size = (Memory.ullTotalPhys + Memory.ullTotalPhys / 4) & ~0xFFFFFULL;
    Pages = Size / PAGE_SIZE;
    CowPages = Pages / 8;
    if (skip(Size <= 5ULL * 1024 * 1024 * 1024 && Size < MAXULONG_PTR / 4, "Too much memory\n") ||
        skip(Memory.ullAvailPageFile > Size + Size / 4, "The page file is too small\n"))
    {
        return;
    }

    UsedBefore = PageFileUsed();
    Section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, (ULONG)(Size >> 32), (ULONG)Size, NULL);
    ok(Section != NULL, "CreateFileMappingW failed: %lu\n", GetLastError());
    if (Section == NULL)
        return;
    View = MapViewOfFile(Section, FILE_MAP_WRITE, 0, 0, 0);
    ok(View != NULL, "MapViewOfFile failed: %lu\n", GetLastError());
    if (View == NULL)
    {
        CloseHandle(Section);
        return;
    }

    FillPages(View, Pages, 1);
    UsedFull = PageFileUsed();
    ok(UsedFull > UsedBefore, "The page file is not used: %lu MB before, %lu MB after\n", UsedBefore, UsedFull);
    CheckPages("After writing", View, Pages, 1);
    FillPages(View, Pages, 2);
    CheckPages("After writing again", View, Pages, 2);

    /* Private copies of paged out pages */
    CowView = MapViewOfFile(Section, FILE_MAP_COPY, 0, 0, (SIZE_T)(CowPages * PAGE_SIZE));
    ok(CowView != NULL, "MapViewOfFile failed: %lu\n", GetLastError());
    if (CowView != NULL)
    {
        CheckPages("Copy-on-write view", CowView, CowPages, 2);
        FillPages(CowView, CowPages, 3);
        CheckPages("Section behind private pages", View, Pages, 2);
        CheckPages("Private pages", CowView, CowPages, 3);
        UnmapViewOfFile(CowView);
    }

    /* Without a view */
    UnmapViewOfFile(View);
    View = MapViewOfFile(Section, FILE_MAP_READ, 0, 0, 0);
    ok(View != NULL, "MapViewOfFile failed: %lu\n", GetLastError());
    if (View != NULL)
    {
        CheckPages("Mapped again", View, Pages, 2);
        UnmapViewOfFile(View);
    }
    CloseHandle(Section);

    /* What it had in the page file is free again */
    Sleep(1000);
    UsedAfter = PageFileUsed();
    ok(UsedAfter < UsedFull && UsedAfter < UsedBefore + (UsedFull - UsedBefore) / 2,
       "Page file: %lu MB used before, %lu MB with the section, %lu MB after\n", UsedBefore, UsedFull, UsedAfter);
}
