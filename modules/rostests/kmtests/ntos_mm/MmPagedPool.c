/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Paged pool is charged to the commit limit and is paged out
 */

/*
 * MmPagedPoolCommit: an allocation of paged pool is charged against the
 * commit limit when it is made and the charge is released when it is freed,
 * and an allocation the commit limit cannot cover fails, as on Windows. The
 * pages themselves are only allocated when touched, so neither costs RAM.
 *
 * MmPagedPoolPageOut (hidden: it takes minutes and needs a page file at least
 * as large as RAM): fills more paged pool than the machine has RAM, touching
 * every page, then reads all of it back. That only works if paged pool pages
 * are written to the page file and faulted back in, as on Windows. A memory
 * manager that keeps every paged pool page resident runs out of pages and
 * stops the system with NO_PAGES_AVAILABLE (0x4D).
 */

#include <kmt_test.h>

#define TAG_TEST 'PpmK'

/* Large enough to stand out from whatever else the system commits meanwhile */
#define CHARGE_TEST_PAGES (64 * 1024 * 1024 / PAGE_SIZE)

/* Allocation unit of the page-out test */
#define CHUNK_PAGES (16 * 1024 * 1024 / PAGE_SIZE)

static
BOOLEAN
QueryPerf(
    _Out_ PSYSTEM_PERFORMANCE_INFORMATION PerfInfo)
{
    NTSTATUS Status;

    Status = ZwQuerySystemInformation(SystemPerformanceInformation,
                                      PerfInfo,
                                      sizeof(*PerfInfo),
                                      NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    return NT_SUCCESS(Status);
}

START_TEST(MmPagedPoolCommit)
{
    SYSTEM_PERFORMANCE_INFORMATION Before, Allocated, Freed;
    PVOID Buffer;
    SIZE_T Pages;

    if (!QueryPerf(&Before))
        return;

    /* Charged when allocated, before any page is touched */
    Buffer = ExAllocatePoolWithTag(PagedPool, CHARGE_TEST_PAGES * PAGE_SIZE, TAG_TEST);
    ok(Buffer != NULL, "Paged pool allocation of %lu pages failed\n", (ULONG)CHARGE_TEST_PAGES);
    if (skip(Buffer != NULL, "No buffer\n"))
        return;

    if (!QueryPerf(&Allocated))
    {
        ExFreePoolWithTag(Buffer, TAG_TEST);
        return;
    }

    ExFreePoolWithTag(Buffer, TAG_TEST);

    if (!QueryPerf(&Freed))
        return;

    trace("Committed pages: %lu before, %lu allocated, %lu freed\n",
          Before.CommittedPages, Allocated.CommittedPages, Freed.CommittedPages);

    /* Other activity commits and decommits a little meanwhile, so allow for
     * a sixteenth of the size either way */
    ok(Allocated.CommittedPages >= Before.CommittedPages + CHARGE_TEST_PAGES - CHARGE_TEST_PAGES / 16,
       "Allocating %lu pages of paged pool committed %ld pages\n",
       (ULONG)CHARGE_TEST_PAGES, (LONG)(Allocated.CommittedPages - Before.CommittedPages));
    ok(Freed.CommittedPages + CHARGE_TEST_PAGES - CHARGE_TEST_PAGES / 16 <= Allocated.CommittedPages,
       "Freeing %lu pages of paged pool released %ld pages\n",
       (ULONG)CHARGE_TEST_PAGES, (LONG)(Allocated.CommittedPages - Freed.CommittedPages));

    /* More than what the commit limit has left must fail, and not cost a page */
    Pages = (SIZE_T)(Freed.CommitLimit - Freed.CommittedPages) + 2 * CHARGE_TEST_PAGES;
    Buffer = ExAllocatePoolWithTag(PagedPool, Pages * PAGE_SIZE, TAG_TEST);
    ok(Buffer == NULL, "Allocating %Iu pages of paged pool with %lu pages of commit left succeeded\n",
       Pages, Freed.CommitLimit - Freed.CommittedPages);
    if (Buffer != NULL)
        ExFreePoolWithTag(Buffer, TAG_TEST);
}

START_TEST(MmPagedPoolPageOut)
{
    SYSTEM_BASIC_INFORMATION BasicInfo;
    SYSTEM_PERFORMANCE_INFORMATION PerfInfo;
    NTSTATUS Status;
    PULONG_PTR *Chunks;
    ULONG ChunkCount, Allocated, i, j;
    SIZE_T Target, CommitLeft;
    ULONG Mismatches = 0;

    Status = ZwQuerySystemInformation(SystemBasicInformation,
                                      &BasicInfo,
                                      sizeof(BasicInfo),
                                      NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (skip(NT_SUCCESS(Status), "No basic information\n"))
        return;
    if (!QueryPerf(&PerfInfo))
        return;

    /* A quarter more than all of RAM, so that at least that quarter has to
     * leave it, but leave the commit limit some room for everybody else */
    Target = (SIZE_T)BasicInfo.NumberOfPhysicalPages + BasicInfo.NumberOfPhysicalPages / 4;
    CommitLeft = (SIZE_T)(PerfInfo.CommitLimit - PerfInfo.CommittedPages);
    if (skip(CommitLeft > Target + BasicInfo.NumberOfPhysicalPages / 8,
             "Commit left %Iu pages, need %Iu: the page file is too small\n",
             CommitLeft, Target + BasicInfo.NumberOfPhysicalPages / 8))
        return;

    ChunkCount = (ULONG)((Target + CHUNK_PAGES - 1) / CHUNK_PAGES);
    Chunks = ExAllocatePoolWithTag(NonPagedPool, ChunkCount * sizeof(*Chunks), TAG_TEST);
    if (skip(Chunks != NULL, "No chunk array\n"))
        return;

    trace("RAM %lu pages, available %lu, commit %lu/%lu: filling %lu chunks of %lu pages\n",
          BasicInfo.NumberOfPhysicalPages, PerfInfo.AvailablePages,
          PerfInfo.CommittedPages, PerfInfo.CommitLimit, ChunkCount, (ULONG)CHUNK_PAGES);

    /* Fill: every page gets its own pattern, so that a page that comes back
     * from the page file at the wrong address, or not at all, is noticed */
    for (Allocated = 0; Allocated < ChunkCount; Allocated++)
    {
        Chunks[Allocated] = ExAllocatePoolWithTag(PagedPool, CHUNK_PAGES * PAGE_SIZE, TAG_TEST);
        if (Chunks[Allocated] == NULL)
            break;

        for (j = 0; j < CHUNK_PAGES; j++)
        {
            PULONG_PTR Page = (PULONG_PTR)((PUCHAR)Chunks[Allocated] + (SIZE_T)j * PAGE_SIZE);
            Page[0] = ((ULONG_PTR)Allocated << 20) | j;
            Page[PAGE_SIZE / sizeof(ULONG_PTR) - 1] = ~Page[0];
        }
    }
    ok(Allocated == ChunkCount, "Only %lu of %lu chunks were allocated\n", Allocated, ChunkCount);

    QueryPerf(&PerfInfo);
    trace("Filled %lu chunks: available %lu, commit %lu/%lu\n",
          Allocated, PerfInfo.AvailablePages, PerfInfo.CommittedPages, PerfInfo.CommitLimit);

    /* Read everything back */
    for (i = 0; i < Allocated; i++)
    {
        for (j = 0; j < CHUNK_PAGES; j++)
        {
            PULONG_PTR Page = (PULONG_PTR)((PUCHAR)Chunks[i] + (SIZE_T)j * PAGE_SIZE);
            ULONG_PTR Expected = ((ULONG_PTR)i << 20) | j;

            if ((Page[0] != Expected) || (Page[PAGE_SIZE / sizeof(ULONG_PTR) - 1] != ~Expected))
            {
                if (Mismatches++ < 8)
                {
                    ok(0, "Chunk %lu page %lu holds %Ix/%Ix, expected %Ix/%Ix\n",
                       i, j, Page[0], Page[PAGE_SIZE / sizeof(ULONG_PTR) - 1], Expected, ~Expected);
                }
            }
        }
    }
    ok_eq_ulong(Mismatches, 0UL);

    for (i = 0; i < Allocated; i++)
        ExFreePoolWithTag(Chunks[i], TAG_TEST);
    ExFreePoolWithTag(Chunks, TAG_TEST);

    QueryPerf(&PerfInfo);
    trace("Freed: available %lu, commit %lu/%lu\n",
          PerfInfo.AvailablePages, PerfInfo.CommittedPages, PerfInfo.CommitLimit);
}
