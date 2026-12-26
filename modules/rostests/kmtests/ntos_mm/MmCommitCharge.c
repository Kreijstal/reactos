/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Memory of drivers counts against the commit limit
 */

#include <kmt_test.h>
#include <stdlib.h>

/*
 * Pages a driver holds can't back memory that is promised to programs. When
 * they are not charged, programs and drivers together can use up all of the
 * memory without anybody being refused.
 */

#define TEST_PAGES  4096
/* What the rest of the system may charge or release meanwhile */
#define NOISE       1024

static
LONG
QueryCommittedPages(VOID)
{
    PSYSTEM_PERFORMANCE_INFORMATION Performance;
    NTSTATUS Status;
    LONG Pages = 0;

    Performance = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Performance), 'CmMK');
    if (Performance == NULL)
        return 0;
    Status = ZwQuerySystemInformation(SystemPerformanceInformation, Performance, sizeof(*Performance), NULL);
    ok_eq_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
        Pages = (LONG)Performance->CommittedPages;
    ExFreePoolWithTag(Performance, 'CmMK');
    return Pages;
}

START_TEST(MmCommitCharge)
{
    PHYSICAL_ADDRESS Low, High, Skip;
    LONG Before, During, After, Pages;
    PVOID Memory;
    PMDL Mdl;

    Low.QuadPart = 0;
    High.QuadPart = -1;
    Skip.QuadPart = 0;

    Before = QueryCommittedPages();
    Mdl = MmAllocatePagesForMdl(Low, High, Skip, TEST_PAGES * PAGE_SIZE);
    ok(Mdl != NULL, "MmAllocatePagesForMdl failed\n");
    if (Mdl != NULL)
    {
        Pages = (LONG)(MmGetMdlByteCount(Mdl) / PAGE_SIZE);
        During = QueryCommittedPages();
        ok(labs(During - Before - Pages) < NOISE, "%ld MDL pages charged as %ld\n", Pages, During - Before);
        MmFreePagesFromMdl(Mdl);
        ExFreePool(Mdl);
        After = QueryCommittedPages();
        ok(labs(After - Before) < NOISE, "%ld pages left charged by the MDL\n", After - Before);
    }

    /* Not cached, so that it does not come from pool */
    Before = QueryCommittedPages();
    High.QuadPart = 0xFFFFFFFF;
    Memory = MmAllocateContiguousMemorySpecifyCache(TEST_PAGES * PAGE_SIZE, Low, High, Skip, MmNonCached);
    if (skip(Memory != NULL, "No contiguous memory\n"))
        return;
    During = QueryCommittedPages();
    ok(labs(During - Before - TEST_PAGES) < NOISE, "%d contiguous pages charged as %ld\n", TEST_PAGES, During - Before);
    MmFreeContiguousMemorySpecifyCache(Memory, TEST_PAGES * PAGE_SIZE, MmNonCached);
    After = QueryCommittedPages();
    ok(labs(After - Before) < NOISE, "%ld pages left charged by contiguous memory\n", After - Before);
}
