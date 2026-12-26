/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that committing memory again is not charged again
 * COPYRIGHT:   Copyright 2026 Rainb <rainb@tfwno.gf>
 */

#include "precomp.h"

#include <ndk/mmfuncs.h>
#include <ndk/psfuncs.h>

#define TEST_PAGE_SIZE 4096
#define TEST_PAGES     256

static
LONG
GetCommittedPages(VOID)
{
    VM_COUNTERS Counters;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessVmCounters,
                                       &Counters,
                                       sizeof(Counters),
                                       NULL);
    if (!NT_SUCCESS(Status))
        return -1;
    return (LONG)(Counters.PagefileUsage / TEST_PAGE_SIZE);
}

static
VOID
TestCommitTwice(
    _In_ ULONG ReserveType)
{
    LONG Before, Now;
    PUCHAR Memory;
    ULONG i, Failed;

    Before = GetCommittedPages();
    Memory = VirtualAlloc(NULL, TEST_PAGES * TEST_PAGE_SIZE, ReserveType, PAGE_READWRITE);
    ok(Memory != NULL, "VirtualAlloc(0x%lx) failed: %lu\n", ReserveType, GetLastError());
    if (!Memory)
        return;

    /* A part first, so that the next call finds both kinds of pages */
    ok(VirtualAlloc(Memory, 16 * TEST_PAGE_SIZE, MEM_COMMIT, PAGE_READWRITE) == Memory,
       "VirtualAlloc failed: %lu\n", GetLastError());
    Now = GetCommittedPages() - Before;
    ok(Now == ((ReserveType & MEM_COMMIT) ? TEST_PAGES : 16), "0x%lx: %ld pages\n", ReserveType, Now);
    Memory[0] = 0x55;

    for (i = Failed = 0; i < 100; i++)
    {
        if (VirtualAlloc(Memory, TEST_PAGES * TEST_PAGE_SIZE, MEM_COMMIT, PAGE_READWRITE) != Memory)
            Failed++;
    }
    ok(Failed == 0, "%lu calls failed\n", Failed);
    ok(Memory[0] == 0x55, "The page has lost its data\n");
    Now = GetCommittedPages() - Before;
    ok(Now == TEST_PAGES, "0x%lx: %ld pages after committing %u pages 100 times\n",
       ReserveType, Now, TEST_PAGES);

    /* Decommitted pages are charged again */
    ok(VirtualFree(Memory + 8 * TEST_PAGE_SIZE, 32 * TEST_PAGE_SIZE, MEM_DECOMMIT),
       "VirtualFree failed: %lu\n", GetLastError());
    Now = GetCommittedPages() - Before;
    ok(Now == TEST_PAGES - 32, "0x%lx: %ld pages after the decommit\n", ReserveType, Now);
    ok(VirtualAlloc(Memory, 24 * TEST_PAGE_SIZE, MEM_COMMIT, PAGE_READWRITE) == Memory,
       "VirtualAlloc failed: %lu\n", GetLastError());
    Now = GetCommittedPages() - Before;
    ok(Now == TEST_PAGES - 16, "0x%lx: %ld pages after the commit\n", ReserveType, Now);

    ok(VirtualFree(Memory, 0, MEM_RELEASE), "VirtualFree failed: %lu\n", GetLastError());
    Now = GetCommittedPages() - Before;
    ok(Now == 0, "0x%lx: %ld pages after the release\n", ReserveType, Now);
}

#ifdef _WIN64
/* Release parts of a range for which not even a top level page table exists */
static
VOID
TestReleaseUntouched(VOID)
{
    static const ULONG Parts[] = { 0, 2, 1, 3 };
    const SIZE_T PartSize = 4 * 1024 * 1024;
    ULONG_PTR Address;
    PUCHAR Memory = NULL;
    PVOID BaseAddress;
    SIZE_T RegionSize;
    LONG Before, Now;
    NTSTATUS Status;
    ULONG i;

    Before = GetCommittedPages();
    for (Address = 0x20000000000ULL; Address < 0x40000000000ULL; Address += 0x8000000000ULL)
    {
        Memory = VirtualAlloc((PVOID)Address, 4 * PartSize, MEM_RESERVE, PAGE_READWRITE);
        if (Memory)
            break;
    }
    if (!Memory)
    {
        skip("No free address found\n");
        return;
    }

    /* Two parts of the range, then the two that are left */
    for (i = 0; i < RTL_NUMBER_OF(Parts); i++)
    {
        BaseAddress = Memory + Parts[i] * PartSize;
        RegionSize = PartSize;
        Status = NtFreeVirtualMemory(NtCurrentProcess(), &BaseAddress, &RegionSize, MEM_RELEASE);
        ok(Status == STATUS_SUCCESS, "Part %lu: 0x%lx\n", Parts[i], Status);
    }
    Now = GetCommittedPages() - Before;
    ok(Now == 0, "%ld pages are left\n", Now);
}
#endif

START_TEST(CommitTwice)
{
    /* The first check allocates memory for the test framework */
    ok(GetCommittedPages() > 0, "No committed pages\n");

    TestCommitTwice(MEM_RESERVE);
    TestCommitTwice(MEM_RESERVE | MEM_COMMIT);
#ifdef _WIN64
    TestReleaseUntouched();
#endif
}
