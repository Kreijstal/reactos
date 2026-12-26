/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Memory of drivers counts against the commit limit
 */

#include <kmt_test.h>

/*
 * Pages a driver holds can't back memory that is promised to programs. When
 * they are not charged, programs and drivers together can use up all of the
 * memory without anybody being refused.
 */

#define TEST_PAGES  4096
/* What the rest of the system may charge or release meanwhile */
#define NOISE       1024

static
BOOLEAN
IsNoise(
    _In_ LONG Pages)
{
    return (Pages > -NOISE) && (Pages < NOISE);
}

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

#ifdef _WIN64
/* Nonpaged pool grows with what drivers ask for. When they free it, the system
 * gets the memory back, except for what the pool keeps at hand. The nonpaged
 * pool of a 32-bit system may be smaller than this test needs. */
static
VOID
TestNonPagedPool(VOID)
{
    const LONG BlockPages = 256, Kept = 4096;
    PVOID *Block, *Blocks = NULL;
    LONG Before, During, After, Round, Pages, i;

    for (Round = 0; Round < 3; Round++)
    {
        Before = QueryCommittedPages();
        for (Pages = 0; Pages < 64 * BlockPages; Pages += BlockPages)
        {
            Block = ExAllocatePoolWithTag(NonPagedPool, BlockPages * PAGE_SIZE, 'CmMK');
            if (Block == NULL)
                break;
            /* It is all there */
            for (i = 0; i < BlockPages; i++)
                ((PUCHAR)Block)[i * PAGE_SIZE] = (UCHAR)i;
            *Block = Blocks;
            Blocks = Block;
        }
        During = QueryCommittedPages();
        while (Blocks != NULL)
        {
            Block = Blocks;
            Blocks = *Block;
            ExFreePoolWithTag(Block, 'CmMK');
        }
        After = QueryCommittedPages();
        ok(Pages == 64 * BlockPages, "Round %ld: only %ld pages of pool\n", Round, Pages);
        /* The first pages may come from what the pool has */
        ok(During - Before > Pages / 4, "Round %ld: %ld pages of pool charged as %ld\n", Round, Pages, During - Before);
        ok(After - Before < Kept + NOISE, "Round %ld: %ld of %ld pages of pool are not given back\n",
           Round, After - Before, During - Before);
    }
}

#endif

START_TEST(MmCommitCharge)
{
    PHYSICAL_ADDRESS Low, High, Skip;
    LONG Before, During, After, Pages;
    PVOID Memory;
    PMDL Mdl;

    Low.QuadPart = 0;
    High.QuadPart = -1;
    Skip.QuadPart = 0;

#ifdef _WIN64
    TestNonPagedPool();
#endif

    Before = QueryCommittedPages();
    Mdl = MmAllocatePagesForMdl(Low, High, Skip, TEST_PAGES * PAGE_SIZE);
    ok(Mdl != NULL, "MmAllocatePagesForMdl failed\n");
    if (Mdl != NULL)
    {
        Pages = (LONG)(MmGetMdlByteCount(Mdl) / PAGE_SIZE);
        During = QueryCommittedPages();
        ok(IsNoise(During - Before - Pages), "%ld MDL pages charged as %ld\n", Pages, During - Before);
        MmFreePagesFromMdl(Mdl);
        ExFreePool(Mdl);
        After = QueryCommittedPages();
        ok(IsNoise(After - Before), "%ld pages left charged by the MDL\n", After - Before);
    }

    /* Not cached, so that it does not come from pool */
    Before = QueryCommittedPages();
    High.QuadPart = 0xFFFFFFFF;
    Memory = MmAllocateContiguousMemorySpecifyCache(TEST_PAGES * PAGE_SIZE, Low, High, Skip, MmNonCached);
    if (skip(Memory != NULL, "No contiguous memory\n"))
        return;
    During = QueryCommittedPages();
    ok(IsNoise(During - Before - TEST_PAGES), "%d contiguous pages charged as %ld\n", TEST_PAGES, During - Before);
    MmFreeContiguousMemorySpecifyCache(Memory, TEST_PAGES * PAGE_SIZE, MmNonCached);
    After = QueryCommittedPages();
    ok(IsNoise(After - Before), "%ld pages left charged by contiguous memory\n", After - Before);
}
